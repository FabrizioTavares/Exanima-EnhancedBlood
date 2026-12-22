#include "surface_decals.h"
#include "surface_math.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#define CELL_SIZE 64.0f
#define MAX_INDEX 16777215u
/* TTerrainMesh VMT, used by the terrain chunk constructor at RVA 0x1B8273. */
#define TERRAIN_MESH_VMT 0x3248d0u

static uint32_t read_u32(const void *p) { uint32_t v; memcpy(&v,p,4); return v; }
static void *read_ptr(const void *p) { void *v; memcpy(&v,p,sizeof(v)); return v; }
static Vec3 read_vec(const void *p) { Vec3 v; memcpy(&v,p,sizeof(v)); return v; }
static Vec3 plus(Vec3 a,Vec3 b) { return (Vec3){a.x+b.x,a.y+b.y,a.z+b.z}; }
static Vec3 multiply(Vec3 v,float f) { return (Vec3){v.x*f,v.y*f,v.z*f}; }
static float dot(Vec3 a,Vec3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
static Vec3 cross(Vec3 a,Vec3 b) {
    return (Vec3){a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};
}
static Vec3 min_vec(Vec3 a,Vec3 b) { return (Vec3){fminf(a.x,b.x),fminf(a.y,b.y),fminf(a.z,b.z)}; }
static Vec3 max_vec(Vec3 a,Vec3 b) { return (Vec3){fmaxf(a.x,b.x),fmaxf(a.y,b.y),fmaxf(a.z,b.z)}; }
static int same_origin(Vec3 a,Vec3 b) { Vec3 d=sub(a,b);return dot(d,d)<=0.01f; }
int surface_key_equal(SurfaceKey a,SurfaceKey b) {
    return a.low==b.low&&a.high==b.high&&a.signature==b.signature;
}
SurfaceKey surface_key(const void *node) {
    if(!node) return (SurfaceKey){0,0,0};
    const uint8_t *p=node;
    uintptr_t n=(uintptr_t)node;
    uintptr_t source=(uintptr_t)read_ptr(p+0x138);
    uintptr_t body=(uintptr_t)read_ptr(p+0x160);
    uint32_t sig=hash((uint32_t)source^((uint32_t)(source>>32))^
        (uint32_t)body^((uint32_t)(body>>32))^read_u32(p+0x180));
    return (SurfaceKey){(uint32_t)(n&0xffffffu),(uint32_t)((n>>24)&0xffffffu),sig&0xffffffu};
}
/* Native nodes are aligned. The odd low bit reserves a disjoint key
   namespace for scene-local projections. */
static SurfaceKey scene_key(const void *scene) {
    if(!scene)return (SurfaceKey){0,0,0};
    uintptr_t p=(uintptr_t)scene;
    return (SurfaceKey){(uint32_t)((p&0xffffffu)|1u),(uint32_t)((p>>24)&0xffffffu),0x53434eu};
}
static uint32_t cell_hash(int x,int y,int z,SurfaceKey key) {
    return hash((uint32_t)x*0x8da6b343u^(uint32_t)y*0xd8163841u^(uint32_t)z*0xcb1ab31fu^
        key.low*0x9e3779b9u^key.high*0x85ebca6bu^key.signature*0xc2b2ae35u);
}

/* Exact native ray callback data observed in the general collision routine.
   The native mesh intersection returns a triangle index and closest distance. */
typedef struct {
    Vec3 result;
    float distance;
    Vec3 origin;
    float pad0;
    Vec3 direction;
    uint32_t reserved[6];
    uint32_t flags;
} MeshRay;
_Static_assert(offsetof(MeshRay,distance)==0xc,"Ray distance layout");
_Static_assert(offsetof(MeshRay,origin)==0x10,"Ray origin layout");
_Static_assert(offsetof(MeshRay,direction)==0x20,"Ray direction layout");
_Static_assert(offsetof(MeshRay,flags)==0x44,"Ray flags layout");
typedef int (*MeshRayFn)(void *,MeshRay *);
typedef int (*GridCoordFn)(float);

typedef struct {
    uint8_t *game;
    SurfaceSweepBatch *batch;
    Vec3 start,dir;
    float distance;
    SurfaceHit hit;
    void *hit_node;
    Vec3 hit_origin;
    int found;
    void *seen[512];
    unsigned seen_count;
} Sweep;

static Vec3 inverse_rotate(const float *m,Vec3 v) {
    return (Vec3){dot(v,(Vec3){m[0],m[1],m[2]}),dot(v,(Vec3){m[3],m[4],m[5]}),dot(v,(Vec3){m[6],m[7],m[8]})};
}
static Vec3 rotate(const float *m,Vec3 v) {
    return plus(plus(multiply((Vec3){m[0],m[1],m[2]},v.x),multiply((Vec3){m[3],m[4],m[5]},v.y)),multiply((Vec3){m[6],m[7],m[8]},v.z));
}
static int sphere_hit(Vec3 start,Vec3 dir,float max_distance,const uint8_t *node) {
    Vec3 center=read_vec(node+0x20);
    float radius;
    memcpy(&radius,node+0x2c,4);
    if(!valid(center)||!isfinite(radius)||radius<0) return 0;
    Vec3 delta=sub(center,start);
    float along=fminf(max_distance,fmaxf(0,dot(delta,dir)));
    Vec3 closest=sub(delta,multiply(dir,along));
    return dot(closest,closest)<=(radius+0.1f)*(radius+0.1f);
}
static void test_mesh(Sweep *s,void *node,Vec3 zone_origin,int moving) {
    if(!node) return;
    const uint8_t *p=node;
    if((read_u32(p+8)&0x5f)!=9) return;
    Vec3 start=sub(s->start,zone_origin);
    if(!sphere_hit(start,s->dir,s->distance,p)) return;
    if(s->seen_count<512) {
        unsigned bucket=hash((uint32_t)((uintptr_t)node>>4))&511u;
        for(unsigned probe=0;probe<512;++probe,bucket=(bucket+1)&511u) {
            if(s->seen[bucket]==node)return;
            if(!s->seen[bucket]){s->seen[bucket]=node;++s->seen_count;break;}
        }
    }
    void *context=read_ptr(p+0x3b8);
    MeshRayFn ray=(MeshRayFn)read_ptr(p+0x3b0);
    uintptr_t address=(uintptr_t)ray, base=(uintptr_t)s->game;
    if(!context||address<base+0x1000||address>=base+0x2aa000) return;
    const float *m=(const float *)(p+0x40);
    if(!valid_transform(m)) return;
    MeshRay q={0};
    q.origin=local_point(m,start);
    q.direction=inverse_rotate(m,s->dir);
    q.distance=s->distance;
    int face=ray(context,&q);
    if(face<0||!isfinite(q.distance)||q.distance<=0.0f||q.distance>s->distance) return;
    Vec3 normal=multiply(q.direction,-1);
    /* The normal comes from the actual hit triangle for native mesh rays.
       Other collision proxies use the incoming direction as their fallback. */
    if(address==base+0x60580) {
        const uint8_t *triangles=read_ptr((const uint8_t *)context+0x2a8);
        if(triangles) {
            const uint8_t *tri=triangles+(size_t)face*0x30;
            const void *a=read_ptr(tri+0x10), *b=read_ptr(tri+0x18), *c=read_ptr(tri+0x20);
            if(a&&b&&c) {
                Vec3 va=read_vec(a),vb=read_vec(b),vc=read_vec(c);
                Vec3 n=cross(sub(vb,va),sub(vc,va));
                float len=length(n);
                if(isfinite(len)&&len>0.00001f) normal=multiply(n,1.0f/len);
            }
        }
    }
    if(dot(normal,q.direction)>0) normal=multiply(normal,-1);
    Vec3 position=plus(q.origin,multiply(q.direction,q.distance));
    if(!valid(position)||!valid(normal)) return;
    s->distance=q.distance;
    s->hit=(SurfaceHit){surface_key(node),position,normal,moving};
    s->hit_node=node;s->hit_origin=zone_origin;
    s->found=1;
}
static void test_static(Sweep *s,void *node,Vec3 origin) {
    if(node&&(read_u32((uint8_t *)node+0xc)&0xa00000)) test_mesh(s,node,origin,0);
}
static void test_body(Sweep *s,void *body,Vec3 origin) {
    if(!body) return;
    const uint8_t *p=body;
    uint32_t flags=read_u32(p+0xc);
    /* Native general physics queries skip active character bodies and
       disabled bodies. World objects, including doors, use this mesh. */
    if((flags&0x12000000)==0x12000000||(read_u32(p+8)&0x800)) return;
    if((flags&0xff000000)==0x10000000&&(flags&0x1000)) return;
    test_mesh(s,read_ptr(p+0x18),origin,1);
}
static void scan_full(Sweep *s,const uint8_t *zone,Vec3 origin) {
    unsigned count=read_u32(zone+0x70);
    void *const *list=read_ptr(zone+0x78);
    if(list&&count<1000000) for(unsigned i=0;i<count;++i) test_static(s,list[i],origin);
    count=read_u32(zone+0x60);
    list=read_ptr(zone+0x68);
    if(list&&count<1000000) for(unsigned i=0;i<count;++i) test_body(s,list[i],origin);
}
static int scan_grid(Sweep *s,const uint8_t *zone,Vec3 origin,Vec3 end) {
    int width=(int)read_u32(zone+0x90),height=(int)read_u32(zone+0x94);
    int offset_x=(int)read_u32(zone+0x98),offset_z=(int)read_u32(zone+0x9c);
    void *const *statics=read_ptr(zone+0xa0),*const *dynamics=read_ptr(zone+0xa8);
    if(!statics||!dynamics||width<1||height<1||(int64_t)width*height>10000000) return 0;
    GridCoordFn grid=(GridCoordFn)(s->game+0x1c070);
    /* Engine grid is 600 cm, with the native world-to-cell conversion.
       Include neighboring cells to cover an entire short particle sweep. */
    int x0=grid(fminf(s->start.x,end.x)/600.0f)+offset_x-1;
    int x1=grid(fmaxf(s->start.x,end.x)/600.0f)+offset_x+1;
    int z0=grid(fminf(s->start.z,end.z)/600.0f)+offset_z-1;
    int z1=grid(fmaxf(s->start.z,end.z)/600.0f)+offset_z+1;
    if(x0<0)x0=0;
    if(z0<0)z0=0;
    if(x1>=width)x1=width-1;
    if(z1>=height)z1=height-1;
    if(x0>x1||z0>z1) return 1;
    if(x1-x0>8||z1-z0>8) return 0;
    SurfaceCellCache *cache=NULL;
    if(s->batch) {
        for(unsigned i=0;i<s->batch->count;++i) {
            SurfaceCellCache *c=&s->batch->cells[i];
            if(c->zone==zone&&c->x0==x0&&c->x1==x1&&c->z0==z0&&c->z1==z1) {
                for(unsigned j=0;j<c->count;++j) {
                    if(c->moving[j])test_body(s,c->nodes[j],origin);
                    else test_static(s,c->nodes[j],origin);
                }
                return 1;
            }
        }
        if(s->batch->count<4) {
            cache=&s->batch->cells[s->batch->count];
            cache->zone=zone;cache->x0=x0;cache->x1=x1;cache->z0=z0;cache->z1=z1;cache->count=0;
        }
    }
    for(int z=z0;z<=z1;++z) for(int x=x0;x<=x1;++x) {
        size_t cell=(size_t)z*width+x;
        const uint8_t *link=statics[cell];
        for(unsigned guard=0;link&&guard<10000;++guard) {
            void *node=read_ptr(link+0x18);
            test_static(s,node,origin);
            if(cache) {
                if(cache->count>=256)cache=NULL;
                else {cache->nodes[cache->count]=node;cache->moving[cache->count++]=0;}
            }
            link=read_ptr(link+0x10);
        }
        const uint8_t *body=dynamics[cell];
        for(unsigned guard=0;body&&guard<10000;++guard) {
            test_body(s,(void *)body,origin);
            if(cache) {
                if(cache->count>=256)cache=NULL;
                else {cache->nodes[cache->count]=(void *)body;cache->moving[cache->count++]=1;}
            }
            body=read_ptr(body+0x40);
        }
    }
    if(cache)++s->batch->count;
    return 1;
}
/* Native material registration excludes meshes with flag 0x40000.
   A collision-only static mesh can have a visible sibling in the same
   authored structure. Resolve it only at impact and only within 8 cm. */
static int terrain_mesh(const uint8_t *game,const void *node) {
    return node && (uintptr_t)read_ptr(node)==(uintptr_t)game+TERRAIN_MESH_VMT;
}
static int collision_only_mesh(const uint8_t *node) {
    return node&&((read_u32(node+0xc)&0x40000)||(int32_t)read_u32(node+0x1c8)<0);
}
static int renderable_static(const uint8_t *node) {
    return node && (read_u32(node+8)&0x5f)==9 &&
        !(read_u32(node+0xc)&0x40000) && read_u32(node+0xe0)!=0 &&
        (int32_t)read_u32(node+0x1c8)>=0 && !read_ptr(node+0x160);
}
static void resolve_static_receiver(Sweep *s) {
    const uint8_t *node=s->hit_node;
    if(!collision_only_mesh(node)||s->hit.moving||terrain_mesh(s->game,node))return;
    const uint8_t *parent=read_ptr(node+0x128);
    void *scene=read_ptr(node+0x130);
    if(!parent||!scene)return;
    int32_t last=(int32_t)read_u32(parent+0x118);
    void *const *children=read_ptr(parent+0x120);
    if(!children||last<0||last>=64)return;
    float start_offset=fmaxf(0,s->distance-8.0f);
    Sweep visual={.game=s->game,.start=plus(s->start,multiply(s->dir,start_offset)),
        .dir=s->dir,.distance=s->distance+8.0f-start_offset};
    unsigned ray_budget=8;
    for(int32_t i=0;i<=last&&ray_budget;++i) {
        uint8_t *candidate=children[i];
        if(candidate==node||!renderable_static(candidate)||
            read_ptr(candidate+0x128)!=parent||read_ptr(candidate+0x130)!=scene||
            (uintptr_t)read_ptr(candidate+0x3b0)!=(uintptr_t)s->game+0x60580||
            read_ptr(candidate+0x3b8)!=candidate||!read_ptr(candidate+0x2a8))continue;
        if(!sphere_hit(sub(visual.start,s->hit_origin),visual.dir,visual.distance,candidate))continue;
        --ray_budget;
        test_mesh(&visual,candidate,s->hit_origin,0);
    }
    if(visual.found)s->hit=visual.hit;
}
static int project_static_scene(Sweep *s) {
    const uint8_t *node=s->hit_node;
    if(!collision_only_mesh(node)||s->hit.moving)return 0;
    SurfaceKey key=scene_key(read_ptr(node+0x130));
    const float *m=(const float *)(node+0x40);
    if(!key.low&&!key.high)return 0;
    if(!valid_transform(m))return 0;
    Vec3 position=world_point(m,s->hit.position);
    Vec3 normal=rotate(m,s->hit.normal);
    float n=length(normal);
    if(!valid(position)||!valid(normal)||!isfinite(n)||n<=0.00001f)return 0;
    s->hit.key=key;s->hit.position=position;s->hit.normal=multiply(normal,1.0f/n);
    return 1;
}
int sweep_surfaces_batch(uint8_t *game,Vec3 from,Vec3 to,SurfaceHit *hit,SurfaceSweepBatch *batch) {
    if(!game||!hit||!valid(from)||!valid(to)) return 0;
    Vec3 delta=sub(to,from);
    float distance=length(delta);
    if(distance<0.05f||distance>150.0f) return 0;
    const uint8_t *world=read_ptr(game+0x49b940);
    if(!world) return 0;
    unsigned count=read_u32(world+0x90);
    void *const *zones=read_ptr(world+0x98);
    if(!zones||count>4096) return 0;
    const uint8_t *root=read_ptr(world+0x48);
    int grid_enabled=root&&(read_u32(root+0xc)&0x2000000);
    Sweep s={.game=game,.batch=batch,.start=from,.dir=multiply(delta,1.0f/distance),.distance=distance};
    /* Run at the existing ground-query site, on the physics thread. */
    uint8_t saved=game[0x5b4460]; game[0x5b4460]=1;
    for(unsigned i=0;i<count;++i) {
        const uint8_t *zone=zones[i];
        if(!zone) continue;
        const uint8_t *node=read_ptr(zone+0xd8);
        if(!node) continue;
        Vec3 origin=read_vec(node+100);
        if(!valid(origin)) continue;
        if(!grid_enabled||!scan_grid(&s,zone,origin,to)) scan_full(&s,zone,origin);
    }
    if(s.found) {
        if(batch) {
            const uint8_t *node=s.hit_node;
            batch->collision_key=s.hit.key;
            batch->collision_flags=read_u32(node+0xc);
            batch->collision_mask=read_u32(node+0xe0);
            batch->collision_materials=(int32_t)read_u32(node+0x1c8)+1;
        }
        SurfaceKey physical=s.hit.key;
        resolve_static_receiver(&s);
        int remapped=!surface_key_equal(s.hit.key,physical);
        /* If a collision-only static mesh has no visual sibling, project in
           its native scene coordinates. Keep the collision node as lifetime
           owner so unloading it still removes the mark. */
        int scene_projection=!remapped&&project_static_scene(&s);
        if(batch){batch->remapped=remapped;batch->scene_projection=scene_projection;batch->scene_origin=s.hit_origin;
            batch->terrain_projection=scene_projection&&terrain_mesh(game,s.hit_node);}
        *hit=s.hit;
    }
    game[0x5b4460]=saved;
    return s.found;
}
int sweep_surfaces(uint8_t *game,Vec3 from,Vec3 to,SurfaceHit *hit) {
    return sweep_surfaces_batch(game,from,to,hit,NULL);
}

void decal_store_clear(DecalStore *store,uint32_t now) {
    free(store->items);
    *store=(DecalStore){.time_origin=now};
}
int decal_store_prune(DecalStore *store,uint32_t now,int limit,int lifetime) {
    size_t remove=0;
    /* Birth order is maintained on insertion and when merging a decal. */
    if(lifetime>=0)
        while(remove<store->count&&(uint32_t)(now-store->items[remove].born)>=(uint32_t)lifetime*1000u)++remove;
    if(limit>=0&&store->count-remove>(size_t)limit)remove=store->count-(size_t)limit;
    if(!remove)return 0;
    store->count-=remove;
    memmove(store->items,store->items+remove,store->count*sizeof(*store->items));
    return 1;
}
int decal_store_add_owned(DecalStore *store,const SurfaceHit *hit,SurfaceKey owner,Vec3 scene_origin,int terrain_only,float radius,uint32_t now,int limit,
                          int lifetime,DecalAppearance appearance) {
    if(limit==0||!valid(hit->position)||!valid(hit->normal)||!valid(scene_origin)||!isfinite(radius)||radius<=0||radius>100) return 0;
    decal_store_prune(store,now,limit,lifetime);
    for(size_t i=0;i<store->count;++i) {
        SurfaceDecal *d=&store->items[i];
        if(!surface_key_equal(d->key,hit->key)||!surface_key_equal(d->lifetime_owner,owner)||dot(d->normal,hit->normal)<0.7f||
            !same_origin(d->scene_origin,scene_origin)||d->terrain_only!=terrain_only) continue;
        Vec3 delta=sub(d->position,hit->position);
        float merge=fminf(radius,d->radius)*0.35f;
        if(dot(delta,delta)<merge*merge) {
            SurfaceDecal updated=*d;
            /* A refreshed stain keeps its original size and selected atlas layer. */
            updated.born=now;
            memmove(d,d+1,(store->count-i-1)*sizeof(*d));
            store->items[store->count-1]=updated;
            return 1;
        }
    }
    if(limit>0&&store->count>=(size_t)limit) {
        memmove(store->items,store->items+1,(store->count-1)*sizeof(*store->items));
        --store->count;
    }
    if(store->count==store->capacity) {
        size_t capacity=store->capacity?store->capacity*2:128;
        if(capacity<store->capacity||capacity>SIZE_MAX/sizeof(*store->items)) return 0;
        SurfaceDecal *items=realloc(store->items,capacity*sizeof(*items));
        if(!items) return 0;
        store->items=items; store->capacity=capacity;
    }
    store->items[store->count++]=(SurfaceDecal){hit->key,hit->position,hit->normal,radius,now,appearance,owner,scene_origin,terrain_only};
    return 1;
}
int decal_store_add_styled(DecalStore *store,const SurfaceHit *hit,float radius,uint32_t now,int limit,
                          int lifetime,DecalAppearance appearance) {
    return decal_store_add_owned(store,hit,hit->key,(Vec3){0,0,0},0,radius,now,limit,lifetime,appearance);
}
int decal_store_add(DecalStore *store,const SurfaceHit *hit,float radius,uint32_t now,int limit,int lifetime) {
    return decal_store_add_styled(store,hit,radius,now,limit,lifetime,
        (DecalAppearance){.cosine=1,.intensity=1,.inverse_u=1,.inverse_v=1});
}
int decal_store_remove(DecalStore *store,SurfaceKey key) {
    size_t out=0;
    for(size_t i=0;i<store->count;++i)
        if(!surface_key_equal(store->items[i].key,key)&&!surface_key_equal(store->items[i].lifetime_owner,key)) store->items[out++]=store->items[i];
    int changed=out!=store->count; store->count=out;
    return changed;
}
static size_t power2(size_t desired) {
    size_t n=1;
    while(n<desired) { if(n>SIZE_MAX/2)return 0; n*=2; }
    return n;
}
static int cell(float value) { return (int)floorf(value/CELL_SIZE); }
void decal_snapshot_free(DecalSnapshot *snapshot) {
    free(snapshot->data); free(snapshot->keys); free(snapshot->bounds); *snapshot=(DecalSnapshot){0};
}
static size_t snapshot_key_index(const DecalSnapshot *snapshot,SurfaceKey key) {
    if(!snapshot->keys||(!key.low&&!key.high))return SIZE_MAX;
    size_t i=cell_hash(0,0,0,key)&snapshot->key_mask;
    for(size_t n=0;n<=snapshot->key_mask;++n,i=(i+1)&snapshot->key_mask) {
        SurfaceKey k=snapshot->keys[i];
        if(!k.low&&!k.high)return SIZE_MAX;
        if(surface_key_equal(k,key))return i;
    }
    return SIZE_MAX;
}
int decal_snapshot_contains(const DecalSnapshot *snapshot,SurfaceKey key) {
    return snapshot_key_index(snapshot,key)!=SIZE_MAX;
}
/* Bounded common spatial filter for the standard and dedicated terrain
   renderers; the shader performs the exact per-fragment lookup. */
static int scene_bounds_intersect(const DecalSnapshot *snapshot,SurfaceKey k,Vec3 bounds_min,Vec3 bounds_max,
                                  Vec3 center,Vec3 extent) {
    if(center.x+extent.x<bounds_min.x||center.x-extent.x>bounds_max.x||
       center.y+extent.y<bounds_min.y||center.y-extent.y>bounds_max.y||
       center.z+extent.z<bounds_min.z||center.z-extent.z>bounds_max.z)return 0;
    /* For small receivers, refine the scene AABB against at most 16
       occupied-cell lookups. Large meshes use the conservative AABB. */
    int x0=cell(fmaxf(bounds_min.x,center.x-extent.x)),x1=cell(fminf(bounds_max.x,center.x+extent.x));
    int y0=cell(fmaxf(bounds_min.y,center.y-extent.y)),y1=cell(fminf(bounds_max.y,center.y+extent.y));
    int z0=cell(fmaxf(bounds_min.z,center.z-extent.z)),z1=cell(fminf(bounds_max.z,center.z+extent.z));
    int64_t cells=(int64_t)(x1-x0+1)*(y1-y0+1)*(z1-z0+1);
    if(cells>0&&cells<=16&&snapshot->data&&snapshot->count>4) {
        uint32_t mask=(uint32_t)snapshot->data[0].x;
        int occupied=0;
        for(int z=z0;z<=z1&&!occupied;++z)
            for(int y=y0;y<=y1&&!occupied;++y)
                for(int x=x0;x<=x1&&!occupied;++x) {
                    size_t bucket=1+(cell_hash(x,y,z,k)&mask);
                    if(bucket>=snapshot->count)continue;
                    int link=(int)snapshot->data[bucket].x;
                    for(unsigned step=0;step<16&&link>=0&&(size_t)link+1<snapshot->count;++step) {
                        GpuVec4 e=snapshot->data[link],owner=snapshot->data[link+1];
                        if(e.x==x&&e.y==y&&e.z==z&&owner.x==k.low&&owner.y==k.high&&owner.z==k.signature) {
                            occupied=1;break;
                        }
                        int next=(int)e.w;if(next>=link)break;
                        link=next;
                        /* A dense bucket is conservatively accepted; the GPU
                           retains its own validated 256-candidate limit. */
                        if(step==15&&link>=0)occupied=1;
                    }
                }
        if(!occupied)return 0;
    }
    return 1;
}
int decal_scene_receiver(const DecalSnapshot *snapshot,const void *mesh,SurfaceKey *key,float matrix[16]) {
    if(!snapshot->generic_scene_count||!mesh)return 0;
    const uint8_t *node=mesh;
    SurfaceKey k=scene_key(read_ptr(node+0x130));*key=k;
    if(!renderable_static(mesh))return 0;
    size_t index=snapshot_key_index(snapshot,k);
    if(index==SIZE_MAX||!snapshot->bounds[index].has_generic)return 0;
    DecalBounds b=snapshot->bounds[index];
    Vec3 center=read_vec(node+0x20);
    float radius;memcpy(&radius,node+0x2c,4);
    if(!valid(center)||!isfinite(radius)||radius<0||
        !scene_bounds_intersect(snapshot,k,b.generic_min,b.generic_max,center,(Vec3){radius,radius,radius}))return 0;
    const float *m=(const float *)(node+0x40);
    if(!valid_transform(m))return 0;
    const float transform[16]={m[0],m[1],m[2],0,m[3],m[4],m[5],0,m[6],m[7],m[8],0,m[9],m[10],m[11],1};
    memcpy(matrix,transform,sizeof(transform));
    return 1;
}
int decal_terrain_receiver(const DecalSnapshot *snapshot,const uint8_t *game,const void *chunk,SurfaceKey *key,Vec3 *origin) {
    if(!snapshot->scene_count||!chunk)return 0;
    const uint8_t *node=chunk;
    SurfaceKey k=scene_key(read_ptr(node+0x130));*key=k;
    size_t index=snapshot_key_index(snapshot,k);
    if(index==SIZE_MAX||!snapshot->bounds[index].origin_consistent)return 0;
    /* The native terrain selector is already proof of a renderable chunk.
       Its inherited mesh sphere is usable when present, irrespective of
       the ordinary-material exclusion flag. Unknown bounds are conservative. */
    if((read_u32(node+8)&0x5f)==9) {
        Vec3 center=read_vec(node+0x20);
        float radius;memcpy(&radius,node+0x2c,4);
        if(valid(center)&&isfinite(radius)&&radius>0) {
            Vec3 extent={radius,radius,radius};
            /* TTerrainMesh initializes its X/Z half extents at +0x30/+0x38.
               Use the square tile footprint, retaining the conservative Y
               bound and a small margin for numerical/edge differences. */
            if(terrain_mesh(game,chunk)) {
                Vec3 half=read_vec(node+0x30);
                if(valid(half)&&half.x>0&&half.z>0&&half.x<=radius&&half.z<=radius) {
                    extent.x=half.x+1.0f;extent.z=half.z+1.0f;
                }
            }
            DecalBounds b=snapshot->bounds[index];
            if(!scene_bounds_intersect(snapshot,k,b.min,b.max,center,extent))return 0;
        }
    }
    *origin=snapshot->bounds[index].origin;
    return 1;
}
int decal_terrain_projection(const float native_model[16],Vec3 origin,float projection[16]) {
    if(!valid(origin))return 0;
    for(unsigned i=0;i<16;++i)if(!isfinite(native_model[i]))return 0;
    if(fabsf(native_model[3])>0.001f||fabsf(native_model[7])>0.001f||
        fabsf(native_model[11])>0.001f||fabsf(native_model[15]-1.0f)>0.001f)return 0;
    memcpy(projection,native_model,16*sizeof(float));
    projection[12]-=origin.x;projection[13]-=origin.y;projection[14]-=origin.z;
    return valid((Vec3){projection[12],projection[13],projection[14]});
}
int decal_snapshot_build(const DecalStore *store,DecalSnapshot *snapshot) {
    size_t entries=0;
    for(size_t i=0;i<store->count;++i) {
        const SurfaceDecal *d=&store->items[i];
        size_t nx=(size_t)(cell(d->position.x+d->radius)-cell(d->position.x-d->radius)+1);
        size_t ny=(size_t)(cell(d->position.y+d->radius)-cell(d->position.y-d->radius)+1);
        size_t nz=(size_t)(cell(d->position.z+d->radius)-cell(d->position.z-d->radius)+1);
        if(entries>MAX_INDEX-nx*ny*nz)return 0;
        entries+=nx*ny*nz;
    }
    size_t buckets=power2(entries*2+16), keys=power2(store->count*2+16);
    if(!buckets||!keys) return 0;
    size_t total=1+buckets+store->count*4+entries*2;
    if(total>MAX_INDEX)return 0; /* float indices in the GPU layout */
    /* Retain allocated buffers over revisions. Every occupied record is
       overwritten below; only the hash table needs clearing. */
    if(total>snapshot->capacity) {
        size_t capacity=power2(total);
        GpuVec4 *data=realloc(snapshot->data,capacity*sizeof(*data));
        if(!data)return 0;
        memset(data+snapshot->capacity,0,(capacity-snapshot->capacity)*sizeof(*data));
        snapshot->data=data;snapshot->capacity=capacity;
    }
    if(keys>snapshot->key_capacity) {
        SurfaceKey *data=realloc(snapshot->keys,keys*sizeof(*data));
        if(!data)return 0;
        snapshot->keys=data;
        DecalBounds *bounds=realloc(snapshot->bounds,keys*sizeof(*bounds));
        if(!bounds)return 0;
        snapshot->bounds=bounds;snapshot->key_capacity=keys;
    }
    DecalSnapshot next=*snapshot;
    next.count=total;next.key_mask=keys-1;next.max_chain=0;next.scene_count=0;next.generic_scene_count=0;
    memset(next.keys,0,keys*sizeof(*next.keys));
    next.data[0]=(GpuVec4){(float)(buckets-1),(float)store->count,(float)total,0};
    for(size_t i=0;i<buckets;++i)next.data[1+i]=(GpuVec4){-1,0,0,0};
    size_t records=1+buckets, cursor=records+store->count*4;
    for(size_t i=0;i<store->count;++i) {
        const SurfaceDecal *d=&store->items[i];
        size_t record=records+4*i;
        next.data[record]=(GpuVec4){d->position.x,d->position.y,d->position.z,d->radius};
        next.data[record+1]=(GpuVec4){d->normal.x,d->normal.y,d->normal.z,(float)(d->born-store->time_origin)/1000.0f};
        /* Precompose the signed per-axis scale with the rotation once when
           publishing a revision. The shader consumes the same transform
           for every triplanar projection and every packed map. */
        next.data[record+2]=(GpuVec4){d->appearance.cosine*d->appearance.inverse_u,
            -d->appearance.sine*d->appearance.inverse_v,
            (float)d->appearance.layer,d->appearance.intensity};
        next.data[record+3]=(GpuVec4){d->appearance.sine*d->appearance.inverse_u,
            d->appearance.cosine*d->appearance.inverse_v,
            (float)d->appearance.blend_layer,d->appearance.blend_weight};
        size_t k=cell_hash(0,0,0,d->key)&next.key_mask;
        size_t probes=0;
        while((next.keys[k].low||next.keys[k].high)&&!surface_key_equal(next.keys[k],d->key)) {
            if(++probes>=keys)return 0;
            k=(k+1)&next.key_mask;
        }
        if((d->key.low&1u)&&d->key.signature==0x53434eu) {
            Vec3 lo=sub(d->position,(Vec3){d->radius,d->radius,d->radius});
            Vec3 hi=plus(d->position,(Vec3){d->radius,d->radius,d->radius});
            if(!next.keys[k].low&&!next.keys[k].high) {
                next.bounds[k]=(DecalBounds){.min=lo,.max=hi,.origin=d->scene_origin,.origin_consistent=1};++next.scene_count;
            } else {
                DecalBounds *b=&next.bounds[k];
                if(!same_origin(b->origin,d->scene_origin))b->origin_consistent=0;
                b->min=min_vec(b->min,lo);
                b->max=max_vec(b->max,hi);
            }
            DecalBounds *b=&next.bounds[k];
            if(!d->terrain_only) {
                if(!b->has_generic) {
                    b->generic_min=lo;b->generic_max=hi;b->has_generic=1;
                    ++next.generic_scene_count;
                } else {
                    b->generic_min=min_vec(b->generic_min,lo);
                    b->generic_max=max_vec(b->generic_max,hi);
                }
            }
        }
        next.keys[k]=d->key;
        int xmin=cell(d->position.x-d->radius),xmax=cell(d->position.x+d->radius);
        int ymin=cell(d->position.y-d->radius),ymax=cell(d->position.y+d->radius);
        int zmin=cell(d->position.z-d->radius),zmax=cell(d->position.z+d->radius);
        for(int z=zmin;z<=zmax;++z)
            for(int y=ymin;y<=ymax;++y)
                for(int x=xmin;x<=xmax;++x) {
                    size_t bucket=1+(cell_hash(x,y,z,d->key)&(buckets-1));
                    next.data[cursor]=(GpuVec4){(float)x,(float)y,(float)z,next.data[bucket].x};
                    next.data[cursor+1]=(GpuVec4){(float)d->key.low,(float)d->key.high,(float)d->key.signature,(float)record};
                    next.data[bucket].x=(float)cursor;
                    unsigned chain=(unsigned)(++next.data[bucket].y);
                    if(chain>next.max_chain)next.max_chain=chain;
                    cursor+=2;
                }
    }
    *snapshot=next;
    return 1;
}
