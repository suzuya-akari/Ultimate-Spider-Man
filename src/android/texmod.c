/* Texmod-compatible texture replacement. See texmod.h.
   Hash:  CRC32 (poly 0xEDB88320, init 0xFFFFFFFF, NO final xor) of bits_per_pixel * w * h / 8 bytes from the start of level 0,
          pitch ignored: what Texmod/uMod compute, so the 0xHASH names in existing packs match.
   .tpf:  the file XORed with 0x3FA43FA4 (dwords; the last len%4 bytes with 0xA4), holding a ZIP whose entries are ZipCrypto
          encrypted with a fixed 42-byte password; texmod.def lists "0xHASH|file" lines. A plain .zip with a texmod.def is the same
          without the XOR and the password. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include "texmod.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_GIF
#define STBI_NO_PSD
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_HDR
#define STBI_NO_TGA
#define STBI_MAX_DIMENSIONS 8192
#include "stb_image.h"

#ifdef TM_HOST
#define tlog printf
#else
extern void vlog(const char* fmt, ...);
#define tlog vlog
#endif

/* ---- hash ---- */
static uint32_t g_crc[8][256];
static void crc_init(void) {
    if (g_crc[0][1]) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ ((c & 1) ? 0xEDB88320u : 0);
        g_crc[0][i] = c;
    }
    for (uint32_t i = 0; i < 256; i++)
        for (int t = 1; t < 8; t++) g_crc[t][i] = (g_crc[t - 1][i] >> 8) ^ g_crc[0][g_crc[t - 1][i] & 0xff];
}
static uint32_t crc_raw(uint32_t crc, const uint8_t* p, size_t n) {  /* slicing-by-8; no init/final xor here */
    while (n && ((uintptr_t)p & 3)) crc = (crc >> 8) ^ g_crc[0][(crc ^ *p++) & 0xff], n--;
    while (n >= 8) {
        uint32_t a, b;
        memcpy(&a, p, 4), memcpy(&b, p + 4, 4);
        a ^= crc;
        crc = g_crc[7][a & 0xff] ^ g_crc[6][(a >> 8) & 0xff] ^ g_crc[5][(a >> 16) & 0xff] ^ g_crc[4][a >> 24] ^
              g_crc[3][b & 0xff] ^ g_crc[2][(b >> 8) & 0xff] ^ g_crc[1][(b >> 16) & 0xff] ^ g_crc[0][b >> 24];
        p += 8, n -= 8;
    }
    while (n--) crc = (crc >> 8) ^ g_crc[0][(crc ^ *p++) & 0xff];
    return crc;
}

/* Texmod's GetBitsFromFormat (uMod_TextureFunction.h) */
static uint32_t bits_of(uint32_t f) {
    switch (f) {
    case 118: return 1;                                                               /* A1 */
    case 27: case 28: case 40: case 41: case 50: case 52: case 85: case 0x7fffffffu: return 8;
    case 70: case 73: case 61: case 60:  case 23: case 24: case 25: case 26: case 29: case 30: case 81:
    case 111: case 51: case 80: case 101: case 0x47424752u: case 0x42475247u: case 0x59565955u: case 0x32595559u: return 16;
    case 62: case 63: case 64: case 67: case 21: case 22: case 31: case 32: case 33: case 34: case 35: case 71: case 75:
    case 77: case 79: case 82: case 83: case 84: case 102: case 112: case 114: return 32;
    case 20: return 24;
    case 36: case 110: case 113: case 115: return 64;
    case 116: return 128;
    case 0x32545844u: case 0x33545844u: case 0x34545844u: case 0x35545844u: return 8;  /* DXT2-5 */
    default: return 4;                                                                  /* DXT1 and unknown compressed */
    }
}
uint32_t texmod_hash(const void* bits, uint32_t fmt, uint32_t w, uint32_t h, uint32_t avail) {
    crc_init();
    uint64_t n = (uint64_t)bits_of(fmt) * w * h / 8;
    if (n > avail) n = avail;
    return crc_raw(0xffffffffu, (const uint8_t*)bits, (size_t)n);
}

/* ---- the index ---- */
typedef struct {
    uint8_t* map;
    size_t len;
    int xored, crypt;
    char name[128];
} Pack;
typedef struct {
    uint32_t hash, order;
    int pack;                  /* -1: a loose file */
    char* path;                /* loose */
    uint32_t lho, csize, usize, crc;
    uint16_t method, flags;
    uint8_t is_dds;
} Entry;

static Pack* g_pack;
static int g_npack, g_cappack;
static Entry* g_ent;
static int g_nent, g_capent;
static int g_ready, g_dump;
static char g_dir[512], g_dumpdir[560];

static const uint8_t TPF_PW[42] = {0x73, 0x2A, 0x63, 0x7D, 0x5F, 0x0A, 0xA6, 0xBD, 0x7D, 0x65, 0x7E, 0x67, 0x61, 0x2A, 0x7F, 0x7F, 0x74, 0x61, 0x67, 0x5B, 0x60,
                                    0x70, 0x45, 0x74, 0x5C, 0x22, 0x74, 0x5D, 0x6E, 0x6A, 0x73, 0x41, 0x77, 0x6E, 0x46, 0x47, 0x77, 0x49, 0x0C, 0x4B, 0x46, 0x6F};

static int ends_with(const char* s, const char* e) {
    size_t a = strlen(s), b = strlen(e);
    return a >= b && !strcasecmp(s + a - b, e);
}
static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* copy n bytes at absolute offset off of the pack, undoing the TPF XOR */
static void pk_read(const Pack* p, size_t off, size_t n, uint8_t* dst) {
    memcpy(dst, p->map + off, n);
    if (!p->xored) return;
    size_t whole = p->len & ~(size_t)3;
    for (size_t i = 0; i < n; i++) {
        size_t a = off + i;
        dst[i] ^= a < whole ? ((a & 1) ? 0x3F : 0xA4) : 0xA4;
    }
}
static void add_entry(Entry e) {
    if (g_nent == g_capent) g_ent = realloc(g_ent, (g_capent = g_capent ? g_capent * 2 : 1024) * sizeof *g_ent);
    e.order = (uint32_t)g_nent;
    g_ent[g_nent++] = e;
}
static int cmp_ent(const void* a, const void* b) {
    const Entry *x = a, *y = b;
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

typedef struct { char* name; uint32_t lho, csize, usize, crc; uint16_t method, flags; } ZEnt;

/* read the zip's central directory (the pack's bytes already readable through pk_read) */
static int zip_dir(const Pack* p, ZEnt** out, int* nout) {
    if (p->len < 22) return -1;
    size_t scan = p->len < 22 + 65535 ? p->len : 22 + 65535, eocd = 0;
    uint8_t* tail = malloc(scan);
    pk_read(p, p->len - scan, scan, tail);
    int found = 0;
    for (size_t i = scan - 22 + 1; i-- > 0;)
        if (rd32(tail + i) == 0x06054b50u) { eocd = p->len - scan + i; found = 1; break; }
    if (!found) { free(tail); return -1; }
    const uint8_t* e = tail + (eocd - (p->len - scan));
    uint32_t n = rd16(e + 10), cdsize = rd32(e + 12), cdoff = rd32(e + 16);
    free(tail);
    if ((uint64_t)cdoff + cdsize > p->len) return -1;
    uint8_t* cd = malloc(cdsize ? cdsize : 1);
    pk_read(p, cdoff, cdsize, cd);
    ZEnt* z = calloc(n ? n : 1, sizeof *z);
    uint32_t pos = 0, k = 0;
    while (k < n && pos + 46 <= cdsize && rd32(cd + pos) == 0x02014b50u) {
        uint16_t nl = rd16(cd + pos + 28), el = rd16(cd + pos + 30), cl = rd16(cd + pos + 32);
        if (pos + 46 + nl > cdsize) break;
        z[k].flags = rd16(cd + pos + 8), z[k].method = rd16(cd + pos + 10), z[k].crc = rd32(cd + pos + 16);
        z[k].csize = rd32(cd + pos + 20), z[k].usize = rd32(cd + pos + 24), z[k].lho = rd32(cd + pos + 42);
        z[k].name = malloc(nl + 1);
        memcpy(z[k].name, cd + pos + 46, nl), z[k].name[nl] = 0;
        for (char* c = z[k].name; *c; c++) if (*c == '\\') *c = '/';
        pos += 46 + nl + el + cl, k++;
    }
    free(cd);
    *out = z, *nout = (int)k;
    return 0;
}

/* ZipCrypto */
typedef struct { uint32_t k[3]; } ZKeys;
static void zk_upd(ZKeys* z, uint8_t c) {
    z->k[0] = (z->k[0] >> 8) ^ g_crc[0][(z->k[0] ^ c) & 0xff];
    z->k[1] = (z->k[1] + (z->k[0] & 0xff)) * 134775813u + 1;
    z->k[2] = (z->k[2] >> 8) ^ g_crc[0][(z->k[2] ^ (z->k[1] >> 24)) & 0xff];
}
static void zk_init(ZKeys* z, const uint8_t* pw, size_t n) {
    z->k[0] = 305419896u, z->k[1] = 591751049u, z->k[2] = 878082192u;
    for (size_t i = 0; i < n; i++) zk_upd(z, pw[i]);
}
static void zk_decrypt(ZKeys* z, uint8_t* d, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t t = z->k[2] | 2;
        d[i] ^= (uint8_t)((t * (t ^ 1)) >> 8);
        zk_upd(z, d[i]);
    }
}

extern int stbi_zlib_decode_noheader_buffer(char* obuffer, int olen, const char* ibuffer, int ilen);

/* the (decrypted, inflated) bytes of a zip entry; caller frees */
static uint8_t* zip_extract(const Pack* p, const Entry* e, size_t* outn) {
    uint8_t lh[30];
    if ((uint64_t)e->lho + 30 > p->len) return NULL;
    pk_read(p, e->lho, 30, lh);
    if (rd32(lh) != 0x04034b50u) return NULL;
    uint64_t off = (uint64_t)e->lho + 30 + rd16(lh + 26) + rd16(lh + 28);
    uint64_t csize = e->csize;
    if (off + csize > p->len) return NULL;
    uint8_t* c = malloc(csize ? csize : 1);
    pk_read(p, (size_t)off, (size_t)csize, c);
    uint8_t* body = c;
    size_t bn = (size_t)csize;
    if (e->flags & 1) {
        if (!p->crypt || bn < 12) { free(c); return NULL; }
        ZKeys z;
        zk_init(&z, TPF_PW, sizeof TPF_PW);
        zk_decrypt(&z, c, bn);
        body += 12, bn -= 12;
    }
    uint8_t* out = NULL;
    if (e->method == 0) {
        out = malloc(bn ? bn : 1);
        memcpy(out, body, bn);
        *outn = bn;
    } else if (e->method == 8) {
        out = malloc(e->usize ? e->usize : 1);
        int n = stbi_zlib_decode_noheader_buffer((char*)out, (int)e->usize, (const char*)body, (int)bn);
        if (n < 0 || (uint32_t)n != e->usize) { free(out), out = NULL; }
        else *outn = (size_t)n;
    }
    free(c);
    if (out && e->usize && (e->flags & 1 || 1)) {  /* integrity: also catches a wrong password */
        uint32_t crc = ~crc_raw(0xffffffffu, out, *outn);
        if (crc != e->crc) { free(out), out = NULL; }
    }
    return out;
}

static int open_pack(const char* path, const char* name) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || st.st_size < 22) { close(fd); return -1; }
    void* m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return -1;
    if (g_npack == g_cappack) g_pack = realloc(g_pack, (g_cappack = g_cappack ? g_cappack * 2 : 8) * sizeof *g_pack);
    Pack* p = &g_pack[g_npack];
    memset(p, 0, sizeof *p);
    p->map = m, p->len = (size_t)st.st_size;
    p->xored = p->crypt = ends_with(name, ".tpf");
    snprintf(p->name, sizeof p->name, "%s", name);
    ZEnt* z = NULL;
    int nz = 0;
    if (zip_dir(p, &z, &nz)) { munmap(m, p->len); tlog("texmod: %s: not a readable pack\n", name); return -1; }
    int pi = g_npack++, def = -1;
    for (int i = 0; i < nz; i++) if (!strcasecmp(z[i].name, "texmod.def")) def = i;
    int added = 0;
    if (def >= 0) {
        Entry d = {.pack = pi, .lho = z[def].lho, .csize = z[def].csize, .usize = z[def].usize, .crc = z[def].crc, .method = z[def].method, .flags = z[def].flags};
        size_t n = 0;
        uint8_t* txt = zip_extract(p, &d, &n);
        if (!txt) tlog("texmod: %s: texmod.def unreadable\n", name);
        else {
            char* s = malloc(n + 1);
            memcpy(s, txt, n), s[n] = 0, free(txt);
            for (char* line = strtok(s, "\n"); line; line = strtok(NULL, "\n")) {
                char* bar = strchr(line, '|');
                if (!bar) continue;
                *bar = 0;
                char* end;
                unsigned long h = strtoul(line, &end, 16);
                if (end == line) continue;
                char* f = bar + 1;
                size_t fl = strlen(f);
                while (fl && (f[fl - 1] == '\r' || f[fl - 1] == ' ')) f[--fl] = 0;
                while (*f == '/' || *f == '\\' || (f[0] == '.' && (f[1] == '/' || f[1] == '\\'))) f += (*f == '.') ? 2 : 1;
                char fn[256];
                snprintf(fn, sizeof fn, "%s", f);
                for (char* c = fn; *c; c++) if (*c == '\\') *c = '/';
                for (int i = 0; i < nz; i++)
                    if (!strcasecmp(z[i].name, fn)) {
                        Entry e = {.hash = (uint32_t)h, .pack = pi, .lho = z[i].lho, .csize = z[i].csize, .usize = z[i].usize, .crc = z[i].crc,
                                   .method = z[i].method, .flags = z[i].flags, .is_dds = (uint8_t)ends_with(fn, ".dds")};
                        add_entry(e), added++;
                        break;
                    }
            }
            free(s);
        }
    }
    for (int i = 0; i < nz; i++) free(z[i].name);
    free(z);
    tlog("texmod: %s: %d texture(s)\n", name, added);
    return 0;
}

/* a loose file named *_0xHASH.ext (what the dump writes) */
static int hash_from_name(const char* base, uint32_t* h) {
    const char* dot = strrchr(base, '.');
    size_t n = dot ? (size_t)(dot - base) : strlen(base);
    size_t i = n;
    while (i > 0 && isxdigit((unsigned char)base[i - 1])) i--;
    size_t digits = n - i;
    if (!digits || digits > 8 || i < 2 || (base[i - 1] != 'x' && base[i - 1] != 'X') || base[i - 2] != '0') return 0;
    *h = (uint32_t)strtoul(base + i, NULL, 16);
    return 1;
}
static int cmp_str(const void* a, const void* b) { return strcasecmp(*(char* const*)a, *(char* const*)b); }
static void scan_dir(const char* dir, int depth, int packs) {
    DIR* d = opendir(dir);
    if (!d) return;
    char** names = NULL;
    int n = 0, cap = 0;
    for (struct dirent* e; (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        if (n == cap) names = realloc(names, (cap = cap ? cap * 2 : 64) * sizeof *names);
        names[n++] = strdup(e->d_name);
    }
    closedir(d);
    qsort(names, n, sizeof *names, cmp_str);
    for (int i = 0; i < n; i++) {
        char path[1024];
        snprintf(path, sizeof path, "%s%s", dir, names[i]);
        struct stat st;
        if (stat(path, &st)) { free(names[i]); continue; }
        if (S_ISDIR(st.st_mode)) {
            if (depth < 3 && strcasecmp(names[i], "dump")) {
                strcat(path, "/");
                scan_dir(path, depth + 1, packs);
            }
        } else if (packs && (ends_with(names[i], ".tpf") || ends_with(names[i], ".zip"))) {
            open_pack(path, names[i]);
        } else if (!packs) {
            uint32_t h;
            int dds = ends_with(names[i], ".dds");
            if ((dds || ends_with(names[i], ".png") || ends_with(names[i], ".jpg") || ends_with(names[i], ".jpeg") || ends_with(names[i], ".bmp")) &&
                hash_from_name(names[i], &h)) {
                Entry e = {.hash = h, .pack = -1, .path = strdup(path), .is_dds = (uint8_t)dds};
                add_entry(e);
            }
        }
        free(names[i]);
    }
    free(names);
}

void texmod_init(const char* dir, const char* dump_flag) {
    if (g_ready) return;
    g_ready = 1;
    crc_init();
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    snprintf(g_dumpdir, sizeof g_dumpdir, "%sdump/", dir);
    scan_dir(g_dir, 0, 1);   /* packs first, so a loose file (added later) wins on the same hash */
    scan_dir(g_dir, 0, 0);
    qsort(g_ent, g_nent, sizeof *g_ent, cmp_ent);
    int w = 0;
    for (int i = 0; i < g_nent; i++)  /* same hash: the last added wins */
        if (i + 1 < g_nent && g_ent[i + 1].hash == g_ent[i].hash) free(g_ent[i].path);
        else g_ent[w++] = g_ent[i];
    g_nent = w;
    if (dump_flag && access(dump_flag, F_OK) == 0) {
        g_dump = 1;
        mkdir(g_dir, 0777), mkdir(g_dumpdir, 0777);
    }
    tlog("texmod: %d replacement texture(s) from %d pack(s)%s\n", g_nent, g_npack, g_dump ? ", dumping new textures" : "");
}
int texmod_active(void) { return g_nent > 0 || g_dump; }
int texmod_dumping(void) { return g_dump; }
int texmod_find(uint32_t hash) {
    int lo = 0, hi = g_nent - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (g_ent[m].hash == hash) return m;
        if (g_ent[m].hash < hash) lo = m + 1; else hi = m - 1;
    }
    return -1;
}

/* ---- decoding ---- */
static size_t lvl_bytes(int kind, uint32_t w, uint32_t h) {
    if (kind == TM_RGBA8) return (size_t)w * h * 4;
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    return (size_t)(bw ? bw : 1) * (bh ? bh : 1) * (kind == TM_DXT1 ? 8 : 16);
}
static uint32_t lv(uint32_t v, uint32_t l) { v >>= l; return v ? v : 1; }

static TmTex* from_dds(uint8_t* f, size_t n) {  /* takes f (frees it unless it becomes the block) */
    if (n < 128 || memcmp(f, "DDS ", 4) || rd32(f + 4) != 124) { free(f); return NULL; }
    uint32_t flags = rd32(f + 8), h = rd32(f + 12), w = rd32(f + 16), mips = rd32(f + 28);
    uint32_t pff = rd32(f + 80), fcc = rd32(f + 84), bpp = rd32(f + 88);
    uint32_t rm = rd32(f + 92), gm = rd32(f + 96), bm = rd32(f + 100), am = rd32(f + 104);
    size_t off = 128;
    int kind = 0;
    if (!(flags & 0x20000) || !mips) mips = 1;
    if (mips > 16) mips = 16;
    if (!w || !h || w > 8192 || h > 8192) { free(f); return NULL; }
    if (pff & 4) {
        if (fcc == 0x31545844u) kind = TM_DXT1;
        else if (fcc == 0x32545844u || fcc == 0x33545844u) kind = TM_DXT3;
        else if (fcc == 0x34545844u || fcc == 0x35545844u) kind = TM_DXT5;
        else if (fcc == 0x30315844u && n >= 148) {  /* DX10 header */
            uint32_t dxgi = rd32(f + 128);
            off = 148;
            if (dxgi == 71 || dxgi == 72) kind = TM_DXT1;
            else if (dxgi == 74 || dxgi == 75) kind = TM_DXT3;
            else if (dxgi == 77 || dxgi == 78) kind = TM_DXT5;
            else if (dxgi == 28 || dxgi == 29) { kind = TM_RGBA8, bpp = 32, rm = 0xff, gm = 0xff00, bm = 0xff0000, am = 0xff000000u, pff |= 0x41; }
            else if (dxgi == 87 || dxgi == 91) { kind = TM_RGBA8, bpp = 32, rm = 0xff0000, gm = 0xff00, bm = 0xff, am = 0xff000000u, pff |= 0x41; }
        }
    } else if ((pff & 0x40) && (bpp == 32 || bpp == 24)) kind = TM_RGBA8;
    if (!kind) { tlog("texmod: unsupported DDS format\n"); free(f); return NULL; }
    TmTex* t = calloc(1, sizeof *t);
    t->kind = kind, t->w = w, t->h = h;
    size_t pos = off;
    if (kind != TM_RGBA8) {
        for (uint32_t l = 0; l < mips; l++) {
            size_t sz = lvl_bytes(kind, lv(w, l), lv(h, l));
            if (pos + sz > n) break;
            t->size[l] = (uint32_t)sz, t->data[l] = f + pos, pos += sz, t->levels++;
        }
        if (!t->levels) { free(t), free(f); return NULL; }
        t->block = f;
        return t;
    }
    /* uncompressed: to RGBA8 by the masks (8-bit channels) */
    uint32_t bytes = bpp / 8, sh[4];
    const uint32_t masks[4] = {rm, gm, bm, (pff & 1) ? am : 0};
    for (int c = 0; c < 4; c++) {
        sh[c] = 99;
        for (uint32_t s = 0; s < 32; s += 8) if (masks[c] == (0xffu << s)) sh[c] = s;
        if (masks[c] && sh[c] == 99) { tlog("texmod: DDS channel masks not 8-bit\n"); free(t), free(f); return NULL; }
    }
    size_t total = 0;
    uint32_t cnt = 0;
    for (uint32_t l = 0; l < mips; l++) {
        size_t src = (size_t)lv(w, l) * lv(h, l) * bytes;
        if (pos + src > n) break;
        pos += src, total += (size_t)lv(w, l) * lv(h, l) * 4, cnt++;
    }
    if (!cnt) { free(t), free(f); return NULL; }
    uint8_t* blk = malloc(total);
    size_t dp = 0;
    pos = off;
    for (uint32_t l = 0; l < cnt; l++) {
        size_t px = (size_t)lv(w, l) * lv(h, l);
        t->data[l] = blk + dp, t->size[l] = (uint32_t)(px * 4);
        for (size_t i = 0; i < px; i++, pos += bytes) {
            uint32_t v = f[pos] | (bytes > 1 ? f[pos + 1] << 8 : 0) | (bytes > 2 ? f[pos + 2] << 16 : 0) | (bytes > 3 ? (uint32_t)f[pos + 3] << 24 : 0);
            uint8_t* o = blk + dp + i * 4;
            for (int c = 0; c < 4; c++) o[c] = sh[c] == 99 ? (c == 3 ? 255 : 0) : (uint8_t)(v >> sh[c]);
        }
        dp += px * 4;
    }
    t->levels = cnt, t->block = blk;
    free(f);
    return t;
}
static TmTex* from_image(uint8_t* f, size_t n) {
    int w, h, ch;
    uint8_t* px = stbi_load_from_memory(f, (int)n, &w, &h, &ch, 4);
    free(f);
    if (!px) { tlog("texmod: image decode failed: %s\n", stbi_failure_reason()); return NULL; }
    TmTex* t = calloc(1, sizeof *t);
    t->kind = TM_RGBA8, t->w = (uint32_t)w, t->h = (uint32_t)h, t->levels = 1;
    t->size[0] = (uint32_t)((size_t)w * h * 4), t->data[0] = px, t->block = px;
    return t;
}
TmTex* texmod_load(int idx) {
    if (idx < 0 || idx >= g_nent) return NULL;
    const Entry* e = &g_ent[idx];
    uint8_t* buf = NULL;
    size_t n = 0;
    if (e->pack < 0) {
        FILE* fp = fopen(e->path, "rb");
        if (!fp) return NULL;
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (sz > 0) { buf = malloc((size_t)sz); n = fread(buf, 1, (size_t)sz, fp); }
        fclose(fp);
        if (!buf || !n) { free(buf); return NULL; }
    } else {
        buf = zip_extract(&g_pack[e->pack], e, &n);
        if (!buf) { tlog("texmod: %s: entry for 0x%08X unreadable\n", g_pack[e->pack].name, e->hash); return NULL; }
    }
    return (e->is_dds || (n > 4 && !memcmp(buf, "DDS ", 4))) ? from_dds(buf, n) : from_image(buf, n);
}
void texmod_free(TmTex* t) {
    if (!t) return;
    if (t->block) {
        /* stb allocations are malloc'd, as are ours */
        free(t->block);
    }
    free(t);
}

/* ---- dump: new textures as <dir>dump/USM_0xHASH.dds (level 0), for editing and putting back in texmod/ ---- */
static void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }
void texmod_dump(uint32_t hash, uint32_t fmt, uint32_t w, uint32_t h, const void* bits, uint32_t avail) {
    if (!g_dump) return;
    char path[700];
    snprintf(path, sizeof path, "%sUSM_0x%08X.dds", g_dumpdir, hash);
    if (access(path, F_OK) == 0) return;
    uint8_t hd[128] = {0};
    memcpy(hd, "DDS ", 4);
    wr32(hd + 4, 124), wr32(hd + 12, h), wr32(hd + 16, w), wr32(hd + 76, 32), wr32(hd + 108, 0x1000);
    size_t sz;
    switch (fmt) {
    case 0x31545844u: case 0x33545844u: case 0x35545844u: case 0x32545844u: case 0x34545844u:
        sz = (size_t)((w + 3) / 4) * ((h + 3) / 4) * (fmt == 0x31545844u ? 8 : 16);
        wr32(hd + 8, 0x81007), wr32(hd + 20, (uint32_t)sz), wr32(hd + 80, 4), wr32(hd + 84, fmt);
        break;
    case 21: case 22:
        sz = (size_t)w * h * 4;
        wr32(hd + 8, 0x81007), wr32(hd + 20, w * 4), wr32(hd + 80, fmt == 21 ? 0x41 : 0x40), wr32(hd + 88, 32);
        wr32(hd + 92, 0xff0000), wr32(hd + 96, 0xff00), wr32(hd + 100, 0xff), wr32(hd + 104, fmt == 21 ? 0xff000000u : 0);
        break;
    case 23:
        sz = (size_t)w * h * 2;
        wr32(hd + 8, 0x81007), wr32(hd + 20, w * 2), wr32(hd + 80, 0x40), wr32(hd + 88, 16);
        wr32(hd + 92, 0xf800), wr32(hd + 96, 0x7e0), wr32(hd + 100, 0x1f);
        break;
    default: return;  /* other formats: not dumped */
    }
    if (sz > avail) return;
    FILE* fp = fopen(path, "wb");
    if (!fp) return;
    fwrite(hd, 1, 128, fp), fwrite(bits, 1, sz, fp), fclose(fp);
}
