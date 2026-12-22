#ifndef SURFACE_MATH_H
#define SURFACE_MATH_H

#include "surface_decals.h"
#include <math.h>

static inline Vec3 sub(Vec3 a,Vec3 b) {
    return (Vec3){a.x-b.x,a.y-b.y,a.z-b.z};
}
static inline float length(Vec3 v) {
    return sqrtf(v.x*v.x+v.y*v.y+v.z*v.z);
}
static inline int valid(Vec3 v) {
    return isfinite(v.x)&&isfinite(v.y)&&isfinite(v.z)&&
        fabsf(v.x)<1e7f&&fabsf(v.y)<1e7f&&fabsf(v.z)<1e7f;
}
static inline uint32_t hash(uint32_t v) {
    v^=v>>16;v*=0x7feb352du;v^=v>>15;v*=0x846ca68bu;return v^(v>>16);
}
/* Both collision queries and wound attachment use the native rigid 3x4
   transformation; keeping its validation in one place prevents drift. */
static inline int valid_transform(const float *m) {
    for(unsigned i=0;i<12;++i)if(!isfinite(m[i]))return 0;
    for(unsigned i=0;i<9;i+=3) {
        float n=length((Vec3){m[i],m[i+1],m[i+2]});
        if(n<0.8f||n>1.2f)return 0;
    }
    return 1;
}
static inline Vec3 local_point(const float m[12],Vec3 p) {
    Vec3 d=sub(p,(Vec3){m[9],m[10],m[11]});
    return (Vec3){d.x*m[0]+d.y*m[1]+d.z*m[2],
                  d.x*m[3]+d.y*m[4]+d.z*m[5],
                  d.x*m[6]+d.y*m[7]+d.z*m[8]};
}
static inline Vec3 world_point(const float m[12],Vec3 p) {
    return (Vec3){p.x*m[0]+p.y*m[3]+p.z*m[6]+m[9],
                  p.x*m[1]+p.y*m[4]+p.z*m[7]+m[10],
                  p.x*m[2]+p.y*m[5]+p.z*m[8]+m[11]};
}

#endif
