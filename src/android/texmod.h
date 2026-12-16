/* Texmod-compatible texture replacement: .tpf packs (and plain .zip with a texmod.def), loose _0xHASH.dds/.png files.
   Matches textures by Texmod's hash (CRC32 of the level-0 bytes), so existing Texmod/uMod packs apply unchanged. */
#pragma once
#include <stdint.h>

enum { TM_RGBA8 = 1, TM_DXT1, TM_DXT3, TM_DXT5 };

typedef struct {
    uint32_t kind, w, h, levels;  /* levels: mip levels present in data[] */
    uint32_t size[16];
    const uint8_t* data[16];
    uint8_t* block;               /* owns the memory data[] points into */
} TmTex;

void texmod_init(const char* dir, const char* dump_flag);  /* dir: ".../texmod/" ; dump_flag: file whose presence turns dumping on */
int texmod_active(void);                                    /* any replacement indexed, or dumping on */
int texmod_dumping(void);
uint32_t texmod_hash(const void* bits, uint32_t d3dfmt, uint32_t w, uint32_t h, uint32_t avail);
int texmod_find(uint32_t hash);                             /* replacement index, or -1 */
TmTex* texmod_load(int idx);                                /* decodes it (any thread); NULL if it fails */
void texmod_free(TmTex* t);
void texmod_dump(uint32_t hash, uint32_t d3dfmt, uint32_t w, uint32_t h, const void* bits, uint32_t avail);
