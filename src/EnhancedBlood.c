#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "hearth_sdk.h"
#include "surface_decals.h"

#define OWNER L"EnhancedBlood"
#define GAME_VERSION L"EX-00602000-F12F27F3"
#define MAX_PARTICLES 4096
#define MAX_SEGMENTS 8192
#define MAX_BLEEDS 64
#define MAX_DRIPS 128
#define MAX_LIFETIME_MULTIPLIER 5
#define TEX_SIZE 48
#define ATLAS_SIZE 64
#define UBO_TARGET 0x8A11
#define UBO_BINDING 0x8A28
#define UBO_MAX_BINDINGS 0x8A2F
#define UBO_MAX_SIZE 0x8A30
#define UBO_SLOT 7
#define SSBO_TARGET 0x90D2
#define SSBO_BINDING 0x90D3
#define SSBO_MAX_BINDINGS 0x90DD
#define SSBO_MAX_SIZE 0x90DE
#define SSBO_INTERFACE 0x92E6
#define SSBO_SLOT 7
#define GL_DYNAMIC_DRAW_VALUE 0x88E8
#define GL_COMPILE_STATUS_VALUE 0x8B81

typedef struct { Vec3 current, previous; } Particle;
typedef struct { uint32_t generation; unsigned char sampled, deposited; } Track;
typedef struct { Vec3 from, to; uint32_t index, generation, epoch; } Segment;
typedef struct {
    void *actor, *node, *body;
    Vec3 body_local, actor_local;
    uint32_t start, end, last;
    float severity, credit;
} Bleed;
typedef struct { Vec3 point; uint32_t epoch; } Drip;
typedef struct {
    int count, atlas_available, atlas_percent, reserved;
    uint32_t texels[TEX_SIZE * TEX_SIZE];
    uint32_t atlas_alpha[ATLAS_SIZE * ATLAS_SIZE / 4];
} BloodBlock;

_Static_assert(sizeof(Particle)==24,"Unexpected particle layout");
_Static_assert(offsetof(BloodBlock,texels)==16,"Unexpected uniform layout");
_Static_assert(offsetof(BloodBlock,atlas_alpha)==16+TEX_SIZE*TEX_SIZE*4,"Unexpected atlas layout");
_Static_assert(sizeof(BloodBlock)<=16384,"Uniform block exceeds GL 3.2 minimum");

typedef void (*UpdateFn)(void *, int, int);
typedef Particle *(*SpawnFn)(void *, void *);
typedef void (*ConfigureFn)(void *, const void *, uint32_t);
typedef void (*ParticleTickFn)(void *, uint32_t);
typedef void (*ActorTickFn)(void *);
typedef unsigned char (*DamageFn)(void *, float, float, unsigned char);
typedef void (*SprayFn)(void *, const Vec3 *, const Vec3 *, float, void *);
typedef unsigned char (*RayFn)(const Vec3 *, const Vec3 *, float, Vec3 *);
typedef void *(*ResolveFn)(const char *);
typedef void (*ResetFn)(void);
typedef void (*DrawMeshFn)(void *,void *,int);
typedef void (*DestroyMeshFn)(void *,intptr_t);
typedef void (*RenderGlobalsFn)(void *,void *);
typedef void (APIENTRY *ShaderSourceFn)(GLuint, GLsizei, const char *const *, const GLint *);
typedef void (APIENTRY *UseProgramFn)(GLuint);
typedef void (APIENTRY *CompileShaderFn)(GLuint);
typedef void (APIENTRY *GetShaderivFn)(GLuint, GLenum, GLint *);
typedef void (APIENTRY *GenBuffersFn)(GLsizei, GLuint *);
typedef void (APIENTRY *BindBufferFn)(GLenum, GLuint);
typedef void (APIENTRY *BufferDataFn)(GLenum, intptr_t, const void *, GLenum);
typedef void (APIENTRY *BufferSubDataFn)(GLenum, intptr_t, intptr_t, const void *);
typedef void (APIENTRY *BindBufferBaseFn)(GLenum, GLuint, GLuint);
typedef void (APIENTRY *GetIntegeriFn)(GLenum, GLuint, GLint *);
typedef GLuint (APIENTRY *GetBlockIndexFn)(GLuint, const char *);
typedef void (APIENTRY *BlockBindingFn)(GLuint, GLuint, GLuint);
typedef GLint (APIENTRY *GetUniformLocationFn)(GLuint, const char *);
typedef void (APIENTRY *Uniform1iFn)(GLint, GLint);
typedef void (APIENTRY *Uniform3iFn)(GLint, GLint, GLint, GLint);
typedef void (APIENTRY *Uniform1fFn)(GLint, GLfloat);
typedef GLuint (APIENTRY *GetResourceIndexFn)(GLuint, GLenum, const char *);
typedef void (APIENTRY *StorageBindingFn)(GLuint, GLuint, GLuint);

static uint8_t *game;
static HearthLogFn logger;
static UpdateFn next_update;
static SpawnFn next_spawn;
static ConfigureFn next_configure;
static ParticleTickFn next_particle_tick;
static ActorTickFn next_actor_tick;
static DamageFn next_damage;
static SprayFn next_spray_large, next_spray_small;
static RayFn next_ray;
static ResolveFn next_resolve_use,next_resolve_matrix,next_resolve_draw;
static UseProgramFn native_use;
typedef void (APIENTRY *MatrixFn)(GLint,GLsizei,GLboolean,const GLfloat *);
typedef void (APIENTRY *DrawElementsFn)(GLenum,GLsizei,GLenum,const void *);
static MatrixFn native_matrix;
static DrawElementsFn native_draw_elements;
static DrawMeshFn next_draw_direct,next_draw_advanced;
static DestroyMeshFn next_destroy_mesh;
static RenderGlobalsFn next_render_globals;
static LONG scene_serial;
static SRWLOCK lock = SRWLOCK_INIT;
static SRWLOCK collision_lock = SRWLOCK_INIT;
static LARGE_INTEGER collision_frequency;
static int64_t collision_window,collision_spent;
static Track tracked[MAX_PARTICLES];
static Segment queue[MAX_SEGMENTS];
static Bleed bleeds[MAX_BLEEDS];
static Drip drips[MAX_DRIPS];
static unsigned drip_read, drip_count;
static void *configured_emitter;
static int native_lifetime, applied_multiplier;
static _Thread_local void *last_victim;
static _Thread_local float last_red_damage;
static _Thread_local uint32_t last_damage_time;
static unsigned read_index, queue_count;
static uint32_t generation, epoch = 1, revision = 1;
static void *emitter;
static BloodBlock block;
static DecalStore decals;
static DecalSnapshot snapshot;
static LONG enabled=1,density=50,stain_limit=1000,scale_percent=100,decal_lifetime=180;
static LONG longer_lifetime = 1, lifetime_multiplier = 3, bleeding = 0;
enum { BLEED_CONSTANT=1, BLEED_LINEAR, BLEED_QUADRATIC, BLEED_EXPONENTIAL, BLEED_SMOOTH };
static LONG bleed_curve = BLEED_QUADRATIC, bleed_duration_choice = 3, bleed_rate_percent = 100;
static LONG first_bleed, first_drip, lifetime_logged;
static LONG first_deposit, loaded;
static LONG first_object_deposit,first_wall_deposit,first_rendered_decal,storage_failed;
static volatile LONG pending_sweeps, live_decal_count, pending_bleeds, pending_drips;
static const HearthSettingsApiV1 *settings_api;

static void log_message(const wchar_t *msg) { if (logger) logger(msg); }
static Vec3 sub(Vec3 a, Vec3 b) { return (Vec3){a.x-b.x,a.y-b.y,a.z-b.z}; }
static float length(Vec3 v) { return sqrtf(v.x*v.x+v.y*v.y+v.z*v.z); }
static int valid(Vec3 v) {
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z) &&
        fabsf(v.x)<1e7f && fabsf(v.y)<1e7f && fabsf(v.z)<1e7f;
}
static uint32_t u32(const void *p) { uint32_t v; memcpy(&v,p,4); return v; }
static void set_u32(void *p,uint32_t v) { memcpy(p,&v,4); }
static void *ptr(const void *p) { void *v; memcpy(&v,p,sizeof(v)); return v; }
static unsigned hash(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; return x ^ (x >> 16);
}
static int active(LONG *value) { return InterlockedCompareExchange(value,0,0)!=0; }
static uint32_t simulation_time(void) { return u32(game+0x49b970); }
static int reached(uint32_t now,uint32_t target) { return (int32_t)(now-target)>=0; }
static void clear_bleeds_locked(void) {
    memset(bleeds,0,sizeof(bleeds));
    drip_read=drip_count=0;
    InterlockedExchange(&pending_bleeds,0);
    InterlockedExchange(&pending_drips,0);
}

static void reset_locked(void) {
    memset(tracked,0,sizeof(tracked));
    clear_bleeds_locked();
    read_index=queue_count=0;
    InterlockedExchange(&pending_sweeps,0);
    decal_store_clear(&decals,simulation_time());
    block.count=0;
    InterlockedExchange(&live_decal_count,0);
    emitter=NULL;
    ++epoch; ++revision;
    InterlockedIncrement(&scene_serial);
}
static void observe_emitter(void *self);

/* The blood-only descriptor is configured before the engine allocates its
   particle arrays. Reserve enough slots for every supported lifetime. */
static int requested_multiplier(void) {
    if(!active(&enabled) || !active(&longer_lifetime)) return 1;
    int n=InterlockedCompareExchange(&lifetime_multiplier,0,0);
    return n<1?1:n>MAX_LIFETIME_MULTIPLIER?MAX_LIFETIME_MULTIPLIER:n;
}
static void configure_blood(void *self,const void *descriptor,uint32_t extra) {
    next_configure(self,descriptor,extra);
    uint8_t *p=self;
    int base=(int)u32(p+0x114), capacity=(int)u32(p+0xc0);
    if(base<1 || base>1000 || capacity<1 || capacity>=MAX_PARTICLES) return;
    configured_emitter=self;
    native_lifetime=base;
    applied_multiplier=requested_multiplier();
    int expanded=capacity*MAX_LIFETIME_MULTIPLIER;
    if(expanded>=MAX_PARTICLES) expanded=MAX_PARTICLES-1;
    set_u32(p+0xc0,(uint32_t)expanded);
    set_u32(p+0x114,(uint32_t)(base*applied_multiplier));
    set_u32(p+0x11c,(uint32_t)(base*applied_multiplier));
    wchar_t line[160];
    swprintf(line,160,L"Blood spray lifetime %dx (%d native ticks), particle capacity %d.",
             applied_multiplier,base*applied_multiplier,expanded+1);
    log_message(line);
}
static void synchronize_lifetime(void *self) {
    if(self!=configured_emitter || native_lifetime<1 || applied_multiplier<1) return;
    int desired=requested_multiplier();
    if(desired==applied_multiplier) return;
    uint8_t *p=self;
    int capacity=(int)u32(p+0xc0);
    int *life=ptr(p+0xd0);
    if(!life || capacity<1 || capacity>=MAX_PARTICLES) return;
    for(int i=0;i<=capacity;++i) if(life[i]>0) {
        int64_t ticks=((int64_t)life[i]*desired+applied_multiplier-1)/applied_multiplier;
        life[i]=(int)fmin((double)ticks,native_lifetime*desired);
    }
    set_u32(p+0x114,(uint32_t)(native_lifetime*desired));
    set_u32(p+0x11c,(uint32_t)(native_lifetime*desired));
    applied_multiplier=desired;
    if(!InterlockedExchange(&lifetime_logged,1)) log_message(L"Blood spray lifetime changed in the particle simulation.");
}

/* The hit routine supplies the actual red damage before starting its spray.
   Keep the result in the current thread only, with a simulation-time check. */
static unsigned char record_damage(void *actor,float blunt,float red,unsigned char flag) {
    unsigned char result=next_damage(actor,blunt,red,flag);
    last_victim=actor;
    last_red_damage=isfinite(red)&&red>0?red:0;
    last_damage_time=simulation_time();
    return result;
}
static Vec3 local_point(const float m[12],Vec3 p) {
    Vec3 d=sub(p,(Vec3){m[9],m[10],m[11]});
    return (Vec3){d.x*m[0]+d.y*m[1]+d.z*m[2],d.x*m[3]+d.y*m[4]+d.z*m[5],d.x*m[6]+d.y*m[7]+d.z*m[8]};
}
static Vec3 world_point(const float m[12],Vec3 p) {
    return (Vec3){p.x*m[0]+p.y*m[3]+p.z*m[6]+m[9],
                  p.x*m[1]+p.y*m[4]+p.z*m[7]+m[10],
                  p.x*m[2]+p.y*m[5]+p.z*m[8]+m[11]};
}
static int valid_transform(const float *m) {
    for(unsigned i=0;i<12;++i) if(!isfinite(m[i])) return 0;
    for(unsigned i=0;i<9;i+=3) {
        float size=length((Vec3){m[i],m[i+1],m[i+2]});
        if(size<0.8f || size>1.2f) return 0;
    }
    return 1;
}
static int body_in_list(void *actor,void *body,unsigned count_offset,unsigned array_offset) {
    uint8_t *p=actor;
    unsigned count=u32(p+count_offset);
    void *const *list=ptr(p+array_offset);
    if(count>256 || !list) return 0;
    for(unsigned i=0;i<count;++i) if(list[i]==body) return 1;
    return 0;
}
static int body_is_current(void *actor,void *body) {
    return body==actor || body_in_list(actor,body,0x910,0x918) ||
        body_in_list(actor,body,0x9d8,0x9e0);
}
static float duration_multiplier(int choice) {
    static const float choices[]={0.5f,0.75f,1.0f,1.5f,2.0f};
    return choice>=1 && choice<=5 ? choices[choice-1] : 1.0f;
}
static uint32_t bleed_duration(float red) {
    float seconds=fminf(18.0f,2.0f+6.0f*sqrtf(fmaxf(0.0f,red)));
    return (uint32_t)(1000.0f*seconds*duration_multiplier(InterlockedCompareExchange(&bleed_duration_choice,0,0)));
}
/* The integral of each normalized emission curve is 1. The curve changes
   when the drops appear without changing their expected total. */
static float bleed_integral(int curve,float t) {
    t=fmaxf(0.0f,fminf(1.0f,t));
    float r=1.0f-t;
    switch(curve) {
    case BLEED_LINEAR: return 1.0f-r*r;
    case BLEED_QUADRATIC: return 1.0f-r*r*r;
    case BLEED_EXPONENTIAL: {
        const float tail=0.0183156389f;
        return (1.0f-expf(-4.0f*t)-4.0f*t*tail)/(1.0f-5.0f*tail);
    }
    case BLEED_SMOOTH: return 2.0f*t-2.0f*t*t*t+t*t*t*t;
    default: return t;
    }
}
static unsigned advance_bleed(Bleed *b,uint32_t now,int curve,int rate_percent) {
    if(!reached(now,b->start) || !reached(now,b->last)) return 0;
    uint32_t duration=b->end-b->start;
    if(!duration) return 0;
    uint32_t elapsed=now-b->start;
    if(elapsed>duration) elapsed=duration;
    uint32_t previous=b->last-b->start;
    if(previous>=elapsed) return 0;
    /* Skip missed history after a long stall instead of emitting a burst. */
    if(elapsed-previous>250) previous=elapsed-250;
    b->last=b->start+elapsed;
    float t0=(float)previous/duration, t1=(float)elapsed/duration;
    float rate=(1.5f+1.2f*b->severity)*(float)rate_percent/100.0f;
    b->credit+=rate*((float)duration/1000.0f)*(bleed_integral(curve,t1)-bleed_integral(curve,t0));
    unsigned due=(unsigned)fmaxf(0.0f,floorf(b->credit));
    b->credit-=(float)due;
    return due>3?3:due;
}
static void rescale_bleeds_locked(int from,int to,uint32_t now) {
    if(from==to) return;
    float ratio=duration_multiplier(to)/duration_multiplier(from);
    for(unsigned i=0;i<MAX_BLEEDS;++i) {
        Bleed *b=&bleeds[i];
        if(!b->actor || reached(now,b->end)) continue;
        uint32_t duration=(uint32_t)((float)(b->end-b->start)*ratio+0.5f);
        if(reached(now,b->start)) {
            uint32_t elapsed=(uint32_t)((float)(now-b->start)*ratio+0.5f);
            b->start=now-elapsed;
            b->last=now;
        } else {
            b->last=b->start;
        }
        b->end=b->start+duration;
    }
}
static void register_bleed(void *self,const Vec3 *point,float intensity,void *body) {
    if(!active(&enabled) || !active(&bleeding) || !body || !point || !valid(*point) ||
        self!=ptr(game+0x4f0860)) return;
    /* The native weapon-hit routine reads this exact owner field. */
    void *actor=ptr((uint8_t *)body+0x420);
    if(!actor || (u32((uint8_t *)actor+0xc)&0xff000000u)!=0x1a000000u) return;
    uint32_t now=simulation_time();
    float red=(actor==last_victim && now-last_damage_time<100)?last_red_damage:intensity*0.00625f;
    last_victim=NULL;
    if(!isfinite(red) || red<=0) return;
    const float *root=(const float *)((uint8_t *)actor+0x2a0);
    const float *part=(const float *)((uint8_t *)body+0x2a0);
    if(!valid_transform(root) || !valid_transform(part)) return;
    Vec3 root_local=local_point(root,*point), body_local=local_point(part,*point);
    if(!valid(root_local) || !valid(body_local) || length(root_local)>350.0f || length(body_local)>350.0f) return;
    uint32_t duration=bleed_duration(red);
    /* Native spray emits about 60 particles/second, with intensity*0.3
       particles. Delay the visual drips until that initial burst subsides. */
    uint32_t delay=(uint32_t)fmaxf(250.0f,fminf(1200.0f,150.0f+intensity*5.0f));
    uint32_t start=now+delay;
    float severity=fminf(1.0f,sqrtf(red)*0.6f);
    void *node=ptr((uint8_t *)actor+0x18);
    AcquireSRWLockExclusive(&lock);
    observe_emitter(self);
    int slot=-1;
    for(int i=0;i<MAX_BLEEDS;++i) {
        Bleed *b=&bleeds[i];
        if(b->actor==actor && b->node==node && b->body==body && length(sub(b->body_local,body_local))<20.0f &&
            !reached(now,b->end)) {
            if(reached(start+duration,b->end)) b->end=start+duration;
            b->start=b->last=start;
            b->credit=0.5f;
            b->severity=fmaxf(b->severity,severity);
            ReleaseSRWLockExclusive(&lock); return;
        }
        if(slot<0 && (!b->actor || reached(now,b->end))) slot=i;
    }
    if(slot>=0) {
        bleeds[slot]=(Bleed){actor,node,body,body_local,root_local,start,start+duration,start,severity,0.5f};
        InterlockedExchange(&pending_bleeds,1);
        if(!InterlockedExchange(&first_bleed,1)) log_message(L"Visual bleeding scheduled from native combat damage.");
    }
    ReleaseSRWLockExclusive(&lock);
}
static void spray_large(void *self,const Vec3 *point,const Vec3 *direction,float intensity,void *body) {
    next_spray_large(self,point,direction,intensity,body);
    register_bleed(self,point,intensity,body);
}
static void spray_small(void *self,const Vec3 *point,const Vec3 *direction,float intensity,void *body) {
    next_spray_small(self,point,direction,intensity,body);
    register_bleed(self,point,intensity,body);
}

/* A body pointer is only dereferenced when it is still present in the
   currently updating character's body lists. Otherwise track the root. */
static void actor_tick(void *actor) {
    if(InterlockedCompareExchange(&pending_bleeds,0,0) && active(&enabled) && active(&bleeding)) {
        uint32_t now=simulation_time();
        int curve=InterlockedCompareExchange(&bleed_curve,0,0);
        int rate=InterlockedCompareExchange(&bleed_rate_percent,0,0);
        AcquireSRWLockExclusive(&lock);
        for(unsigned i=0;i<MAX_BLEEDS;++i) {
            Bleed *b=&bleeds[i];
            if(!b->actor) continue;
            if(b->actor!=actor) {
                if(reached(now,b->end)) b->actor=NULL;
                continue;
            }
            unsigned due=advance_bleed(b,now,curve,rate);
            if(reached(now,b->end)) b->actor=NULL;
            if(!due) continue;
            if(ptr((uint8_t *)actor+0x18)!=b->node) { b->actor=NULL; continue; }
            void *body=body_is_current(actor,b->body)?b->body:actor;
            const float *m=(const float *)((uint8_t *)body+0x2a0);
            Vec3 local=body==b->body?b->body_local:b->actor_local;
            if(!valid_transform(m)) { b->actor=NULL; continue; }
            Vec3 point=world_point(m,local);
            if(!valid(point)) continue;
            for(unsigned j=0;j<due && drip_count<MAX_DRIPS;++j) {
                drips[(drip_read+drip_count)%MAX_DRIPS]=(Drip){point,epoch};
                if(++drip_count==1)InterlockedExchange(&pending_drips,1);
            }
        }
        int any=0;
        for(unsigned i=0;i<MAX_BLEEDS;++i) if(bleeds[i].actor){any=1;break;}
        if(!any)InterlockedExchange(&pending_bleeds,0);
        ReleaseSRWLockExclusive(&lock);
    }
    next_actor_tick(actor);
}
static void clear_world(void) {
    AcquireSRWLockExclusive(&lock);
    reset_locked();
    ReleaseSRWLockExclusive(&lock);
}
static void observe_emitter(void *self) {
    if (emitter != self) {
        reset_locked();
        emitter=self;
    }
}

/* RPK entries point to the data following the index.  The native 1024x1024
   blood diffuse asset is BC3 with a 32-byte RFI header and a mip chain. */
static uint32_t rgb565(unsigned c) {
    return ((c>>11)*255/31) | (((c>>5)&63)*255/63<<8) | ((c&31)*255/31<<16);
}
static unsigned blend_channel(unsigned c, unsigned d, unsigned shift, unsigned weight) {
    return ((((c>>shift)&255)*weight+((d>>shift)&255)*(3-weight))/3)<<shift;
}
static void decode_bc3(const uint8_t *data, uint32_t rgba[64*64]) {
    for (unsigned by=0;by<16;++by) for (unsigned bx=0;bx<16;++bx) {
        const uint8_t *b=data+16*(by*16+bx);
        unsigned alpha[8]={b[0],b[1],0,0,0,0,0,0};
        if (alpha[0]>alpha[1]) {
            for(unsigned k=1;k<=6;++k) alpha[k+1]=((7-k)*alpha[0]+k*alpha[1])/7;
        } else {
            for(unsigned k=1;k<=4;++k) alpha[k+1]=((5-k)*alpha[0]+k*alpha[1])/5;
            alpha[7]=255;
        }
        uint64_t abits=0;
        for(unsigned k=0;k<6;++k) abits|=(uint64_t)b[k+2]<<(8*k);
        unsigned colors[4]={rgb565(b[8]|b[9]<<8),rgb565(b[10]|b[11]<<8),0,0};
        for(unsigned k=2;k<4;++k)
            for(unsigned s=0;s<24;s+=8) colors[k]|=blend_channel(colors[0],colors[1],s,4-k);
        uint32_t cbits=u32(b+12);
        for(unsigned i=0;i<16;++i)
            rgba[(by*4+i/4)*64+bx*4+i%4]=colors[(cbits>>(2*i))&3]|
                (alpha[(abits>>(3*i))&7]<<24);
    }
}
static int decode_texture_mip(const wchar_t *path,const char *name,uint32_t rgba[64*64]) {
    FILE *file=_wfopen(path,L"rb");
    if (!file) return 0;
    uint32_t hdr[2]; uint8_t e[32], rfi[32], mip[4096];
    int ok=0;
    if (fread(hdr,1,sizeof(hdr),file)!=sizeof(hdr) || hdr[0]!=0xAFBF0C01u ||
        hdr[1]%32 || hdr[1]>16*1024*1024) goto done;
    for (uint32_t i=0;i<hdr[1]/32;++i) {
        if (fread(e,1,sizeof(e),file)!=sizeof(e)) break;
        char entry_name[17];
        memcpy(entry_name,e,16); entry_name[16]=0;
        if (strcmp(entry_name,name)!=0) continue;
        uint64_t base=8ull+hdr[1]+u32(e+16);
        uint32_t offset=32;
        for (unsigned s=1024;s>64;s/=2) offset+=s*s;
        if (u32(e+20)<offset+sizeof(mip) || _fseeki64(file,base,SEEK_SET)!=0 ||
            fread(rfi,1,sizeof(rfi),file)!=sizeof(rfi) ||
            u32(rfi)!=0x1D2D3DC6u || u32(rfi+4)!=1024 || u32(rfi+8)!=1024 ||
            u32(rfi+16)!=0x817BE608u || _fseeki64(file,base+offset,SEEK_SET)!=0 ||
            fread(mip,1,sizeof(mip),file)!=sizeof(mip)) break;
        decode_bc3(mip,rgba);
        ok=1; break;
    }
done:
    fclose(file); return ok;
}
static int load_texture_file(const wchar_t *path) {
    uint32_t rgba[64*64];
    if(!decode_texture_mip(path,"blooddcl11d",rgba)) return 0;
    for(unsigned y=0;y<TEX_SIZE;++y) for(unsigned x=0;x<TEX_SIZE;++x)
        block.texels[y*TEX_SIZE+x]=rgba[((y*64+32)/TEX_SIZE)*64+(x*64+32)/TEX_SIZE];
    block.atlas_available=decode_texture_mip(path,"stainset01d",rgba);
    block.atlas_percent=35;
    memset(block.atlas_alpha,0,sizeof(block.atlas_alpha));
    if(block.atlas_available) {
        for(unsigned i=0;i<ATLAS_SIZE*ATLAS_SIZE;++i)
            block.atlas_alpha[i/4]|=(rgba[i]>>24)<<(8*(i%4));
    }
    return 1;
}
static int load_texture(void) {
    wchar_t path[MAX_PATH];
    DWORD n=GetModuleFileNameW(NULL,path,MAX_PATH);
    if (!n || n>=MAX_PATH) return 0;
    wchar_t *slash=wcsrchr(path,L'\\');
    if (!slash || (size_t)(slash-path)+14>=MAX_PATH) return 0;
    wcscpy(slash+1,L"Textures.rpk");
    return load_texture_file(path);
}

static Particle *spawn_particle(void *self, void *descriptor) {
    int slot=(int)u32((uint8_t *)self+0xbc);
    Particle *result=next_spawn(self,descriptor);
    if (self!=ptr(game+0x4f0860) || !result || slot<0 || slot>=MAX_PARTICLES) return result;
    AcquireSRWLockExclusive(&lock);
    observe_emitter(self);
    Track *t=&tracked[slot];
    t->generation=++generation;
    t->deposited=0;
    t->sampled=hash(generation)%100<(unsigned)InterlockedCompareExchange(&density,0,0);
    ReleaseSRWLockExclusive(&lock);
    return result;
}

/* A native descriptor with no attached body. The position is already in
   world space, so no pointer into a character survives into this stage. */
typedef struct {
    float basis[9];
    Vec3 position;
    uint32_t flags, remaining;
    void *transform;
    Vec3 last_position, movement, reserved, velocity;
} DripDescriptor;
_Static_assert(sizeof(DripDescriptor)==0x70,"Unexpected emitter descriptor layout");
_Static_assert(offsetof(DripDescriptor,transform)==0x38,"Unexpected descriptor transform offset");
static void particle_tick(void *self,uint32_t step) {
    if(self==ptr(game+0x4f0860)) {
        synchronize_lifetime(self);
        if(InterlockedCompareExchange(&pending_drips,0,0) && active(&enabled) && active(&bleeding)) {
            uint8_t *p=self;
            int capacity=(int)u32(p+0xc0);
            int *life=ptr(p+0xd0);
            if(life && ptr(p+0xc8) && capacity>0 && capacity<MAX_PARTICLES) {
                for(unsigned j=0;j<8;++j) {
                    int slot=(int)u32(p+0xbc), first=(int)u32(p+0xb8);
                    if(slot<0 || slot>capacity || first<0 || first>capacity || life[slot]>0 ||
                        (slot+1)%(capacity+1)==first) break;
                    AcquireSRWLockExclusive(&lock);
                    if(!drip_count) { ReleaseSRWLockExclusive(&lock); break; }
                    Drip d=drips[drip_read];
                    drip_read=(drip_read+1)%MAX_DRIPS; --drip_count;
                    if(!drip_count)InterlockedExchange(&pending_drips,0);
                    int eligible=d.epoch==epoch;
                    ReleaseSRWLockExclusive(&lock);
                    if(!eligible) continue;
                    DripDescriptor descriptor={.basis={1,0,0,0,-1,0,0,0,-1},.position=d.point,
                        .last_position=d.point,.remaining=1};
                    if(spawn_particle(self,&descriptor) && !InterlockedExchange(&first_drip,1))
                        log_message(L"Visual bleeding emitted a native blood particle.");
                }
            }
        }
    }
    next_particle_tick(self,step);
}

static void update_particles(void *self, int first, int last) {
    next_update(self,first,last);
    if (!InterlockedCompareExchange(&enabled,0,0) || self!=ptr(game+0x4f0860) ||
        first<0 || last<first || last>=MAX_PARTICLES || last>(int)u32((uint8_t *)self+0xc0)) return;
    Particle *particles=ptr((uint8_t *)self+0xc8);
    const int *life=ptr((uint8_t *)self+0xd0);
    if (!particles || !life) return;
    AcquireSRWLockExclusive(&lock);
    observe_emitter(self);
    for (int i=first;i<=last;++i) {
        Track *t=&tracked[i];
        if (!t->sampled || t->deposited || life[i]<1) continue;
        Particle p=particles[i];
        if (!valid(p.current) || !valid(p.previous)) continue;
        Vec3 delta=sub(p.current,p.previous);
        float distance2=delta.x*delta.x+delta.y*delta.y+delta.z*delta.z;
        if (distance2<0.05f*0.05f || distance2>150.0f*150.0f) continue;
        if (queue_count==MAX_SEGMENTS) { read_index=(read_index+1)%MAX_SEGMENTS; --queue_count; }
        queue[(read_index+queue_count)%MAX_SEGMENTS]=(Segment){p.previous,p.current,(uint32_t)i,t->generation,epoch};
        if(++queue_count==1)InterlockedExchange(&pending_sweeps,1);
    }
    ReleaseSRWLockExclusive(&lock);
}

static int add_stain(const SurfaceHit *hit,float speed,uint32_t serial) {
    float radius=(7.0f+fminf(speed*0.35f,13.0f)+(hash(serial)%900)*0.01f)*
        (float)InterlockedCompareExchange(&scale_percent,0,0)/100.0f;
    int limit=InterlockedCompareExchange(&stain_limit,0,0);
    int lifetime=InterlockedCompareExchange(&decal_lifetime,0,0);
    int added=decal_store_add(&decals,hit,radius,simulation_time(),limit,lifetime);
    block.count=(int)decals.count;
    InterlockedExchange(&live_decal_count,block.count);
    ++revision;
    return added;
}

/* Runs on the engine's existing ground-query call site. The same native
   query receives the exact swept particle segment and returns the hit point. */
static unsigned char ground_query(const Vec3 *start,const Vec3 *dir,float range,Vec3 *hit) {
    unsigned char result=next_ray(start,dir,range,hit);
    if (!InterlockedCompareExchange(&pending_sweeps,0,0) ||
        !InterlockedCompareExchange(&enabled,0,0) || !ptr(game+0x49b940)) return result;
    /* Multiple characters can query the ground in a single frame. Share
       a CPU time budget across those invocations and leave excess sweeps
       in the existing queue for subsequent updates. */
    if(!TryAcquireSRWLockExclusive(&collision_lock))return result;
    if(!collision_frequency.QuadPart)QueryPerformanceFrequency(&collision_frequency);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    int64_t window=collision_frequency.QuadPart*16/1000;
    int64_t budget=collision_frequency.QuadPart*25/10000;
    if(now.QuadPart-collision_window>=window){collision_window=now.QuadPart;collision_spent=0;}
    int64_t begin=now.QuadPart;
    SurfaceSweepBatch batch;
    batch.count=0;
    for (unsigned j=0;j<24;++j) {
        QueryPerformanceCounter(&now);
        if(collision_spent+now.QuadPart-begin>=budget)break;
        AcquireSRWLockExclusive(&lock);
        if (!queue_count) { ReleaseSRWLockExclusive(&lock); break; }
        Segment segment=queue[read_index];
        read_index=(read_index+1)%MAX_SEGMENTS; --queue_count;
        if(!queue_count)InterlockedExchange(&pending_sweeps,0);
        Track track=tracked[segment.index];
        int eligible=segment.epoch==epoch && segment.generation==track.generation && !track.deposited;
        ReleaseSRWLockExclusive(&lock);
        if (!eligible) continue;
        SurfaceHit impact;
        if (!sweep_surfaces_batch(game,segment.from,segment.to,&impact,&batch)) continue;
        float distance=length(sub(segment.to,segment.from));
        AcquireSRWLockExclusive(&lock);
        Track *t=&tracked[segment.index];
        if (segment.epoch==epoch && segment.generation==t->generation && !t->deposited) {
            if(add_stain(&impact,distance,segment.generation)) {
                t->deposited=1;
                if (!InterlockedExchange(&first_deposit,1)) log_message(L"Native omnidirectional blood surface contact confirmed.");
                if(impact.moving&&!InterlockedExchange(&first_object_deposit,1)) log_message(L"Blood decal attached to a physical object.");
                if(fabsf(impact.normal.y)<0.5f&&!InterlockedExchange(&first_wall_deposit,1)) log_message(L"Blood decal attached to a near-vertical surface.");
            }
        }
        ReleaseSRWLockExclusive(&lock);
    }
    QueryPerformanceCounter(&now);
    collision_spent+=now.QuadPart-begin;
    ReleaseSRWLockExclusive(&collision_lock);
    return result;
}

/* Textures remain in the small UBO. A spatially hashed storage buffer
   contains every retained decal and its mesh-local surface information. */
static const char fragment_code[] =
    "\nlayout(std140) uniform EnhancedBloodBlock { ivec4 ebInfo; uvec4 ebPixels[576]; uvec4 ebAtlas[256]; };\n"
    "layout(std430) readonly buffer EnhancedBloodDecals { vec4 ebData[]; };\n"
    "uniform int ebEnabled; uniform ivec3 ebObject; uniform float ebClock,ebLifetime;\n"
    "vec4 ebPixel(ivec2 p) { p=clamp(p,ivec2(0),ivec2(47)); int i=p.y*48+p.x; "
    "uint v=ebPixels[i/4][i%4]; return vec4(float(v&255u),float((v>>8u)&255u),float((v>>16u)&255u),float(v>>24u))/255.0; }\n"
    "vec4 ebSample(vec2 uv) { if(any(lessThan(uv,vec2(0)))||any(greaterThan(uv,vec2(1))))return vec4(0); "
    "vec2 p=uv*47.0; ivec2 q=ivec2(floor(p)); vec2 f=fract(p); "
    "return mix(mix(ebPixel(q),ebPixel(q+ivec2(1,0)),f.x),mix(ebPixel(q+ivec2(0,1)),ebPixel(q+ivec2(1,1)),f.x),f.y); }\n"
    "float ebAtlasPixel(ivec2 p) { p=clamp(p,ivec2(0),ivec2(63)); int i=p.y*64+p.x; "
    "uint word=ebAtlas[i/16][(i/4)%4]; return float((word>>uint(8*(i%4)))&255u)/255.0; }\n"
    "float ebAtlasSample(vec2 uv) { vec2 p=uv*63.0; ivec2 q=ivec2(floor(p)); vec2 f=fract(p); "
    "return mix(mix(ebAtlasPixel(q),ebAtlasPixel(q+ivec2(1,0)),f.x),"
    "mix(ebAtlasPixel(q+ivec2(0,1)),ebAtlasPixel(q+ivec2(1,1)),f.x),f.y); }\n"
    "vec2 ebRotate(vec2 p,mat2 rotation) { return rotation*p+0.5; }\n"
    "float ebRandom(vec2 p) { return fract(sin(dot(p,vec2(0.129,0.311)))*43758.5453); }\n"
    /* Eight independently sampled blood clusters from the original atlas.
       Bounds are measured in the 48x48 decoded texture, with a soft border. */
    "vec4 ebRegion(int k) { "
    "if(k==0)return vec4(0,0,23,14); if(k==1)return vec4(26,0,47,16); "
    "if(k==2)return vec4(1,14,18,30); if(k==3)return vec4(18,13,35,30); "
    "if(k==4)return vec4(34,17,47,30); if(k==5)return vec4(5,34,21,47); "
    "if(k==6)return vec4(16,30,29,46); return vec4(27,31,47,47); }\n"
    /* Only irregular stains and one narrow smear. Exclude the cup-ring
       shapes and the giant cropped marks on the atlas's right edge. */
    "vec4 ebAtlasRegion(int k) { "
    "if(k==0)return vec4(0,23,14,39); if(k==1)return vec4(0,40,14,54); "
    "if(k==2)return vec4(15,40,28,52); if(k==3)return vec4(28,36,38,48); "
    "return vec4(41,0,49,29); }\n"
    "vec4 ebPatch(vec2 uv,int kind,vec4 bounds,bool atlas) { "
    "if(any(lessThan(uv,vec2(0)))||any(greaterThan(uv,vec2(1))))return vec4(0); "
    "vec2 edge=min(uv,vec2(1)-uv); float fade=smoothstep(0.0,0.13,min(edge.x,edge.y)); "
    "if(atlas){float mask=ebAtlasSample(mix(bounds.xy,bounds.zw,uv)/63.0);"
    "return vec4(vec3(mix(0.45,0.24,mask)),mask*fade); } "
    "if(kind==8)return ebSample(uv); "
    "vec4 value=ebSample(mix(bounds.xy,bounds.zw,uv)/47.0); "
    "value.a*=fade; return value; }\n"
    "uint ebHash(uint v){v^=v>>16u;v*=0x7feb352du;v^=v>>15u;v*=0x846ca68bu;return v^(v>>16u);}\n"
    "uint ebCellHash(ivec3 c,ivec3 k){return ebHash(uint(c.x)*0x8da6b343u^uint(c.y)*0xd8163841u^uint(c.z)*0xcb1ab31fu^"
    "uint(k.x)*0x9e3779b9u^uint(k.y)*0x85ebca6bu^uint(k.z)*0xc2b2ae35u);}\n"
    "vec3 ebApply(vec3 color,vec3 localPos) { if(ebEnabled==0||ebInfo.x<1)return color; "
    "vec3 normal=cross(dFdx(localPos),dFdy(localPos)); float nl=length(normal); if(nl<0.00001)return color; "
    "normal/=nl; vec3 w=pow(abs(normal),vec3(4)); w/=max(dot(w,vec3(1)),0.00001); "
    "ivec3 cell=ivec3(floor(localPos/64.0)); uint bucket=ebCellHash(cell,ebObject)&uint(ebData[0].x); "
    "int link=int(ebData[1+int(bucket)].x); "
    "float opacity=0.0; vec3 texColor=vec3(0); "
    "while(link>=0){vec4 entry=ebData[link]; vec4 owner=ebData[link+1]; link=int(entry.w); "
    "if(any(notEqual(ivec3(entry.xyz),cell))||any(notEqual(ivec3(owner.xyz),ebObject)))continue; "
    "int index=int(owner.w); vec4 spot=ebData[index],axis=ebData[index+1]; vec3 p=(localPos-spot.xyz)/spot.w; "
    "float depth=abs(dot(p,axis.xyz)),dist=length(p); if(depth>0.24||dist>1.0)continue; "
    "float age=max(0.0,ebClock-axis.w); if(ebLifetime>=0.0&&age>=ebLifetime)continue; "
    "float facing=smoothstep(0.2,0.65,abs(dot(normal,axis.xyz))); if(facing<=0.0)continue; "
    "float seed=ebRandom(spot.xz+spot.y*vec2(0.73,0.31)), a=seed*6.2831853; "
    "float variant=ebRandom(spot.zx+vec2(13.1,71.7)); int kind=min(int(variant*10.0),8); "
    "bool atlas=ebInfo.y!=0&&ebRandom(spot.xz+vec2(91.5,46.7))*100.0<float(ebInfo.z); "
    "if(atlas)kind=min(int(variant*5.0),4); "
    "vec4 bounds=atlas?ebAtlasRegion(kind):ebRegion(kind); "
    "float size=(!atlas&&kind==8)?1.0:mix(0.43,0.83,ebRandom(spot.xz+vec2(9.1,3.4))); "
    "vec2 shape=vec2(mix(0.85,1.22,ebRandom(spot.xz+vec2(2.8,18.3))),1.0)/size; "
    "if(atlas){vec2 span=bounds.zw-bounds.xy;shape*=max(span.x,span.y)/span;}"
    "float c=cos(a),s=sin(a); mat2 rotation=mat2(c,-s,s,c); vec4 t=vec4(0); "
    "if(w.x>0.00001){vec2 uv=(ebRotate(p.zy*0.5,rotation)-0.5)*shape+0.5;"
    "if(seed>0.5)uv.x=1.0-uv.x;t+=ebPatch(uv,kind,bounds,atlas)*w.x;} "
    "if(w.y>0.00001){vec2 uv=(ebRotate(p.xz*0.5,rotation)-0.5)*shape+0.5;"
    "if(seed>0.5)uv.x=1.0-uv.x;t+=ebPatch(uv,kind,bounds,atlas)*w.y;} "
    "if(w.z>0.00001){vec2 uv=(ebRotate(p.xy*0.5,rotation)-0.5)*shape+0.5;"
    "if(seed>0.5)uv.x=1.0-uv.x;t+=ebPatch(uv,kind,bounds,atlas)*w.z;} "
    "float alpha=t.a*mix(0.75,1.17,seed)*facing*(1.0-smoothstep(0.08,0.24,depth))"
    "*(1.0-smoothstep(0.8,1.0,dist))*(ebLifetime<0.0?1.0:1.0-smoothstep(ebLifetime*0.6,ebLifetime,age)); "
    "if(alpha>opacity){ opacity=alpha; texColor=t.rgb; }} "
    "vec3 tinted=mix(vec3(0.32,0.045,0.028),vec3(0.62,0.12,0.075),texColor); "
    "return color*mix(vec3(1),tinted,clamp(opacity*1.35,0.0,0.94)); }\n";

static void *gl_proc(const char *name) {
    PROC p=wglGetProcAddress(name);
    if (!p || p==(PROC)1 || p==(PROC)2 || p==(PROC)3 || p==(PROC)-1) return NULL;
    return (void *)p;
}
static GLuint ubo,ssbo;
static GLuint overlay_program,native_program,armed_program;
static int overlay_attempted,draw_armed;
static GLint overlay_object,overlay_clock,overlay_lifetime,overlay_enabled,overlay_matrix;
static void *draw_renderer;
static GLfloat draw_mvp[16];
typedef void (APIENTRY *BlendSeparateFn)(GLenum,GLenum,GLenum,GLenum);
typedef void (APIENTRY *BlendEquationSeparateFn)(GLenum,GLenum);
static BlendSeparateFn blend_separate;
static BlendEquationSeparateFn blend_equation;
static HGLRC ubo_context;
static uint32_t uploaded_revision,last_prune,snapshot_origin;
static ULONGLONG last_snapshot_ms;
static LONG frame_serial;
static int frame_ready,gl_ready;
static SurfaceKey current_render_key;
static float frame_clock,frame_lifetime;
static GLint storage_maximum;
static size_t storage_capacity;
static DecalStore render_copy;
static GenBuffersFn gen_buffers;
static BindBufferFn bind_buffer;
static BufferDataFn buffer_data;
static BufferSubDataFn buffer_update;
static BindBufferBaseFn bind_base;
static GetIntegeriFn indexed_integer;
static GetBlockIndexFn block_index;
static BlockBindingFn block_binding;
static GetUniformLocationFn uniform_location;
static Uniform1iFn uniform_int;
static Uniform3iFn uniform_3int;
static Uniform1fFn uniform_float;
static GetResourceIndexFn resource_index;
static StorageBindingFn storage_binding;
static UseProgramFn overlay_use;
static MatrixFn overlay_set_matrix;
static int initialize_overlay(void) {
    if(overlay_attempted)return overlay_program!=0;
    overlay_attempted=1;
    GLuint (APIENTRY *create_shader)(GLenum)=gl_proc("glCreateShader");
    GLuint (APIENTRY *create_program)(void)=gl_proc("glCreateProgram");
    ShaderSourceFn source=gl_proc("glShaderSource");
    CompileShaderFn compile=gl_proc("glCompileShader");
    GetShaderivFn get_shader=gl_proc("glGetShaderiv");
    void (APIENTRY *attach)(GLuint,GLuint)=gl_proc("glAttachShader");
    void (APIENTRY *link)(GLuint)=gl_proc("glLinkProgram");
    void (APIENTRY *get_program)(GLuint,GLenum,GLint *)=gl_proc("glGetProgramiv");
    void (APIENTRY *delete_shader)(GLuint)=gl_proc("glDeleteShader");
    void (APIENTRY *delete_program)(GLuint)=gl_proc("glDeleteProgram");
    blend_separate=gl_proc("glBlendFuncSeparate");
    blend_equation=gl_proc("glBlendEquationSeparate");
    overlay_use=gl_proc("glUseProgram");
    overlay_set_matrix=gl_proc("glUniformMatrix4fv");
    if(!create_shader||!create_program||!source||!compile||!get_shader||!attach||
       !link||!get_program||!delete_shader||!delete_program||!blend_separate||!blend_equation||
       !overlay_use||!overlay_set_matrix)return 0;
    static const char *vertex="#version 150\n#extension GL_ARB_explicit_attrib_location : require\n"
        "layout(location=0) in vec3 vPos; uniform mat4 ebMVP; out vec3 ebLocal;\n"
        "void main(){ebLocal=vPos;gl_Position=ebMVP*vec4(vPos,1.0);}";
    static const char *header="#version 150\n"
        "#extension GL_ARB_explicit_attrib_location : require\n"
        "#extension GL_ARB_shader_storage_buffer_object : require\n"
        "#extension GL_ARB_gpu_shader5 : enable\n"
        "in vec3 ebLocal; layout(location=0) out vec4 ebColor;\n";
    static const char *main_code="\nvoid main(){vec3 tint=ebApply(vec3(1),ebLocal);"
        "if(all(equal(tint,vec3(1))))discard; ebColor=vec4(tint,1);}";
    const char *parts[]={header,fragment_code,main_code};
    LARGE_INTEGER begin,end,frequency;
    QueryPerformanceFrequency(&frequency);QueryPerformanceCounter(&begin);
    GLuint vs=create_shader(0x8B31),fs=create_shader(0x8B30),program=0;
    GLint vertex_ok=0,fragment_ok=0,linked=0;
    if(vs&&fs) {
        source(vs,1,&vertex,NULL);source(fs,3,parts,NULL);
        compile(vs);compile(fs);
        get_shader(vs,GL_COMPILE_STATUS_VALUE,&vertex_ok);
        get_shader(fs,GL_COMPILE_STATUS_VALUE,&fragment_ok);
        if(vertex_ok&&fragment_ok) {
            program=create_program();
            if(program){attach(program,vs);attach(program,fs);link(program);get_program(program,0x8B82,&linked);}
        }
    }
    if(vs)delete_shader(vs);
    if(fs)delete_shader(fs);
    if(linked) {
        GLuint u=block_index(program,"EnhancedBloodBlock");
        GLuint s=resource_index(program,SSBO_INTERFACE,"EnhancedBloodDecals");
        overlay_object=uniform_location(program,"ebObject");
        overlay_clock=uniform_location(program,"ebClock");
        overlay_lifetime=uniform_location(program,"ebLifetime");
        overlay_enabled=uniform_location(program,"ebEnabled");
        overlay_matrix=uniform_location(program,"ebMVP");
        if(u!=0xffffffffu&&s!=0xffffffffu&&overlay_object>=0&&overlay_clock>=0&&
           overlay_lifetime>=0&&overlay_enabled>=0&&overlay_matrix>=0) {
            block_binding(program,u,UBO_SLOT);storage_binding(program,s,SSBO_SLOT);
            overlay_program=program;
        }
    }
    if(program&&!overlay_program)delete_program(program);
    QueryPerformanceCounter(&end);
    wchar_t message[160];
    swprintf(message,160,L"Standalone decal shader %ls in %.2f ms; native shaders untouched.",
        overlay_program?L"compiled":L"failed",(double)(end.QuadPart-begin.QuadPart)*1000.0/frequency.QuadPart);
    log_message(message);
    return overlay_program!=0;
}
static int initialize_gl(void) {
    HGLRC context=wglGetCurrentContext();
    if(!context)return 0;
    if(context==ubo_context)return gl_ready;
    ubo_context=context;ubo=ssbo=0;storage_capacity=0;uploaded_revision=0;
    frame_ready=gl_ready=0;overlay_program=0;overlay_attempted=0;

    gen_buffers=(GenBuffersFn)gl_proc("glGenBuffers");
    bind_buffer=(BindBufferFn)gl_proc("glBindBuffer");
    buffer_data=(BufferDataFn)gl_proc("glBufferData");
    buffer_update=(BufferSubDataFn)gl_proc("glBufferSubData");
    bind_base=(BindBufferBaseFn)gl_proc("glBindBufferBase");
    indexed_integer=(GetIntegeriFn)gl_proc("glGetIntegeri_v");
    block_index=(GetBlockIndexFn)gl_proc("glGetUniformBlockIndex");
    block_binding=(BlockBindingFn)gl_proc("glUniformBlockBinding");
    uniform_location=(GetUniformLocationFn)gl_proc("glGetUniformLocation");
    uniform_int=(Uniform1iFn)gl_proc("glUniform1i");
    uniform_3int=(Uniform3iFn)gl_proc("glUniform3i");
    uniform_float=(Uniform1fFn)gl_proc("glUniform1f");
    resource_index=(GetResourceIndexFn)gl_proc("glGetProgramResourceIndex");
    storage_binding=(StorageBindingFn)gl_proc("glShaderStorageBlockBinding");
    if(!gen_buffers||!bind_buffer||!buffer_data||!buffer_update||!bind_base||
       !indexed_integer||!block_index||!block_binding||!uniform_location||!uniform_int||
       !uniform_3int||!uniform_float||!resource_index||!storage_binding)return 0;
    GLint bindings=0,maximum=0,storage_bindings=0;
    glGetIntegerv(UBO_MAX_BINDINGS,&bindings);
    glGetIntegerv(UBO_MAX_SIZE,&maximum);
    glGetIntegerv(SSBO_MAX_BINDINGS,&storage_bindings);
    glGetIntegerv(SSBO_MAX_SIZE,&storage_maximum);
    gl_ready=bindings>UBO_SLOT&&maximum>=(GLint)sizeof(block)&&
        storage_bindings>SSBO_SLOT&&storage_maximum>0;
    if(gl_ready)gl_ready=initialize_overlay();
    return gl_ready;
}
/* Called at the renderer's world-pass boundary, not once per mesh.
   Snapshot packing and driver calls are outside the physics lock. */
static void prepare_decals(void) {
    frame_ready=0;
    if(!active(&enabled)||!initialize_gl())return;
    if(!InterlockedCompareExchange(&live_decal_count,0,0))return;
    uint32_t now=simulation_time(),captured_revision;
    ULONGLONG wall=GetTickCount64();
    int header[4],rebuild=0;
    LONG serial=InterlockedCompareExchange(&scene_serial,0,0);
    int lifetime=InterlockedCompareExchange(&decal_lifetime,0,0);
    int limit=InterlockedCompareExchange(&stain_limit,0,0);
    AcquireSRWLockExclusive(&lock);
    if(now-last_prune>=250) {
        if(decal_store_prune(&decals,now,limit,lifetime)) {
            block.count=(int)decals.count;++revision;
            InterlockedExchange(&live_decal_count,block.count);
        }
        last_prune=now;
    }
    if(!decals.count){ReleaseSRWLockExclusive(&lock);return;}
    captured_revision=revision;
    if(!ubo||!ssbo||uploaded_revision!=captured_revision) {
        if(!ssbo||frame_serial!=serial||wall-last_snapshot_ms>=8) {
            if(decals.count>render_copy.capacity) {
                size_t capacity=decals.capacity;
                SurfaceDecal *copy=realloc(render_copy.items,capacity*sizeof(*copy));
                if(!copy){ReleaseSRWLockExclusive(&lock);return;}
                render_copy.items=copy;render_copy.capacity=capacity;
            }
            render_copy.count=decals.count;
            render_copy.time_origin=decals.time_origin;
            memcpy(render_copy.items,decals.items,decals.count*sizeof(*decals.items));
            memcpy(header,&block,sizeof(header));
            rebuild=1;
        }
    }
    ReleaseSRWLockExclusive(&lock);
    if(rebuild) {
        uploaded_revision=0;
        frame_serial=-1;
        if(!decal_snapshot_build(&render_copy,&snapshot)||
           snapshot.count>(size_t)storage_maximum/sizeof(GpuVec4)) {
            last_snapshot_ms=wall;
            if(!InterlockedExchange(&storage_failed,1))
                log_message(L"Decal buffer exceeds available GPU storage; keeping CPU decals.");
            return;
        }
        snapshot_origin=render_copy.time_origin;
    }
    if(serial!=InterlockedCompareExchange(&scene_serial,0,0))return;
    GLint bound_ubo=0,bound_ssbo=0;
    indexed_integer(UBO_BINDING,UBO_SLOT,&bound_ubo);
    indexed_integer(SSBO_BINDING,SSBO_SLOT,&bound_ssbo);
    if((bound_ubo&&bound_ubo!=(GLint)ubo)||(bound_ssbo&&bound_ssbo!=(GLint)ssbo))return;
    if(rebuild||bound_ubo!=(GLint)ubo||bound_ssbo!=(GLint)ssbo) {
        GLint saved_ubo=0,saved_ssbo=0;
        glGetIntegerv(UBO_BINDING,&saved_ubo);glGetIntegerv(SSBO_BINDING,&saved_ssbo);
        if(rebuild) {
            if(!ubo) {
                BloodBlock initial;
                memcpy(&initial,header,sizeof(header));
                memcpy(initial.texels,block.texels,sizeof(initial.texels));
                memcpy(initial.atlas_alpha,block.atlas_alpha,sizeof(initial.atlas_alpha));
                gen_buffers(1,&ubo);
                bind_buffer(UBO_TARGET,ubo);
                buffer_data(UBO_TARGET,sizeof(initial),&initial,GL_DYNAMIC_DRAW_VALUE);
            } else {
                bind_buffer(UBO_TARGET,ubo);
                buffer_update(UBO_TARGET,0,sizeof(header),header);
            }
            if(!ssbo)gen_buffers(1,&ssbo);
            if(ssbo) {
                size_t bytes=snapshot.count*sizeof(GpuVec4);
                if(bytes>storage_capacity) {
                    storage_capacity=snapshot.capacity*sizeof(GpuVec4);
                    if(storage_capacity>(size_t)storage_maximum)storage_capacity=bytes;
                }
                bind_buffer(SSBO_TARGET,ssbo);
                /* Orphan the old storage rather than waiting for outstanding draws. */
                buffer_data(SSBO_TARGET,(intptr_t)storage_capacity,NULL,0x88E0);
                buffer_update(SSBO_TARGET,0,(intptr_t)bytes,snapshot.data);
            }
            if(ubo&&ssbo){uploaded_revision=captured_revision;last_snapshot_ms=wall;frame_serial=serial;}
        }
        if(ubo)bind_base(UBO_TARGET,UBO_SLOT,ubo);
        if(ssbo)bind_base(SSBO_TARGET,SSBO_SLOT,ssbo);
        bind_buffer(UBO_TARGET,(GLuint)saved_ubo);bind_buffer(SSBO_TARGET,(GLuint)saved_ssbo);
    }
    frame_clock=(float)(now-snapshot_origin)/1000.0f;
    frame_lifetime=(float)lifetime;
    frame_ready=ubo&&ssbo&&frame_serial==serial;
}
/* A material callback identifies an exact mesh, and its native matrix upload
   supplies the transform used by the corresponding indexed geometry draw. */
static void select_mesh(void *renderer,void *node) {
    draw_armed=0;
    draw_renderer=NULL;
    if(!frame_ready||frame_serial!=InterlockedCompareExchange(&scene_serial,0,0))return;
    SurfaceKey key=surface_key(node);
    if(!decal_snapshot_contains(&snapshot,key))return;
    current_render_key=key;
    draw_renderer=renderer;
}
static void render_globals(void *renderer,void *scene) {
    draw_renderer=NULL;draw_armed=0;
    next_render_globals(renderer,scene);
    prepare_decals();
}
static void draw_direct(void *renderer,void *node,int material) {
    select_mesh(renderer,node);
    next_draw_direct(renderer,node,material);
}
static void draw_advanced(void *renderer,void *node,int material) {
    select_mesh(renderer,node);
    next_draw_advanced(renderer,node,material);
    draw_renderer=NULL;draw_armed=0;
}
static void APIENTRY use_program(GLuint program) {
    native_use(program);
    if(native_program!=program)draw_armed=0;
    native_program=program;
    /* Warm a single independent program during startup, before loading a save. */
    if(program&&!ubo_context)initialize_gl();
}
static void *resolve_use_program(const char *name) {
    void *p=next_resolve_use(name);
    if(p&&name&&strcmp(name,"glUseProgram")==0){native_use=p;return (void *)use_program;}
    return p;
}
static void APIENTRY matrix_upload(GLint location,GLsizei count,GLboolean transpose,const GLfloat *matrix) {
    native_matrix(location,count,transpose,matrix);
    if(!draw_renderer)return;
    if(count!=2)return;
    draw_armed=0;
    if(location<0||transpose||matrix!=(const GLfloat *)((uint8_t *)draw_renderer+0x3c0)||!native_program)return;
    memcpy(draw_mvp,matrix+16,sizeof(draw_mvp));
    armed_program=native_program;
    draw_armed=1;
}
static void *resolve_matrix(const char *name) {
    void *p=next_resolve_matrix(name);
    if(p&&name&&strcmp(name,"glUniformMatrix4fv")==0){native_matrix=p;return (void *)matrix_upload;}
    return p;
}
static void render_decal_geometry(GLenum mode,GLsizei count,GLenum type,const void *indices) {
    if(!draw_armed||!frame_ready||armed_program!=native_program||
       frame_serial!=InterlockedCompareExchange(&scene_serial,0,0))return;
    /* Restrict the overlay to visible depth-writing geometry. Use equal depth
       and multiply the already lit color while preserving framebuffer alpha. */
    GLboolean writable=GL_FALSE;
    glGetBooleanv(GL_DEPTH_WRITEMASK,&writable);
    if(!writable||!glIsEnabled(GL_DEPTH_TEST)||glIsEnabled(GL_STENCIL_TEST))return;
    GLint program=0,depth=0,src_rgb=0,dst_rgb=0,src_alpha=0,dst_alpha=0,eq_rgb=0,eq_alpha=0;
    GLboolean blend=glIsEnabled(GL_BLEND);
    glGetIntegerv(0x8B8D,&program);
    if((GLuint)program!=armed_program)return;
    glGetIntegerv(GL_DEPTH_FUNC,&depth);
    glGetIntegerv(0x80C9,&src_rgb);glGetIntegerv(0x80C8,&dst_rgb);
    glGetIntegerv(0x80CB,&src_alpha);glGetIntegerv(0x80CA,&dst_alpha);
    glGetIntegerv(0x8009,&eq_rgb);glGetIntegerv(0x883D,&eq_alpha);
    overlay_use(overlay_program);
    overlay_set_matrix(overlay_matrix,1,GL_FALSE,draw_mvp);
    uniform_int(overlay_enabled,1);
    uniform_3int(overlay_object,(GLint)current_render_key.low,(GLint)current_render_key.high,(GLint)current_render_key.signature);
    uniform_float(overlay_clock,frame_clock);
    uniform_float(overlay_lifetime,frame_lifetime);
    glDepthMask(GL_FALSE);glDepthFunc(GL_EQUAL);
    if(!blend)glEnable(GL_BLEND);
    blend_equation(0x8006,0x8006);
    blend_separate(GL_ZERO,GL_SRC_COLOR,GL_ZERO,GL_ONE);
    glDrawElements(mode,count,type,indices);
    blend_separate(src_rgb,dst_rgb,src_alpha,dst_alpha);
    blend_equation(eq_rgb,eq_alpha);
    if(!blend)glDisable(GL_BLEND);
    glDepthFunc(depth);glDepthMask(writable);
    overlay_use((GLuint)program);
    if(!InterlockedExchange(&first_rendered_decal,1))
        log_message(L"Standalone mesh-local blood decal pass drawn.");
}
static void APIENTRY draw_elements(GLenum mode,GLsizei count,GLenum type,const void *indices) {
    /* The five indexed material draw sites are the only consumers of the
       matrix captured above. Other UI, effect and shadow draws pass through. */
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)game;
    native_draw_elements(mode,count,type,indices);
    if(draw_armed&&caller>=0x6b84c&&caller<=0x6b9d3&&
       (mode==GL_TRIANGLES||mode==GL_TRIANGLE_STRIP||mode==GL_TRIANGLE_FAN))
        render_decal_geometry(mode,count,type,indices);
}
static void *resolve_draw_elements(const char *name) {
    void *p=next_resolve_draw(name);
    if(p&&name&&strcmp(name,"glDrawElements")==0){native_draw_elements=p;return (void *)draw_elements;}
    return p;
}
static void remove_mesh_decals(void *node) {
    if(!InterlockedCompareExchange(&live_decal_count,0,0))return;
    SurfaceKey key=surface_key(node);
    AcquireSRWLockExclusive(&lock);
    if(decal_store_remove(&decals,key)) {
        block.count=(int)decals.count; ++revision;
        InterlockedExchange(&live_decal_count,block.count);
    }
    ReleaseSRWLockExclusive(&lock);
}
static void destroy_mesh(void *node,intptr_t flag) {
    remove_mesh_decals(node);
    next_destroy_mesh(node,flag);
}

/* Every observed caller of the native level reset routine is chained. */
#define RESET_HOOK(N) static ResetFn next_reset_##N; static void reset_##N(void){clear_world();next_reset_##N();}
RESET_HOOK(0) RESET_HOOK(1) RESET_HOOK(2) RESET_HOOK(3)
RESET_HOOK(4) RESET_HOOK(5) RESET_HOOK(6) RESET_HOOK(7)

static int install_call(const HearthCallHookApiV1 *api,uint32_t site,uint32_t target,void *fn,void **next) {
    HearthHookResult r={.size=sizeof(r)};
    int status=api->Install(OWNER,game+site,game+target,fn,next,&r);
    return status==0 && r.handle && *next && !(r.flags&(8|16));
}
static int install_slot(const HearthHooksApiV1 *api,uint32_t slot,uint32_t target,void *fn,void **next) {
    HearthPtrHookRequest req={.size=sizeof(req),.version=1,.slot=(void **)(game+slot),
        .expected=game+target,.replacement=fn,.next=next};
    HearthHookResult r={.size=sizeof(r)};
    int status=api->InstallPointer(OWNER,&req,&r);
    return status==0 && r.handle && *next && !(r.flags&(8|16));
}
enum { S_ENABLED,S_DENSITY,S_LIMIT,S_DECAL_LIFE,S_SCALE,S_ATLAS,S_LONGER,S_LIFETIME,S_BLEED,S_CURVE,S_DURATION,S_RATE,S_COUNT };
static void apply_settings(void *user,uint32_t page,const double *values,uint32_t count) {
    (void)user; (void)page;
    if(count<S_COUNT) return;
    InterlockedExchange(&enabled,values[S_ENABLED]>=0.5);
    InterlockedExchange(&density,(LONG)values[S_DENSITY]);
    InterlockedExchange(&stain_limit,(LONG)values[S_LIMIT]);
    LONG decal_seconds=(LONG)values[S_DECAL_LIFE];
    InterlockedExchange(&decal_lifetime,decal_seconds==0?1:decal_seconds);
    InterlockedExchange(&scale_percent,(LONG)values[S_SCALE]);
    InterlockedExchange(&longer_lifetime,values[S_LONGER]>=0.5);
    InterlockedExchange(&lifetime_multiplier,(LONG)values[S_LIFETIME]);
    InterlockedExchange(&bleeding,values[S_BLEED]>=0.5);
    InterlockedExchange(&bleed_curve,(LONG)values[S_CURVE]);
    InterlockedExchange(&bleed_rate_percent,(LONG)values[S_RATE]);
    int old_duration=InterlockedCompareExchange(&bleed_duration_choice,0,0);
    int new_duration=(int)values[S_DURATION];
    AcquireSRWLockExclusive(&lock);
    block.atlas_percent=(int)values[S_ATLAS];
    if(new_duration!=old_duration) {
        rescale_bleeds_locked(old_duration,new_duration,simulation_time());
        InterlockedExchange(&bleed_duration_choice,new_duration);
    }
    decal_store_prune(&decals,simulation_time(),stain_limit,decal_lifetime);
    block.count=(int)decals.count;
    InterlockedExchange(&live_decal_count,block.count);
    if(!enabled) reset_locked();
    else if(!bleeding) clear_bleeds_locked();
    ++revision;
    ReleaseSRWLockExclusive(&lock);
}
static const HearthSettingV1 setting_rows[]={
    {sizeof(HearthSettingV1),HEARTH_BOOL,L"Enabled",L"Enhanced Blood",NULL,L"Leave blood marks when native spray particles hit world surfaces or physical objects.",L"section:Stains",1,0,1,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"Density",L"Particle sampling (%)",NULL,L"Percentage of blood particles tested for surface contact.",L"needs:Enabled",50,10,100,10},
    {sizeof(HearthSettingV1),HEARTH_INT,L"DecalLimit",L"Maximum decals",NULL,L"Maximum active decals; -1 removes the count limit. The oldest marks are removed first.",L"needs:Enabled",1000,-1,5000,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"DecalLifetime",L"Decal lifetime (seconds)",NULL,L"-1 disables fading and expiration. 1-600 seconds sets the lifetime (0 is treated as 1 second).",L"needs:Enabled",180,-1,600,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"Scale",L"Stain size (%)",NULL,L"Scale the radius of the native blood texture.",L"needs:Enabled",100,50,180,10},
    {sizeof(HearthSettingV1),HEARTH_INT,L"StainAtlas",L"Extra stain atlas (%)",NULL,L"Chance to use selected irregular masks from the native generic stain atlas.",L"needs:Enabled",35,0,100,5},
    {sizeof(HearthSettingV1),HEARTH_BOOL,L"LongerLifetime",L"Extended spray lifetime",NULL,L"Give the original blood particles time to reach the ground.",L"section:Blood spray;needs:Enabled",1,0,1,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"LifetimeMultiplier",L"Lifetime multiplier",NULL,L"Multiply the original 0.75s lifetime. Applies during the next particle update.",L"needs:LongerLifetime",3,1,5,1},
    {sizeof(HearthSettingV1),HEARTH_BOOL,L"Bleeding",L"Visual bleeding",NULL,L"Emit additional drops following a wound. Greater red damage lasts longer.",L"section:Bleeding;needs:Enabled",0,0,1,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"BleedCurve",L"Emission curve",NULL,L"Quadratic and exponential produce most drops early. Constant maintains a steady rate.",L"needs:Bleeding;choices:Constant|Linear|Quadratic|Exponential|Smooth",3,1,5,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"BleedDuration",L"Bleeding duration",NULL,L"Multiply the injury-dependent duration. Also rescales active wounds.",L"needs:Bleeding;choices:0.5x|0.75x|1x|1.5x|2x",3,1,5,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"BleedRate",L"Bleeding intensity (%)",NULL,L"Controls the number of additional visual drops for each wound.",L"needs:Bleeding",100,50,200,10},
};
__declspec(dllexport) void HearthModInitialize(const HearthInitV1 *ctx) {
    if(!ctx || ctx->version!=1 || InterlockedExchange(&loaded,1)) return;
    logger=ctx->log;
    game=(uint8_t *)GetModuleHandleW(NULL);
    HMODULE core=GetModuleHandleW(L"HearthCore.dll");
    if(!game || !core) return;
    HearthGetApiFn address=(HearthGetApiFn)GetProcAddress(core,"HearthGetAddressApi");
    HearthGetApiFn hooks=(HearthGetApiFn)GetProcAddress(core,"HearthGetHooksApi");
    HearthGetApiFn calls=(HearthGetApiFn)GetProcAddress(core,"HearthGetCallHookApi");
    HearthGetApiFn settings=(HearthGetApiFn)GetProcAddress(core,"HearthGetSettingsApi");
    const HearthAddressApiV1 *a=address?address(1):NULL;
    const HearthHooksApiV1 *h=hooks?hooks(1):NULL;
    const HearthCallHookApiV1 *c=calls?calls(1):NULL;
    if(!a || !h || !c || !a->Version() || wcscmp(a->Version(),GAME_VERSION)!=0) {
        log_message(L"Unsupported game version or Hearth hook API; mod inactive."); return;
    }
    if(!load_texture()) { log_message(L"Native blooddcl11d texture could not be decoded; mod inactive."); return; }
    if(block.atlas_available) log_message(L"Native stainset01d alpha loaded; five selected irregular stain variants available.");
    else log_message(L"Optional stainset01d could not be loaded; using the original blood texture.");
    int ok=install_slot(h,0x30f840,0xf42f0,(void *)update_particles,(void **)&next_update) &&
        install_slot(h,0x30f848,0xf43e0,(void *)spawn_particle,(void **)&next_spawn) &&
        install_slot(h,0x30f7a8,0xf5040,(void *)particle_tick,(void **)&next_particle_tick) &&
        install_slot(h,0x31b620,0x169200,(void *)actor_tick,(void **)&next_actor_tick) &&
        install_call(c,0x100384,0xf3710,(void *)configure_blood,(void **)&next_configure) &&
        install_call(c,0x15c735,0x159700,(void *)record_damage,(void **)&next_damage) &&
        install_call(c,0x15c7b9,0x1000e0,(void *)spray_large,(void **)&next_spray_large) &&
        install_call(c,0x15c7e8,0x1000e0,(void *)spray_small,(void **)&next_spray_small) &&
        install_call(c,0x16ee12,0x150ff0,(void *)ground_query,(void **)&next_ray) &&
        install_call(c,0x201652,0x1ffba0,(void *)draw_advanced,(void **)&next_draw_advanced) &&
        install_call(c,0x201666,0x200770,(void *)draw_direct,(void **)&next_draw_direct) &&
        install_call(c,0x20169f,0x1fbef0,(void *)render_globals,(void **)&next_render_globals) &&
        install_slot(h,0x2ff258,0x5cbb0,(void *)destroy_mesh,(void **)&next_destroy_mesh) &&
        install_call(c,0x1ed8e,0x1e1e0,(void *)resolve_use_program,(void **)&next_resolve_use) &&
        install_call(c,0x1eef7,0x1e1e0,(void *)resolve_matrix,(void **)&next_resolve_matrix) &&
        install_call(c,0x1e6fa,0x1e1e0,(void *)resolve_draw_elements,(void **)&next_resolve_draw) &&
        install_call(c,0x1241ff,0x124110,(void *)reset_0,(void **)&next_reset_0) &&
        install_call(c,0x1244e3,0x124110,(void *)reset_1,(void **)&next_reset_1) &&
        install_call(c,0x125722,0x124110,(void *)reset_2,(void **)&next_reset_2) &&
        install_call(c,0x1259f2,0x124110,(void *)reset_3,(void **)&next_reset_3) &&
        install_call(c,0x126ee7,0x124110,(void *)reset_4,(void **)&next_reset_4) &&
        install_call(c,0x1270fc,0x124110,(void *)reset_5,(void **)&next_reset_5) &&
        install_call(c,0x18b53f,0x124110,(void *)reset_6,(void **)&next_reset_6) &&
        install_call(c,0x18c401,0x124110,(void *)reset_7,(void **)&next_reset_7);
    if(!ok) {
        HearthReleaseResult r={.size=sizeof(r)}; h->ReleaseOwner(OWNER,&r);
        log_message(L"A native hook was refused; EnhancedBlood inactive."); return;
    }
    settings_api=settings?settings(1):NULL;
    if(settings_api) {
        HearthPageV1 page={.size=sizeof(page),.version=1,.id=OWNER,.title=L"Enhanced Blood",
            .count=sizeof(setting_rows)/sizeof(setting_rows[0]),.settings=setting_rows,.onApply=apply_settings};
        int handle=settings_api->RegisterPage(&page);
        if(handle>0) {
            double values[S_COUNT];
            for(unsigned i=0;i<S_COUNT;++i) {
                values[i]=setting_rows[i].defValue;
                settings_api->GetValue((uint32_t)handle,i,&values[i]);
            }
            apply_settings(NULL,(uint32_t)handle,values,S_COUNT);
        }
    }
    log_message(L"EnhancedBlood initialized: native blood texture, particle sweeps and isolated decal shader.");
}
