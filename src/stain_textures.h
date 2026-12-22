#ifndef STAIN_TEXTURES_H
#define STAIN_TEXTURES_H
#include <stdint.h>
#include <wchar.h>

#define STAIN_RESOLUTION 512
#define BLOOD_STAIN_COUNT 7
#define EXTRA_STAIN_COUNT 3
#define STAIN_LAYER_MAX (BLOOD_STAIN_COUNT + EXTRA_STAIN_COUNT)

typedef struct {
    uint8_t *pixels;
    unsigned count;
    unsigned gloss_maps, normal_maps;
} StainTextures;

/* Four packed channels: coverage, gloss, tangent-space normal X and Y. */
int stain_textures_load(const wchar_t *path, StainTextures *textures);
#endif
