#ifndef SURFACE_DECALS_H
#define SURFACE_DECALS_H
#include <stdint.h>
#include <stddef.h>

typedef struct { float x,y,z; } Vec3;
typedef struct { uint32_t low,high,signature; } SurfaceKey;
typedef struct { SurfaceKey key; Vec3 position,normal; int moving; } SurfaceHit;
/* Scratch cache valid only for one synchronous native physics callback. */
typedef struct {
    const void *zone;
    int x0,x1,z0,z1;
    unsigned count;
    void *nodes[256];
    uint8_t moving[256];
} SurfaceCellCache;
typedef struct { unsigned count; SurfaceCellCache cells[4]; } SurfaceSweepBatch;
typedef struct {
    float cosine,sine,intensity;
    uint32_t layer;
    float inverse_u,inverse_v,blend_weight;
    uint32_t blend_layer;
} DecalAppearance;
typedef struct {
    SurfaceKey key;
    Vec3 position,normal;
    float radius;
    uint32_t born;
    DecalAppearance appearance;
} SurfaceDecal;
typedef struct {
    SurfaceDecal *items;
    size_t count,capacity;
    uint32_t time_origin;
} DecalStore;
typedef struct { float x,y,z,w; } GpuVec4;
typedef struct {
    GpuVec4 *data;
    size_t count, capacity;
    unsigned max_chain;
    SurfaceKey *keys;
    size_t key_mask, key_capacity;
} DecalSnapshot;

SurfaceKey surface_key(const void *node);
int surface_key_equal(SurfaceKey a,SurfaceKey b);
int sweep_surfaces(uint8_t *game,Vec3 from,Vec3 to,SurfaceHit *hit);
int sweep_surfaces_batch(uint8_t *game,Vec3 from,Vec3 to,SurfaceHit *hit,SurfaceSweepBatch *batch);
void decal_store_clear(DecalStore *store,uint32_t now);
int decal_store_prune(DecalStore *store,uint32_t now,int limit,int lifetime);
int decal_store_add(DecalStore *store,const SurfaceHit *hit,float radius,uint32_t now,int limit,int lifetime);
int decal_store_add_styled(DecalStore *store,const SurfaceHit *hit,float radius,uint32_t now,
                          int limit,int lifetime,DecalAppearance appearance);
int decal_store_remove(DecalStore *store,SurfaceKey key);
int decal_snapshot_build(const DecalStore *store,DecalSnapshot *snapshot);
void decal_snapshot_free(DecalSnapshot *snapshot);
int decal_snapshot_contains(const DecalSnapshot *snapshot,SurfaceKey key);
#endif
