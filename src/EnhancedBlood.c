#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdatomic.h>
#include "hearth_sdk.h"
#include "surface_decals.h"
#include "stain_textures.h"

#define OWNER L"EnhancedBlood"
#define GAME_VERSION L"EX-00602000-F12F27F3"
#define MAX_PARTICLES 4096
#define MAX_SEGMENTS 8192
#define MAX_BLEEDS 64
#define MAX_DRIPS 128
#define MAX_LIFETIME_MULTIPLIER 5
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
_Static_assert(sizeof(Particle)==24,"Unexpected particle layout");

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
typedef void (APIENTRY *GetBufferParameterFn)(GLenum, GLenum, GLint *);
typedef void (APIENTRY *BindBufferBaseFn)(GLenum, GLuint, GLuint);
typedef void (APIENTRY *GetIntegeriFn)(GLenum, GLuint, GLint *);


typedef GLint (APIENTRY *GetUniformLocationFn)(GLuint, const char *);
typedef void (APIENTRY *Uniform1iFn)(GLint, GLint);
typedef void (APIENTRY *Uniform3iFn)(GLint, GLint, GLint, GLint);
typedef void (APIENTRY *Uniform1fFn)(GLint, GLfloat);
typedef void (APIENTRY *Uniform4fFn)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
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
static uint32_t generation, epoch = 1;
static _Atomic uint32_t revision=1;
static void *emitter;
static StainTextures stain_textures;
static DecalStore decals;
static DecalSnapshot snapshot;
static LONG enabled=1,density=50,stain_limit=1000,scale_percent=100,decal_lifetime=180;
static LONG scale_variation=10,atlas_percent=35,mirror_stains=1,axis_variation=10;
typedef struct { float gloss,normal,erosion,noise,blend; } MaterialControls;
static MaterialControls material_controls={1,1,0,0,0};
static _Atomic uint32_t material_revision=1;
static _Atomic float blur_factor=1.0f;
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

static int load_texture_file(const wchar_t *path) {
    return stain_textures_load(path,&stain_textures);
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

/* Choose appearance once at the collision event. Rotation, atlas layer and
   the user-bounded radius are then immutable for the lifetime of the mark. */
static float random_fraction(uint32_t seed) {
    return (float)(hash(seed)&0x00ffffffu)/16777216.0f;
}
static DecalAppearance choose_appearance(uint32_t serial) {
    float angle=random_fraction(serial^0x48f51f31u)*6.283185307f;
    unsigned extras=stain_textures.count>BLOOD_STAIN_COUNT?stain_textures.count-BLOOD_STAIN_COUNT:0;
    unsigned first=0,variants=BLOOD_STAIN_COUNT;
    if(extras && random_fraction(serial^0x7a7c251du)*100.0f<(float)atlas_percent) {
        first=BLOOD_STAIN_COUNT;variants=extras;
    }
    unsigned primary=first+hash(serial^0xdac706a3u)%variants;
    unsigned blend_first=0,blend_variants=BLOOD_STAIN_COUNT;
    if(extras && random_fraction(serial^0x3f2d52c1u)*100.0f<(float)atlas_percent) {
        blend_first=BLOOD_STAIN_COUNT;blend_variants=extras;
    }
    unsigned secondary=blend_first+hash(serial^0x8ec1c7e3u)%blend_variants;
    if(secondary==primary&&blend_variants>1) {
        secondary=blend_first+(secondary-blend_first+1)%blend_variants;
    }
    float variation=(float)axis_variation/100.0f;
    float u=1.0f/(1.0f-variation*random_fraction(serial^0xa4bcaee1u));
    float v=1.0f/(1.0f-variation*random_fraction(serial^0x6e70d204u));
    if(mirror_stains) {
        unsigned signs=hash(serial^0x019ed415u);
        if(signs&1)u=-u;
        if(signs&2)v=-v;
    }
    return (DecalAppearance){
        .cosine=cosf(angle),.sine=sinf(angle),
        .intensity=0.85f+0.20f*random_fraction(serial^0x24db0e11u),
        .layer=primary,.inverse_u=u,.inverse_v=v,
        .blend_weight=0.5f+0.5f*random_fraction(serial^0x3bca21d7u),
        .blend_layer=secondary
    };
}
static float choose_radius(uint32_t serial) {
    float variation=(float)scale_variation/100.0f;
    return 18.0f*(float)InterlockedCompareExchange(&scale_percent,0,0)/100.0f*
        (1.0f-variation*random_fraction(serial^0x5a9d3b47u));
}
static int add_stain(const SurfaceHit *hit,uint32_t serial) {
    size_t previous=decals.count;
    int added=decal_store_add_styled(&decals,hit,choose_radius(serial),simulation_time(),
        InterlockedCompareExchange(&stain_limit,0,0),
        InterlockedCompareExchange(&decal_lifetime,0,0),choose_appearance(serial));
    if(added||previous!=decals.count) {
        InterlockedExchange(&live_decal_count,(LONG)decals.count);
        ++revision;
    }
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

        AcquireSRWLockExclusive(&lock);
        Track *t=&tracked[segment.index];
        if (segment.epoch==epoch && segment.generation==t->generation && !t->deposited) {
            if(add_stain(&impact,segment.generation)) {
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

/* Hardware-filtered individual layers, with bounded and validated spatial
   chains. The renderer retains the original game's lighting and applies
   blood pigment plus view-dependent normal/gloss variation in its own pass. */
#define MAX_GPU_CHAIN 256
static const char fragment_code[] =
    "\nlayout(std430) readonly buffer EnhancedBloodDecals { vec4 ebData[]; };\n"
    "uniform int ebEnabled,ebLayers; uniform ivec3 ebObject; uniform float ebClock,ebLifetime,ebBlur;\n"
    "uniform sampler2DArray ebStains; uniform mat4 ebMVP; uniform vec4 ebMaterial; uniform float ebBlend;\n"
    "uint ebHash(uint v){v^=v>>16u;v*=0x7feb352du;v^=v>>15u;v*=0x846ca68bu;return v^(v>>16u);}\n"
    "uint ebCellHash(ivec3 c,ivec3 k){return ebHash(uint(c.x)*0x8da6b343u^uint(c.y)*0xd8163841u^uint(c.z)*0xcb1ab31fu^"
    "uint(k.x)*0x9e3779b9u^uint(k.y)*0x85ebca6bu^uint(k.z)*0xc2b2ae35u);}\n"
    /* One smooth value-noise octave. Its analytical Jacobian is also used
       for mip gradients and tangent-space normal orientation. */
    "vec2 ebNoisePoint(ivec2 p){uint h=ebHash(uint(p.x)*0x8da6b343u^uint(p.y)*0xd8163841u);"
    "return vec2(float(h&65535u),float(h>>16u))/65535.0;}\n"
    "mat2 ebWarp(inout vec2 uv,float seed,float strength){"
    "vec2 q=uv*5.0+vec2(seed*37.0,seed*19.0);ivec2 p=ivec2(floor(q));"
    "vec2 t=fract(q),f=t*t*(3.0-2.0*t);"
    "vec2 a=ebNoisePoint(p),b=ebNoisePoint(p+ivec2(1,0)),"
    "c=ebNoisePoint(p+ivec2(0,1)),d=ebNoisePoint(p+ivec2(1,1));"
    "vec2 value=mix(mix(a,b,f.x),mix(c,d,f.x),f.y);"
    "vec2 ddx=mix(b-a,d-c,f.y)*(6.0*t.x*(1.0-t.x)*5.0);"
    "vec2 ddy=mix(c-a,d-b,f.x)*(6.0*t.y*(1.0-t.y)*5.0);"
    "uv+=(value-0.5)*strength;return mat2(1.0)+mat2(ddx,ddy)*strength;}\n"
    "vec4 ebSample(vec2 uv,vec2 dx,vec2 dy,int layer){"
    "if(any(lessThan(uv,vec2(0)))||any(greaterThan(uv,vec2(1))))return vec4(0,0,0.5,0.5);"
    "return textureGrad(ebStains,vec3(uv,float(layer)),dx*ebBlur,dy*ebBlur);}\n"
    "vec4 ebPatch(vec2 p,vec2 dx,vec2 dy,mat2 transform,vec4 shape,int layer,float seed,float weight){"
    "if(weight<0.00001)return vec4(0);"
    "vec2 uv=transform*p+0.5;"
    "if(any(lessThan(uv,vec2(-0.1)))||any(greaterThan(uv,vec2(1.1))))return vec4(0);"
    "mat2 jacobian=transform;if(ebMaterial.w>0.0)jacobian=ebWarp(uv,seed,ebMaterial.w)*transform;"
    "dx=jacobian*dx;dy=jacobian*dy;"
    "vec4 a=ebSample(uv,dx,dy,layer);vec2 slope=a.ba*2.0-1.0;"
    "float mixWeight=min(ebBlend*shape.w,0.65);"
    "if(mixWeight>0.0&&shape.z>=0.0&&shape.z<float(ebLayers)&&int(shape.z)!=layer){"
    "float signTurn=seed>0.0?1.0:-1.0;mat2 turn=mat2(0.0,signTurn,-signTurn,0.0);"
    "vec4 b=ebSample(turn*(uv-0.5)+0.5,turn*dx,turn*dy,int(shape.z));"
    "slope=mix(slope,transpose(turn)*(b.ba*2.0-1.0),mixWeight);"
    "a.rg=mix(a.rg,b.rg,mixWeight);a.r=clamp(a.r*1.15,0.0,1.0);}"
    "return vec4(a.rg,transpose(jacobian)*slope);}\n"
    "vec3 ebApply(vec3 localPos){"
    "int capacity=ebData.length(); if(ebEnabled==0||capacity<4||ebLayers<1)return vec3(1);"
    "vec4 header=ebData[0];"
    "if(!(header.x>=0&&header.x<float(capacity-2)&&header.y>=1&&header.y<float(capacity)&&"
    "header.z>=4&&header.z<=float(capacity)))return vec3(1);"
    "int mask=int(header.x),count=int(header.y),used=int(header.z),records=mask+2;"
    "if(records>=used||count>(used-records)/4)return vec3(1);"
    "int links=records+count*4;if(links>=used)return vec3(1);"
    "vec3 dx=dFdx(localPos),dy=dFdy(localPos),normal=cross(dx,dy);"
    "float nl=length(normal);if(!(nl>0.00001))return vec3(1);normal/=nl;"
    "vec3 w=normal*normal;w*=w;w/=max(dot(w,vec3(1)),0.00001);"
    "if(!all(lessThan(abs(localPos),vec3(10000000.0))))return vec3(1);"
    "ivec3 cell=ivec3(floor(localPos/64.0));"
    "uint bucket=ebCellHash(cell,ebObject)&uint(mask);vec4 head=ebData[1+int(bucket)];"
    "if(!(head.x>=float(links)&&head.x<float(used-1)&&head.y>=1))return vec3(1);"
    "int link=int(head.x),budget=int(min(head.y,256.0));"
    "vec3 view=vec3(ebMVP[0].w,ebMVP[1].w,ebMVP[2].w);"
    "if(dot(view,view)<0.00000001)view=vec3(ebMVP[0].z,ebMVP[1].z,ebMVP[2].z);"
    "view/=max(length(view),0.00001);"
    "float opacity=0.0;vec3 tint=vec3(1);"
    "for(int step=0;step<budget;++step){"
    "if(link<links||link>=used-1||(link-links)%2!=0)break;"
    "vec4 entry=ebData[link],owner=ebData[link+1];"
    "int previous=link;link=-1;"
    "if(entry.w>=float(links)&&entry.w<float(previous))link=int(entry.w);"
    "if(any(notEqual(entry.xyz,vec3(cell)))||any(notEqual(owner.xyz,vec3(ebObject))))continue;"
    "if(!(owner.w>=float(records)&&owner.w<float(links-3)))continue;"
    "int index=int(owner.w);if((index-records)%4!=0)continue;"
    "vec4 spot=ebData[index],axis=ebData[index+1],style=ebData[index+2],shape=ebData[index+3];"
    "if(!(spot.w>0.0001&&spot.w<=100&&style.z>=0&&style.z<float(ebLayers)&&"
    "abs(style.x)<=2.001&&abs(style.y)<=2.001&&style.w>=0&&style.w<=1.2&&"
    "abs(shape.x)<=2.001&&abs(shape.y)<=2.001&&shape.w>=0&&shape.w<=1.0))continue;"
    "if(!all(lessThan(abs(spot.xyz),vec3(10000000.0)))||!all(lessThanEqual(abs(axis.xyz),vec3(1.1))))continue;"
    "vec3 p=(localPos-spot.xyz)/spot.w;"
    "float depth=abs(dot(p,axis.xyz)),dist2=dot(p,p);if(!(depth<=0.24&&dist2<=1.0))continue;"
    "float age=max(0.0,ebClock-axis.w);if(ebLifetime>=0.0&&age>=ebLifetime)continue;"
    "float facing=smoothstep(0.2,0.65,abs(dot(normal,axis.xyz)));if(facing<=0.0)continue;"
    "mat2 r=mat2(style.xy,shape.xy);int layer=int(style.z);float seed=style.x*0.53+shape.x*0.29;"
    "vec3 gdx=dx*(0.5/spot.w),gdy=dy*(0.5/spot.w);"
    "vec4 tx=ebPatch(p.zy*0.5,gdx.zy,gdy.zy,r,shape,layer,seed,w.x);"
    "vec4 ty=ebPatch(p.xz*0.5,gdx.xz,gdy.xz,r,shape,layer,seed,w.y);"
    "vec4 tz=ebPatch(p.xy*0.5,gdx.xy,gdy.xy,r,shape,layer,seed,w.z);"
    "vec4 t=tx*w.x+ty*w.y+tz*w.z;"
    "float coverage=clamp((t.r-ebMaterial.z)/(1.0-ebMaterial.z),0.0,1.0);float alpha=coverage*clamp(style.w,0.0,1.2)*facing*(1.0-smoothstep(0.08,0.24,depth))"
    "*(1.0-smoothstep(0.64,1.0,dist2))*(ebLifetime<0.0?1.0:1.0-smoothstep(ebLifetime*0.6,ebLifetime,age));"
    "if(alpha<=opacity)continue;"
    "opacity=alpha;"
    "vec2 sx=tx.ba,sy=ty.ba,sz=tz.ba;"
    "vec3 slope=vec3(0,sx.y,sx.x)*w.x+vec3(sy.x,0,sy.y)*w.y+vec3(sz.x,sz.y,0)*w.z;"
    "slope*=ebMaterial.y;vec3 bumped=normal+slope*0.38;bumped/=max(length(bumped),0.00001);"
    "float grazing=1.0-clamp(abs(dot(bumped,view)),0.0,1.0);"
    "float sheen=clamp(t.g*ebMaterial.x*(0.14+0.50*grazing*grazing)+length(slope)*0.10,0.0,1.0);"
    "tint=mix(vec3(0.35,0.040,0.024),vec3(0.73,0.20,0.12),sheen);"
    "}return mix(vec3(1),tint,clamp(opacity*1.35,0.0,0.94));}\n";

static void *gl_proc(const char *name) {
    PROC p=wglGetProcAddress(name);
    if (!p || p==(PROC)1 || p==(PROC)2 || p==(PROC)3 || p==(PROC)-1) return NULL;
    return (void *)p;
}
static GLuint ssbo,stain_texture;
static GLuint overlay_program,native_program,armed_program;
static int overlay_attempted,draw_armed;
static GLint overlay_object,overlay_clock,overlay_lifetime,overlay_enabled,overlay_matrix,overlay_sampler,overlay_layers,overlay_blur;
static GLint overlay_material,overlay_blend;
static void *draw_renderer;
static GLfloat draw_mvp[16];
static int uniforms_ready;
static SurfaceKey uniform_key;
static GLfloat uniform_mvp[16];
static float uniform_clock,uniform_lifetime,uniform_blur_value;
static MaterialControls frame_material;
static uint32_t frame_material_revision,uniform_material_revision;
typedef void (APIENTRY *BlendSeparateFn)(GLenum,GLenum,GLenum,GLenum);
typedef void (APIENTRY *BlendEquationSeparateFn)(GLenum,GLenum);
static BlendSeparateFn blend_separate;
static BlendEquationSeparateFn blend_equation;
static HGLRC render_context;
static uint32_t uploaded_revision,snapshot_origin,next_expiry;
static uint32_t failed_revision;
static LONG failed_serial;
static int snapshot_failed;
static ULONGLONG failed_at;
static int scheduled_lifetime=-2;
static ULONGLONG last_snapshot_ms;
static LONG frame_serial;
static int frame_ready,gl_ready;
static SurfaceKey current_render_key;
static float frame_clock,frame_lifetime,frame_blur;
static GLint storage_maximum;
static size_t storage_capacity;
static DecalStore render_copy;
static GenBuffersFn gen_buffers;
static BindBufferFn bind_buffer;
static BufferDataFn buffer_data;
static BufferSubDataFn buffer_update;
static GetBufferParameterFn buffer_parameter;
static BindBufferBaseFn bind_base;
static GetIntegeriFn indexed_integer;


static GetUniformLocationFn uniform_location;
static Uniform1iFn uniform_int;
static Uniform3iFn uniform_3int;
static Uniform1fFn uniform_float;
static Uniform4fFn uniform_4float;
static GetResourceIndexFn resource_index;
static StorageBindingFn storage_binding;
static UseProgramFn overlay_use;
static MatrixFn overlay_set_matrix;
#define STAIN_TARGET 0x8C1A
#define STAIN_BINDING 0x8C1D
#define GL_ACTIVE_TEXTURE_VALUE 0x84E0
#define GL_TEXTURE0_VALUE 0x84C0
typedef void (APIENTRY *ActiveTextureFn)(GLenum);
typedef void (APIENTRY *TexImage3DFn)(GLenum,GLint,GLint,GLsizei,GLsizei,GLsizei,GLint,GLenum,GLenum,const void *);
typedef void (APIENTRY *GenerateMipmapFn)(GLenum);
typedef void (APIENTRY *BindSamplerFn)(GLuint,GLuint);
typedef void (APIENTRY *BindBuffersBaseFn)(GLenum,GLuint,GLsizei,const GLuint *);
static ActiveTextureFn active_texture;
static BindSamplerFn bind_sampler;
static BindBuffersBaseFn bind_buffers_base;

static int upload_stain_texture(void) {
    TexImage3DFn image=gl_proc("glTexImage3D");
    GenerateMipmapFn mipmaps=gl_proc("glGenerateMipmap");
    active_texture=gl_proc("glActiveTexture");
    bind_sampler=gl_proc("glBindSampler");
    if(!image||!mipmaps||!active_texture||!bind_sampler||!stain_textures.pixels)return 0;
    GLint maximum=0,layers=0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE,&maximum);
    glGetIntegerv(0x88FF,&layers);
    if(maximum<STAIN_RESOLUTION||layers<(GLint)stain_textures.count)return 0;
    GLint active_unit=0,previous=0,unpack_buffer=0;
    glGetIntegerv(GL_ACTIVE_TEXTURE_VALUE,&active_unit);
    active_texture(GL_TEXTURE0_VALUE);
    glGetIntegerv(STAIN_BINDING,&previous);
    glGetIntegerv(0x88EF,&unpack_buffer);
    const GLenum unpack_flags[]={GL_UNPACK_ALIGNMENT,GL_UNPACK_ROW_LENGTH,GL_UNPACK_SKIP_ROWS,
        GL_UNPACK_SKIP_PIXELS,0x806E,0x806D};
    GLint unpack_values[6];
    for(unsigned i=0;i<6;++i){
        glGetIntegerv(unpack_flags[i],&unpack_values[i]);
        glPixelStorei(unpack_flags[i],i==0?1:0);
    }
    if(unpack_buffer)bind_buffer(0x88EC,0);
    glGenTextures(1,&stain_texture);
    glBindTexture(STAIN_TARGET,stain_texture);
    glTexParameteri(STAIN_TARGET,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(STAIN_TARGET,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(STAIN_TARGET,GL_TEXTURE_WRAP_S,0x812F);
    glTexParameteri(STAIN_TARGET,GL_TEXTURE_WRAP_T,0x812F);
    image(STAIN_TARGET,0,0x8058,STAIN_RESOLUTION,STAIN_RESOLUTION,
          (GLsizei)stain_textures.count,0,GL_RGBA,GL_UNSIGNED_BYTE,stain_textures.pixels);
    mipmaps(STAIN_TARGET);
    GLint width=0,depth=0;
    glGetTexLevelParameteriv(STAIN_TARGET,0,GL_TEXTURE_WIDTH,&width);
    glGetTexLevelParameteriv(STAIN_TARGET,0,0x8071,&depth);
    glBindTexture(STAIN_TARGET,(GLuint)previous);
    active_texture((GLenum)active_unit);
    if(unpack_buffer)bind_buffer(0x88EC,(GLuint)unpack_buffer);
    for(unsigned i=0;i<6;++i)glPixelStorei(unpack_flags[i],unpack_values[i]);
    if(width!=STAIN_RESOLUTION||depth!=(GLint)stain_textures.count){
        if(stain_texture)glDeleteTextures(1,&stain_texture);
        stain_texture=0;
    }
    if(stain_texture) {
        wchar_t message[128];
        swprintf(message,128,L"Uploaded %u isolated 512x512 stain layers with hardware mipmaps.",stain_textures.count);
        log_message(message);
    } else log_message(L"Could not allocate the isolated stain texture array.");
    return stain_texture!=0;
}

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
    static const char *main_code="\nvoid main(){vec3 tint=ebApply(ebLocal);"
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

        GLuint s=resource_index(program,SSBO_INTERFACE,"EnhancedBloodDecals");
        overlay_object=uniform_location(program,"ebObject");
        overlay_clock=uniform_location(program,"ebClock");
        overlay_lifetime=uniform_location(program,"ebLifetime");
        overlay_enabled=uniform_location(program,"ebEnabled");
        overlay_matrix=uniform_location(program,"ebMVP");
        overlay_sampler=uniform_location(program,"ebStains");
        overlay_layers=uniform_location(program,"ebLayers");
        overlay_blur=uniform_location(program,"ebBlur");
        overlay_material=uniform_location(program,"ebMaterial");
        overlay_blend=uniform_location(program,"ebBlend");
        if(s!=0xffffffffu&&overlay_object>=0&&overlay_clock>=0&&
           overlay_lifetime>=0&&overlay_enabled>=0&&overlay_matrix>=0&&
           overlay_sampler>=0&&overlay_layers>=0&&overlay_blur>=0&&overlay_material>=0&&overlay_blend>=0) {
            storage_binding(program,s,SSBO_SLOT);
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
    if(context==render_context)return gl_ready;
    render_context=context;ssbo=stain_texture=0;storage_capacity=0;uploaded_revision=0;
    frame_ready=gl_ready=0;overlay_program=0;overlay_attempted=0;scheduled_lifetime=-2;uniforms_ready=0;snapshot_failed=0;

    gen_buffers=(GenBuffersFn)gl_proc("glGenBuffers");
    bind_buffer=(BindBufferFn)gl_proc("glBindBuffer");
    buffer_data=(BufferDataFn)gl_proc("glBufferData");
    buffer_update=(BufferSubDataFn)gl_proc("glBufferSubData");
    buffer_parameter=(GetBufferParameterFn)gl_proc("glGetBufferParameteriv");
    bind_base=(BindBufferBaseFn)gl_proc("glBindBufferBase");
    indexed_integer=(GetIntegeriFn)gl_proc("glGetIntegeri_v");
    bind_buffers_base=gl_proc("glBindBuffersBase");


    uniform_location=(GetUniformLocationFn)gl_proc("glGetUniformLocation");
    uniform_int=(Uniform1iFn)gl_proc("glUniform1i");
    uniform_3int=(Uniform3iFn)gl_proc("glUniform3i");
    uniform_float=(Uniform1fFn)gl_proc("glUniform1f");
    uniform_4float=(Uniform4fFn)gl_proc("glUniform4f");
    resource_index=(GetResourceIndexFn)gl_proc("glGetProgramResourceIndex");
    storage_binding=(StorageBindingFn)gl_proc("glShaderStorageBlockBinding");
    if(!gen_buffers||!bind_buffer||!buffer_data||!buffer_update||!buffer_parameter||!bind_base||
       !indexed_integer||!uniform_location||!uniform_int||
       !uniform_3int||!uniform_float||!uniform_4float||!resource_index||!storage_binding)return 0;
    GLint storage_bindings=0;
    glGetIntegerv(SSBO_MAX_BINDINGS,&storage_bindings);
    glGetIntegerv(SSBO_MAX_SIZE,&storage_maximum);
    gl_ready=storage_bindings>SSBO_SLOT&&storage_maximum>0;
    if(gl_ready)gl_ready=initialize_overlay()&&upload_stain_texture();
    return gl_ready;
}
/* Called at the renderer's world-pass boundary, not once per mesh.
   Snapshot packing and driver calls are outside the physics lock. */
static LONG chain_warning;
static void record_snapshot_failure(uint32_t captured_revision,LONG serial) {
    snapshot_failed=1;failed_revision=captured_revision;failed_serial=serial;
    failed_at=GetTickCount64();
    frame_serial=-1;uploaded_revision=0;
    if(!InterlockedExchange(&storage_failed,1))
        log_message(L"Could not allocate decal storage; retry after a stain change or scheduled expiry.");
}
static void prepare_decals(void) {
    frame_ready=0;
    if(!active(&enabled)||!InterlockedCompareExchange(&live_decal_count,0,0)||!initialize_gl())return;
    uint32_t now=simulation_time();
    LONG serial=InterlockedCompareExchange(&scene_serial,0,0);
    int lifetime=InterlockedCompareExchange(&decal_lifetime,0,0);
    uint32_t captured_revision=atomic_load(&revision);
    int rebuild=0;
    if(snapshot_failed&&failed_serial==serial&&scheduled_lifetime==lifetime&&
       (lifetime<0||!reached(now,next_expiry))) {
        if(failed_revision==captured_revision||GetTickCount64()-failed_at<1000)return;
    }
    /* A clean snapshot takes the lock only for an actual change or when
       the oldest retained stain reaches its scheduled expiry. */
    if(!ssbo||frame_serial!=serial||uploaded_revision!=captured_revision||
        scheduled_lifetime!=lifetime||(lifetime>=0&&reached(now,next_expiry))) {
        ULONGLONG wall=GetTickCount64();
        AcquireSRWLockExclusive(&lock);
        serial=InterlockedCompareExchange(&scene_serial,0,0);
        if(decal_store_prune(&decals,now,InterlockedCompareExchange(&stain_limit,0,0),lifetime)) {
            InterlockedExchange(&live_decal_count,(LONG)decals.count);++revision;
        }
        scheduled_lifetime=lifetime;
        if(decals.count&&lifetime>=0)next_expiry=decals.items[0].born+(uint32_t)lifetime*1000u;
        if(!decals.count){ReleaseSRWLockExclusive(&lock);return;}
        captured_revision=atomic_load(&revision);
        if(!ssbo||frame_serial!=serial||uploaded_revision!=captured_revision) {
            if(!ssbo||frame_serial!=serial||wall-last_snapshot_ms>=8) {
                if(decals.count>render_copy.capacity) {
                    size_t capacity=decals.capacity;
                    SurfaceDecal *copy=realloc(render_copy.items,capacity*sizeof(*copy));
                    if(!copy){ReleaseSRWLockExclusive(&lock);record_snapshot_failure(captured_revision,serial);return;}
                    render_copy.items=copy;render_copy.capacity=capacity;
                }
                render_copy.count=decals.count;
                render_copy.time_origin=decals.time_origin;
                memcpy(render_copy.items,decals.items,decals.count*sizeof(*decals.items));
                rebuild=1;
            }
        }
        ReleaseSRWLockExclusive(&lock);
        if(rebuild) {
            uploaded_revision=0;frame_serial=-1;
            if(!decal_snapshot_build(&render_copy,&snapshot)||
                snapshot.count>(size_t)storage_maximum/sizeof(GpuVec4)) {
                record_snapshot_failure(captured_revision,serial);
                return;
            }
            if(snapshot.max_chain>MAX_GPU_CHAIN&&!InterlockedExchange(&chain_warning,1))
                log_message(L"Dense decal bucket: shader traversal limited to 256 newest candidates.");
            if(serial!=InterlockedCompareExchange(&scene_serial,0,0))return;
            GLint previous=0;
            glGetIntegerv(SSBO_BINDING,&previous);
            if(!ssbo)gen_buffers(1,&ssbo);
            if(!ssbo){record_snapshot_failure(captured_revision,serial);return;}
            size_t bytes=snapshot.count*sizeof(GpuVec4);
            if(bytes>storage_capacity) {
                storage_capacity=snapshot.capacity*sizeof(GpuVec4);
                if(storage_capacity>(size_t)storage_maximum)storage_capacity=bytes;
            }
            bind_buffer(SSBO_TARGET,ssbo);
            buffer_data(SSBO_TARGET,(intptr_t)storage_capacity,NULL,0x88E0);
            GLint allocated=0;
            buffer_parameter(SSBO_TARGET,0x8764,&allocated);
            if(allocated<0||(size_t)allocated<bytes) {
                bind_buffer(SSBO_TARGET,(GLuint)previous);
                record_snapshot_failure(captured_revision,serial);
                return;
            }
            buffer_update(SSBO_TARGET,0,(intptr_t)bytes,snapshot.data);
            bind_buffer(SSBO_TARGET,(GLuint)previous);
            snapshot_origin=render_copy.time_origin;
            uploaded_revision=captured_revision;last_snapshot_ms=wall;frame_serial=serial;
            snapshot_failed=0;
        }
    }
    if(serial!=InterlockedCompareExchange(&scene_serial,0,0))return;
    frame_clock=lifetime<0?0.0f:(float)(now-snapshot_origin)/1000.0f;
    frame_lifetime=(float)lifetime;
    frame_blur=atomic_load(&blur_factor);
    uint32_t changes=atomic_load(&material_revision);
    if(changes!=frame_material_revision) {
        AcquireSRWLockShared(&lock);
        frame_material=material_controls;
        frame_material_revision=atomic_load(&material_revision);
        ReleaseSRWLockShared(&lock);
    }
    frame_ready=ssbo&&stain_texture&&frame_serial==serial;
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
    if(program&&!render_context)initialize_gl();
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
/* GL 4.4 multi-bind doesn't alter the generic SSBO binding. The fallback
   restores it explicitly. A foreign indexed binding is never overwritten. */
static void bind_stain_storage(GLuint buffer) {
    if(bind_buffers_base) {
        bind_buffers_base(SSBO_TARGET,SSBO_SLOT,1,&buffer);
    } else {
        GLint previous=0;
        glGetIntegerv(SSBO_BINDING,&previous);
        bind_base(SSBO_TARGET,SSBO_SLOT,buffer);
        bind_buffer(SSBO_TARGET,(GLuint)previous);
    }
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
    GLint previous_storage=0;
    indexed_integer(SSBO_BINDING,SSBO_SLOT,&previous_storage);
    if(previous_storage&&previous_storage!=(GLint)ssbo)return;
    if(!previous_storage)bind_stain_storage(ssbo);
    GLint previous_unit=0,previous_texture=0,previous_sampler=0;
    glGetIntegerv(GL_ACTIVE_TEXTURE_VALUE,&previous_unit);
    if(previous_unit!=GL_TEXTURE0_VALUE)active_texture(GL_TEXTURE0_VALUE);
    glGetIntegerv(STAIN_BINDING,&previous_texture);
    glGetIntegerv(0x8919,&previous_sampler);
    if(previous_sampler)bind_sampler(0,0);
    glBindTexture(STAIN_TARGET,stain_texture);
    glGetIntegerv(GL_DEPTH_FUNC,&depth);
    glGetIntegerv(0x80C9,&src_rgb);glGetIntegerv(0x80C8,&dst_rgb);
    glGetIntegerv(0x80CB,&src_alpha);glGetIntegerv(0x80CA,&dst_alpha);
    glGetIntegerv(0x8009,&eq_rgb);glGetIntegerv(0x883D,&eq_alpha);
    overlay_use(overlay_program);
    if(!uniforms_ready) {
        uniform_int(overlay_enabled,1);
        uniform_int(overlay_sampler,0);
        uniform_int(overlay_layers,(GLint)stain_textures.count);
    }
    if(!uniforms_ready||memcmp(uniform_mvp,draw_mvp,sizeof(draw_mvp))) {
        overlay_set_matrix(overlay_matrix,1,GL_FALSE,draw_mvp);
        memcpy(uniform_mvp,draw_mvp,sizeof(draw_mvp));
    }
    if(!uniforms_ready||!surface_key_equal(uniform_key,current_render_key)){
        uniform_3int(overlay_object,(GLint)current_render_key.low,(GLint)current_render_key.high,(GLint)current_render_key.signature);
        uniform_key=current_render_key;
    }
    if(!uniforms_ready||uniform_clock!=frame_clock){uniform_float(overlay_clock,frame_clock);uniform_clock=frame_clock;}
    if(!uniforms_ready||uniform_lifetime!=frame_lifetime){uniform_float(overlay_lifetime,frame_lifetime);uniform_lifetime=frame_lifetime;}
    if(!uniforms_ready||uniform_blur_value!=frame_blur){uniform_float(overlay_blur,frame_blur);uniform_blur_value=frame_blur;}
    if(!uniforms_ready||uniform_material_revision!=frame_material_revision) {
        uniform_4float(overlay_material,frame_material.gloss,frame_material.normal,
            frame_material.erosion,frame_material.noise);
        uniform_float(overlay_blend,frame_material.blend);
        uniform_material_revision=frame_material_revision;
    }
    uniforms_ready=1;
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
    glBindTexture(STAIN_TARGET,(GLuint)previous_texture);
    if(previous_sampler)bind_sampler(0,(GLuint)previous_sampler);
    if(previous_unit!=GL_TEXTURE0_VALUE)active_texture((GLenum)previous_unit);
    if(!previous_storage)bind_stain_storage(0);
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
        ++revision;
        InterlockedExchange(&live_decal_count,(LONG)decals.count);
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
enum { S_ENABLED,S_DENSITY,S_LIMIT,S_DECAL_LIFE,S_SCALE,S_ATLAS,S_LONGER,S_LIFETIME,S_BLEED,S_CURVE,S_DURATION,S_RATE,S_VARIATION,S_BLUR,
       S_GLOSS,S_NORMAL_STRENGTH,S_MIRROR,S_AXIS_SCALE,S_EROSION,S_NOISE,S_NOISE_STRENGTH,S_BLEND,S_BLEND_AMOUNT,S_COUNT };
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
    atlas_percent=(LONG)values[S_ATLAS];
    scale_variation=(LONG)fmax(0,fmin(50,values[S_VARIATION]));
    mirror_stains=values[S_MIRROR]>=0.5;
    axis_variation=(LONG)fmax(0,fmin(50,values[S_AXIS_SCALE]));
    atomic_store(&blur_factor,exp2f((float)fmax(0,fmin(100,values[S_BLUR]))*0.05f));
    MaterialControls controls={
        .gloss=(float)fmax(0,fmin(200,values[S_GLOSS]))*0.01f,
        .normal=(float)fmax(0,fmin(200,values[S_NORMAL_STRENGTH]))*0.01f,
        .erosion=(float)fmax(0,fmin(100,values[S_EROSION]))*0.008f,
        .noise=values[S_NOISE]>=0.5?(float)fmax(0,fmin(100,values[S_NOISE_STRENGTH]))*0.0018f:0,
        .blend=values[S_BLEND]>=0.5?(float)fmax(0,fmin(100,values[S_BLEND_AMOUNT]))*0.01f:0
    };
    if(memcmp(&controls,&material_controls,sizeof(controls))) {
        material_controls=controls;
        ++material_revision;
    }
    if(new_duration!=old_duration) {
        rescale_bleeds_locked(old_duration,new_duration,simulation_time());
        InterlockedExchange(&bleed_duration_choice,new_duration);
    }
    if(decal_store_prune(&decals,simulation_time(),stain_limit,decal_lifetime))++revision;

    InterlockedExchange(&live_decal_count,(LONG)decals.count);
    if(!enabled) reset_locked();
    else if(!bleeding) clear_bleeds_locked();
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
    {sizeof(HearthSettingV1),HEARTH_INT,L"StainSizeVariation",L"Stain size variation (%)",NULL,L"Random reduction from the chosen stain size. 10% means 90-100% of that size; applies to new stains.",L"section:Stain appearance;needs:Enabled",10,0,50,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"StainBlur",L"Stain blur (%)",NULL,L"0% uses sharp texture filtering; 100% uses the softest mip levels. Applies to existing stains.",L"needs:Enabled",0,0,100,5},
    {sizeof(HearthSettingV1),HEARTH_INT,L"StainGlossStrength",L"Gloss strength (%)",NULL,L"Controls the wet sheen from the native gloss map. 0 disables its contribution.",L"needs:Enabled",100,0,200,5},
    {sizeof(HearthSettingV1),HEARTH_INT,L"StainNormalStrength",L"Normal strength (%)",NULL,L"Controls surface relief from the native normal map. 0 uses a flat stain.",L"needs:Enabled",100,0,200,5},
    {sizeof(HearthSettingV1),HEARTH_BOOL,L"StainMirroring",L"Random mirroring",NULL,L"Randomly mirrors each new stain horizontally and vertically.",L"needs:Enabled",1,0,1,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"StainAxisVariation",L"Non-uniform scale (%)",NULL,L"Randomly scales each UV axis independently; combines with uniform size variation. 0 disables it.",L"needs:Enabled",10,0,50,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"StainAlphaErosion",L"Alpha erosion (%)",NULL,L"Erodes translucent edges and small details. 0 preserves the original coverage.",L"needs:Enabled",0,0,100,5},
    {sizeof(HearthSettingV1),HEARTH_BOOL,L"StainUVNoise",L"UV distortion",NULL,L"Uses smooth value noise to distort all stain maps together. Additional GPU work.",L"needs:Enabled",0,0,1,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"StainNoiseStrength",L"UV distortion strength (%)",NULL,L"Controls the amount of smooth UV deformation.",L"needs:StainUVNoise",35,0,100,5},
    {sizeof(HearthSettingV1),HEARTH_BOOL,L"StainTextureBlending",L"Texture blending",NULL,L"Combines two distinct stain patterns in a single decal. Additional texture samples.",L"needs:Enabled",0,0,1,1},
    {sizeof(HearthSettingV1),HEARTH_INT,L"StainBlendAmount",L"Texture blend amount (%)",NULL,L"Controls how strongly the secondary pattern contributes.",L"needs:StainTextureBlending",50,0,100,5},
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
    if(stain_textures.count>BLOOD_STAIN_COUNT) log_message(L"Seven native blood stains and three selected red spill masks loaded.");
    else log_message(L"Optional stain atlas unavailable; seven native blood stains loaded.");
    wchar_t maps_message[128];
    swprintf(maps_message,128,L"Stain texture maps: %u gloss atlases and %u normal atlases.",stain_textures.gloss_maps,stain_textures.normal_maps);
    log_message(maps_message);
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
