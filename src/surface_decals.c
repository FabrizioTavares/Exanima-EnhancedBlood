#include "surface_decals.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#define CELL_SIZE 64.0f
#define MAX_INDEX 16777215u

static uint32_t read_u32(const void *p) { uint32_t v; memcpy(&v,p,4); return v; }
static void *read_ptr(const void *p) { void *v; memcpy(&v,p,sizeof(v)); return v; }
static Vec3 read_vec(const void *p) { Vec3 v; memcpy(&v,p,sizeof(v)); return v; }
static Vec3 minus(Vec3 a,Vec3 b) { return (Vec3){a.x-b.x,a.y-b.y,a.z-b.z}; }
static Vec3 plus(Vec3 a,Vec3 b) { return (Vec3){a.x+b.x,a.y+b.y,a.z+b.z}; }
static Vec3 multiply(Vec3 v,float f) { return (Vec3){v.x*f,v.y*f,v.z*f}; }
static float dot(Vec3 a,Vec3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
static Vec3 cross(Vec3 a,Vec3 b) {
    return (Vec3){a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};
}
static float magnitude(Vec3 v) { return sqrtf(dot(v,v)); }
static int valid(Vec3 v) {
    return isfinite(v.x)&&isfinite(v.y)&&isfinite(v.z)&&
        fabsf(v.x)<1e7f&&fabsf(v.y)<1e7f&&fabsf(v.z)<1e7f;
}
static uint32_t hash(uint32_t v) {
    v^=v>>16; v*=0x7feb352du; v^=v>>15; v*=0x846ca68bu; return v^(v>>16);
}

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
    int found;
    void *seen[512];
    unsigned seen_count;
} Sweep;

static Vec3 inverse_rotate(const float *m,Vec3 v) {
    return (Vec3){dot(v,(Vec3){m[0],m[1],m[2]}),dot(v,(Vec3){m[3],m[4],m[5]}),dot(v,(Vec3){m[6],m[7],m[8]})};
}
static int valid_matrix(const float *m) {
    for(unsigned i=0;i<12;++i) if(!isfinite(m[i])) return 0;
    for(unsigned i=0;i<9;i+=3) {
        float n=magnitude((Vec3){m[i],m[i+1],m[i+2]});
        if(n<0.8f||n>1.2f) return 0;
    }
    return 1;
}
static int sphere_hit(Vec3 start,Vec3 dir,float max_distance,const uint8_t *node) {
    Vec3 center=read_vec(node+0x20);
    float radius;
    memcpy(&radius,node+0x2c,4);
    if(!valid(center)||!isfinite(radius)||radius<0) return 0;
    Vec3 delta=minus(center,start);
    float along=fminf(max_distance,fmaxf(0,dot(delta,dir)));
    Vec3 closest=minus(delta,multiply(dir,along));
    return dot(closest,closest)<=(radius+0.1f)*(radius+0.1f);
}
static void test_mesh(Sweep *s,void *node,Vec3 zone_origin,int moving) {
    if(!node) return;
    const uint8_t *p=node;
    if((read_u32(p+8)&0x5f)!=9) return;
    Vec3 start=minus(s->start,zone_origin);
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
    if(!valid_matrix(m)) return;
    MeshRay q={0};
    q.origin=inverse_rotate(m,minus(start,(Vec3){m[9],m[10],m[11]}));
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
                Vec3 n=cross(minus(vb,va),minus(vc,va));
                float len=magnitude(n);
                if(isfinite(len)&&len>0.00001f) normal=multiply(n,1.0f/len);
            }
        }
    }
    if(dot(normal,q.direction)>0) normal=multiply(normal,-1);
    Vec3 position=plus(q.origin,multiply(q.direction,q.distance));
    if(!valid(position)||!valid(normal)) return;
    s->distance=q.distance;
    s->hit=(SurfaceHit){surface_key(node),position,normal,moving};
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
int sweep_surfaces_batch(uint8_t *game,Vec3 from,Vec3 to,SurfaceHit *hit,SurfaceSweepBatch *batch) {
    if(!game||!hit||!valid(from)||!valid(to)) return 0;
    Vec3 delta=minus(to,from);
    float distance=magnitude(delta);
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
    game[0x5b4460]=saved;
    if(s.found) *hit=s.hit;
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
int decal_store_add_styled(DecalStore *store,const SurfaceHit *hit,float radius,uint32_t now,int limit,
                          int lifetime,DecalAppearance appearance) {
    if(limit==0||!valid(hit->position)||!valid(hit->normal)||!isfinite(radius)||radius<=0||radius>100) return 0;
    decal_store_prune(store,now,limit,lifetime);
    for(size_t i=0;i<store->count;++i) {
        SurfaceDecal *d=&store->items[i];
        if(!surface_key_equal(d->key,hit->key)||dot(d->normal,hit->normal)<0.7f) continue;
        Vec3 delta=minus(d->position,hit->position);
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
    store->items[store->count++]=(SurfaceDecal){hit->key,hit->position,hit->normal,radius,now,appearance};
    return 1;
}
int decal_store_add(DecalStore *store,const SurfaceHit *hit,float radius,uint32_t now,int limit,int lifetime) {
    return decal_store_add_styled(store,hit,radius,now,limit,lifetime,
        (DecalAppearance){.cosine=1,.intensity=1,.inverse_u=1,.inverse_v=1});
}
int decal_store_remove(DecalStore *store,SurfaceKey key) {
    size_t out=0;
    for(size_t i=0;i<store->count;++i)
        if(!surface_key_equal(store->items[i].key,key)) store->items[out++]=store->items[i];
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
    free(snapshot->data); free(snapshot->keys); *snapshot=(DecalSnapshot){0};
}
int decal_snapshot_contains(const DecalSnapshot *snapshot,SurfaceKey key) {
    if(!snapshot->keys||(!key.low&&!key.high)) return 0;
    size_t i=cell_hash(0,0,0,key)&snapshot->key_mask;
    for(size_t n=0;n<=snapshot->key_mask;++n,i=(i+1)&snapshot->key_mask) {
        SurfaceKey k=snapshot->keys[i];
        if(!k.low&&!k.high)return 0;
        if(surface_key_equal(k,key))return 1;
    }
    return 0;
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
        snapshot->keys=data;snapshot->key_capacity=keys;
    }
    DecalSnapshot next=*snapshot;
    next.count=total;next.key_mask=keys-1;next.max_chain=0;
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
