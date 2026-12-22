#include "stain_textures.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define ATLAS_SIZE 1024
#define ATLAS_PIXELS (ATLAS_SIZE * ATLAS_SIZE)
#define FORMAT_BC1 0x813b4200u
#define FORMAT_BC3 0x817be608u
#define FORMAT_BC5 0x927b8400u

typedef struct { int x,y,w,h; } Region;
/* Each rectangle is one complete stain. The extra atlas deliberately uses
   just the three irregular red spills, excluding rings, dirt and smears. */
static const Region blood_regions[BLOOD_STAIN_COUNT] = {
    { 12, 12, 514, 254 }, { 528, 10, 492, 338 },
    { 10, 280, 390, 354 }, { 401, 274, 361, 370 },
    { 765, 362, 253, 300 }, { 12, 638, 572, 382 },
    { 585, 670, 433, 350 }
};
static const Region extra_regions[EXTRA_STAIN_COUNT] = {
    { 13, 337, 225, 307 }, { 423, 365, 205, 205 },
    { 14, 666, 220, 210 }
};

static uint32_t u32(const void *p) {
    uint32_t value;
    memcpy(&value,p,sizeof(value));
    return value;
}
static void bc4(const uint8_t *block,uint8_t values[16]) {
    unsigned table[8]={block[0],block[1],0,0,0,0,0,0};
    if(table[0]>table[1]) {
        for(unsigned i=1;i<=6;++i)table[i+1]=((7-i)*table[0]+i*table[1])/7;
    } else {
        for(unsigned i=1;i<=4;++i)table[i+1]=((5-i)*table[0]+i*table[1])/5;
        table[7]=255;
    }
    uint64_t bits=0;
    for(unsigned i=0;i<6;++i)bits|=(uint64_t)block[2+i]<<(i*8);
    for(unsigned i=0;i<16;++i)values[i]=(uint8_t)table[(bits>>(3*i))&7];
}
static void color565(unsigned value,uint8_t rgb[3]) {
    rgb[0]=(uint8_t)((value>>11)*255/31);
    rgb[1]=(uint8_t)(((value>>5)&63)*255/63);
    rgb[2]=(uint8_t)((value&31)*255/31);
}
static void bc_color(const uint8_t *block,int opaque,uint8_t rgba[16][4]) {
    unsigned c0=block[0]|block[1]<<8,c1=block[2]|block[3]<<8;
    uint8_t color[4][4]={{0,0,0,255},{0,0,0,255},{0,0,0,255},{0,0,0,255}};
    color565(c0,color[0]);color565(c1,color[1]);
    for(unsigned i=0;i<3;++i) {
        if(opaque||c0>c1) {
            color[2][i]=(uint8_t)((2*color[0][i]+color[1][i])/3);
            color[3][i]=(uint8_t)((color[0][i]+2*color[1][i])/3);
        } else {
            color[2][i]=(uint8_t)((color[0][i]+color[1][i])/2);
            color[3][3]=0;
        }
    }
    uint32_t bits=u32(block+4);
    for(unsigned i=0;i<16;++i)memcpy(rgba[i],color[(bits>>(i*2))&3],4);
}

/* Read the highest mip only. These three RFI formats correspond to native
   BC3 diffuse, BC1 gloss and two-channel BC5 tangent-space normal maps. */
static uint8_t *read_map(const wchar_t *path,const char *name,uint32_t format,unsigned channels) {
    FILE *file=_wfopen(path,L"rb");
    if(!file)return NULL;
    uint32_t header[2];
    uint8_t entry[32],rfi[32];
    uint8_t *compressed=NULL,*result=NULL;
    if(fread(header,1,sizeof(header),file)!=sizeof(header)||header[0]!=0xAFBF0C01u||
       header[1]%32||header[1]>16*1024*1024)goto done;
    for(uint32_t i=0;i<header[1]/32;++i) {
        if(fread(entry,1,sizeof(entry),file)!=sizeof(entry))break;
        char key[17];
        memcpy(key,entry,16);key[16]=0;
        if(strcmp(key,name))continue;
        unsigned bytes_per_block=format==FORMAT_BC1?8:16;
        size_t bytes=(ATLAS_SIZE/4)*(ATLAS_SIZE/4)*bytes_per_block;
        uint64_t base=8ull+header[1]+u32(entry+16);
        if(u32(entry+20)<32+bytes||_fseeki64(file,base,SEEK_SET)||
           fread(rfi,1,sizeof(rfi),file)!=sizeof(rfi)||u32(rfi)!=0x1D2D3DC6u||
           u32(rfi+4)!=ATLAS_SIZE||u32(rfi+8)!=ATLAS_SIZE||u32(rfi+16)!=format)break;
        compressed=malloc(bytes);
        result=malloc((size_t)ATLAS_PIXELS*channels);
        if(!compressed||!result||fread(compressed,1,bytes,file)!=bytes){free(result);result=NULL;break;}
        for(unsigned by=0;by<ATLAS_SIZE/4;++by)for(unsigned bx=0;bx<ATLAS_SIZE/4;++bx) {
            const uint8_t *b=compressed+(by*(ATLAS_SIZE/4)+bx)*bytes_per_block;
            uint8_t color[16][4],first[16],second[16];
            if(format==FORMAT_BC5){bc4(b,first);bc4(b+8,second);}
            else {
                bc_color(b+(format==FORMAT_BC3?8:0),format==FORMAT_BC3,color);
                if(format==FORMAT_BC3)bc4(b,first);
            }
            for(unsigned p=0;p<16;++p) {
                uint8_t *out=result+((by*4+p/4)*ATLAS_SIZE+bx*4+p%4)*channels;
                if(format==FORMAT_BC5){out[0]=first[p];out[1]=second[p];}
                else if(format==FORMAT_BC1)out[0]=color[p][0];
                else {memcpy(out,color[p],3);out[3]=first[p];}
            }
        }
        break;
    }
done:
    free(compressed);fclose(file);return result;
}

static float sample_channel(const uint8_t *map,unsigned stride,unsigned channel,
                            float x,float y,const Region *region) {
    int ix=(int)x,iy=(int)y;
    int right=region->x+region->w-1,bottom=region->y+region->h-1;
    if(ix<region->x)ix=region->x;
    if(iy<region->y)iy=region->y;
    if(ix>right)ix=right;
    if(iy>bottom)iy=bottom;
    int nx=ix<right?ix+1:ix,ny=iy<bottom?iy+1:iy;
    float fx=x-floorf(x),fy=y-floorf(y);
    float a=map[((size_t)iy*ATLAS_SIZE+ix)*stride+channel];
    float b=map[((size_t)iy*ATLAS_SIZE+nx)*stride+channel];
    float c=map[((size_t)ny*ATLAS_SIZE+ix)*stride+channel];
    float d=map[((size_t)ny*ATLAS_SIZE+nx)*stride+channel];
    return (a+(b-a)*fx)*(1-fy)+(c+(d-c)*fx)*fy;
}
static uint8_t byte(float value) {
    return (uint8_t)(fminf(255.0f,fmaxf(0.0f,value))+0.5f);
}
static void make_layer(uint8_t *destination,const Region *r,const uint8_t *diffuse,
                       const uint8_t *gloss,const uint8_t *normal,int blood,unsigned kind) {
    /* Square storage with neutral padding preserves the individual stain's
       aspect, isolates adjacent atlas entries and keeps every mip independent. */
    float side=(float)(r->w>r->h?r->w:r->h);
    float scale=(STAIN_RESOLUTION-24.0f)/side;
    float left=(STAIN_RESOLUTION-r->w*scale)*0.5f;
    float top=(STAIN_RESOLUTION-r->h*scale)*0.5f;
    for(unsigned y=0;y<STAIN_RESOLUTION;++y)for(unsigned x=0;x<STAIN_RESOLUTION;++x) {
        uint8_t *out=destination+(y*STAIN_RESOLUTION+x)*4;
        out[0]=out[1]=0;out[2]=out[3]=128;
        float u=(x+0.5f-left)/scale,v=(y+0.5f-top)/scale;
        if(u<0||v<0||u>=r->w||v>=r->h)continue;
        float sx=r->x+u,sy=r->y+v;
        float edge=fminf(fminf(u,r->w-u),fminf(v,r->h-v));
        /* Separate the adjacent top-right smear from the central spray. */
        if(blood&&kind==1&&sy>265)edge=fminf(edge,sx-(655.0f+(sy-265.0f)*1.4f));
        if(blood&&kind==3&&sy<350)edge=fminf(edge,655.0f+(sy-265.0f)*1.4f-sx);
        if(edge<=0)continue;
        float fade=fminf(edge/8.0f,1.0f);
        float mask=sample_channel(diffuse,4,3,sx,sy,r)*fade;
        if(blood)mask*=0.78f+0.22f*sample_channel(diffuse,4,0,sx,sy,r)/255.0f;
        out[0]=byte(mask);
        float coverage=mask/255.0f;
        if(coverage<=0)continue;
        out[1]=byte((gloss?sample_channel(gloss,1,0,sx,sy,r):128.0f)*coverage);
        if(normal) {
            out[2]=byte(128+(sample_channel(normal,2,0,sx,sy,r)-128)*coverage);
            out[3]=byte(128+(sample_channel(normal,2,1,sx,sy,r)-128)*coverage);
        }
    }
}

static int load_atlas(const wchar_t *path,const char *prefix,const Region *regions,unsigned count,
                      int blood,StainTextures *textures) {
    char name[32];
    snprintf(name,sizeof(name),"%sd",prefix);
    uint8_t *diffuse=read_map(path,name,FORMAT_BC3,4);
    if(!diffuse)return 0;
    snprintf(name,sizeof(name),"%sg",prefix);
    uint8_t *gloss=read_map(path,name,FORMAT_BC1,1);
    snprintf(name,sizeof(name),"%sn",prefix);
    uint8_t *normal=read_map(path,name,FORMAT_BC5,2);
    textures->gloss_maps+=gloss!=NULL;
    textures->normal_maps+=normal!=NULL;
    for(unsigned i=0;i<count;++i) {
        make_layer(textures->pixels+(size_t)textures->count*STAIN_RESOLUTION*STAIN_RESOLUTION*4,
                   regions+i,diffuse,gloss,normal,blood,i);
        ++textures->count;
    }
    free(diffuse);free(gloss);free(normal);return 1;
}
int stain_textures_load(const wchar_t *path,StainTextures *textures) {
    StainTextures loaded={0};
    loaded.pixels=malloc((size_t)STAIN_LAYER_MAX*STAIN_RESOLUTION*STAIN_RESOLUTION*4);
    if(!loaded.pixels)return 0;
    if(!load_atlas(path,"blooddcl11",blood_regions,BLOOD_STAIN_COUNT,1,&loaded)){
        free(loaded.pixels);return 0;
    }
    load_atlas(path,"stainset01",extra_regions,EXTRA_STAIN_COUNT,0,&loaded);
    free(textures->pixels);*textures=loaded;return 1;
}
