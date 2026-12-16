/* The guest heap for Android.

   A guest pointer is a 32-bit offset from rc_guest, so everything the translated code can see must sit in one
   range of at most 2 GB. Bionic's malloc gives no such guarantee (blocks land anywhere in the 48-bit address space),
   so this reserves one range up front (lazily committed: untouched pages cost nothing) and manages it with a small
   boundary-tag allocator: segregated free lists, coalescing on free, a "top" chunk at the end. Thread safe (one lock).

   Blocks that do not belong to the arena (strdup'd by libc before this was set up, FILE* internals, ...) are passed
   to the C library by usm_free / usm_realloc / usm_usable_size, so mixing is harmless. */
#ifdef __ANDROID__
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <pthread.h>
#include <sys/mman.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>

/* this file talks to the real libc */
#undef malloc
#undef calloc
#undef realloc
#undef free
#undef memalign
#undef malloc_usable_size
#undef strdup
#include "android_heap.h"

typedef struct Chunk Chunk;
struct Chunk {
    size_t prev_size;  /* the size of the chunk before this one, valid only while that chunk is free */
    size_t size;       /* this chunk's size (a multiple of 16) | INUSE | PINUSE */
    Chunk* fd;         /* free chunks only: the list links overlay the user data */
    Chunk* bk;
};
#define INUSE 1u
#define PINUSE 2u
#define FLAGS 15u
#define CSIZE(c) ((c)->size & ~(size_t)FLAGS)
#define HDR 16u
#define MINCHUNK 32u
#define TO_USER(c) ((void*)((uint8_t*)(c) + HDR))
#define FROM_USER(p) ((Chunk*)((uint8_t*)(p) - HDR))
#define NEXT(c) ((Chunk*)((uint8_t*)(c) + CSIZE(c)))
#define PREV(c) ((Chunk*)((uint8_t*)(c) - (c)->prev_size))

#define NSMALL 64                  /* exact-size bins: 32, 48, ... 32 + 16 * 63 = 1040 */
#define NLARGE 40                  /* then one bin per power of two */
#define NBINS (NSMALL + NLARGE)

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t* g_base;
static size_t g_size;
static Chunk* g_top;               /* the unused tail of the arena, always free (not on a list) */
static Chunk g_bins[NBINS];        /* list heads (circular) */
static size_t g_used;              /* bytes in allocated chunks */

static int bin_of(size_t sz) {
    if (sz < MINCHUNK + 16 * NSMALL) return (int)((sz - MINCHUNK) / 16);
    int l = 63 - __builtin_clzll((unsigned long long)sz);  /* floor(log2) */
    int i = NSMALL + (l - 10);  /* sz >= 1056 -> l >= 10 */
    return i >= NBINS ? NBINS - 1 : i;
}
static void list_insert(Chunk* c) {
    Chunk* h = &g_bins[bin_of(CSIZE(c))];
    c->fd = h->fd, c->bk = h;
    h->fd->bk = c, h->fd = c;
}
static void list_remove(Chunk* c) { c->bk->fd = c->fd, c->fd->bk = c->bk; }
/* a free chunk: header size, the next chunk's PINUSE cleared and its prev_size set */
static void set_free(Chunk* c, size_t sz, unsigned pinuse) {
    c->size = sz | pinuse;
    Chunk* n = (Chunk*)((uint8_t*)c + sz);
    n->prev_size = sz;
    n->size &= ~(size_t)PINUSE;
}

int usm_heap_init(size_t want, void** base_out) {
    pthread_mutex_lock(&g_lock);
    if (g_base) { if (base_out) *base_out = g_base; pthread_mutex_unlock(&g_lock); return 1; }
    size_t sz = want;
    void* m = MAP_FAILED;
    while (sz >= (64u << 20)) {
        m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (m != MAP_FAILED) break;
        sz = (sz / 4) * 3 & ~(size_t)0xfffff;  /* try three quarters of that */
    }
    if (m == MAP_FAILED) { pthread_mutex_unlock(&g_lock); return 0; }
    g_base = m, g_size = sz & ~(size_t)15;
    for (int i = 0; i < NBINS; i++) g_bins[i].fd = g_bins[i].bk = &g_bins[i];
    /* the arena is one big free "top"; a sentinel in-use word after it would stop coalescing, so top is never
       listed and the end is tracked by size */
    g_top = (Chunk*)g_base;
    g_top->prev_size = 0;
    g_top->size = (g_size - HDR) | PINUSE;  /* leave 16 bytes so NEXT(top) is a valid address: the sentinel */
    Chunk* sent = NEXT(g_top);
    sent->size = INUSE | PINUSE;
    sent->prev_size = 0;
    if (base_out) *base_out = g_base;
    pthread_mutex_unlock(&g_lock);
    return 1;
}

int usm_heap_contains(const void* p) {
    return g_base && (const uint8_t*)p >= g_base && (const uint8_t*)p < g_base + g_size;
}
size_t usm_heap_size(void) { return g_size; }
size_t usm_heap_used(void) { return g_used; }
size_t usm_heap_top_free(void) { return g_top ? CSIZE(g_top) : 0; }

static size_t need_of(size_t n) {
    size_t sz = (n + 8 + 15) & ~(size_t)15;
    return sz < MINCHUNK ? MINCHUNK : sz;
}

/* c is a chunk taken off its list (or carved from top), PINUSE bit already right: give back the tail if it is big
   enough to be a chunk, mark in use */
static void take(Chunk* c, size_t need) {
    size_t sz = CSIZE(c);
    unsigned pin = (unsigned)(c->size & PINUSE);
    if (sz - need >= MINCHUNK) {
        Chunk* r = (Chunk*)((uint8_t*)c + need);
        c->size = need | INUSE | pin;
        size_t rsz = sz - need;
        r->size = rsz | PINUSE;                 /* its predecessor, c, is in use */
        Chunk* n = (Chunk*)((uint8_t*)r + rsz);
        n->prev_size = rsz;
        n->size &= ~(size_t)PINUSE;
        list_insert(r);
    } else {
        c->size = sz | INUSE | pin;
        Chunk* n = (Chunk*)((uint8_t*)c + sz);
        n->size |= PINUSE;
    }
    g_used += CSIZE(c);
}

static void free_locked(void* p);

static void* alloc_locked(size_t n) {
    if (n > g_size) return NULL;
    size_t need = need_of(n);
    for (int b = bin_of(need); b < NBINS; b++) {
        Chunk* h = &g_bins[b];
        Chunk* best = NULL;
        for (Chunk* c = h->fd; c != h; c = c->fd) {
            size_t s = CSIZE(c);
            if (s < need) continue;
            if (!best || s < CSIZE(best)) best = c;
            if (s == need || b < NSMALL) break;  /* exact bins hold one size: the first fits */
        }
        if (best) {
            list_remove(best);
            take(best, need);
            return TO_USER(best);
        }
    }
    /* carve from top; top always keeps at least MINCHUNK bytes */
    size_t ts = CSIZE(g_top);
    if (ts >= need + MINCHUNK) {
        Chunk* c = g_top;
        unsigned pin = (unsigned)(c->size & PINUSE);
        c->size = need | INUSE | pin;
        g_top = (Chunk*)((uint8_t*)c + need);
        g_top->size = (ts - need) | PINUSE;
        g_used += need;
        return TO_USER(c);
    }
    return NULL;
}

/* c is in use: if more than `need` bytes, release the tail as a free chunk (g_used ends up counting only `need`) */
static void trim_inuse(Chunk* c, size_t need) {
    size_t total = CSIZE(c);
    if (total < need + MINCHUNK) return;
    size_t tail = total - need;
    c->size = need | (c->size & FLAGS);
    Chunk* r = (Chunk*)((uint8_t*)c + need);
    r->size = tail | INUSE | PINUSE;  /* briefly "allocated", so free_locked can release and merge it */
    free_locked(TO_USER(r));          /* subtracts tail from g_used */
}

static void free_locked(void* p) {
    Chunk* c = FROM_USER(p);
    size_t sz = CSIZE(c);
    g_used -= sz;
    unsigned pin = (unsigned)(c->size & PINUSE);
    if (!pin) {  /* merge backwards */
        Chunk* pc = PREV(c);
        list_remove(pc);
        sz += CSIZE(pc);
        pin = (unsigned)(pc->size & PINUSE);
        c = pc;
    }
    Chunk* n = (Chunk*)((uint8_t*)c + sz);
    if (n == g_top) {  /* merge into top */
        size_t ts = CSIZE(g_top);
        g_top = c;
        c->size = (sz + ts) | pin;
        Chunk* sent = NEXT(c);
        sent->size &= ~(size_t)PINUSE;
        sent->prev_size = CSIZE(c);
        return;
    }
    if (!(n->size & INUSE)) {  /* merge forwards */
        list_remove(n);
        sz += CSIZE(n);
    }
    set_free(c, sz, pin);
    list_insert(c);
}

void* usm_malloc(size_t n) {
    if (!g_base) return malloc(n);  /* before the arena exists (only the early loader runs then) */
    pthread_mutex_lock(&g_lock);
    void* p = alloc_locked(n ? n : 1);
    pthread_mutex_unlock(&g_lock);
    return p;
}

void* usm_calloc(size_t n, size_t m) {
    size_t t;
    if (__builtin_mul_overflow(n, m, &t)) return NULL;
    void* p = usm_malloc(t);
    if (p) memset(p, 0, t);  /* the arena is fresh zero pages, but freed chunks are dirty: always clear */
    return p;
}

void usm_free(void* p) {
    if (!p) return;
    if (!usm_heap_contains(p)) { free(p); return; }
    pthread_mutex_lock(&g_lock);
    free_locked(p);
    pthread_mutex_unlock(&g_lock);
}

size_t usm_usable_size(void* p) {
    if (!p) return 0;
    if (!usm_heap_contains(p)) return malloc_usable_size(p);
    return CSIZE(FROM_USER(p)) - 8;
}

void* usm_realloc(void* p, size_t n) {
    if (!p) return usm_malloc(n);
    if (!usm_heap_contains(p)) {  /* a libc block: move it into the arena */
        size_t old = malloc_usable_size(p);
        void* q = usm_malloc(n);
        if (q) { memcpy(q, p, old < n ? old : n); free(p); }
        return q;
    }
    if (!n) { usm_free(p); return NULL; }
    pthread_mutex_lock(&g_lock);
    Chunk* c = FROM_USER(p);
    size_t have = CSIZE(c), need = need_of(n);
    if (need <= have) {  /* shrink in place */
        trim_inuse(c, need);
        pthread_mutex_unlock(&g_lock);
        return p;
    }
    Chunk* nx = NEXT(c);
    if (nx == g_top && CSIZE(g_top) >= (need - have) + MINCHUNK) {  /* grow into top */
        size_t ts = CSIZE(g_top), add = need - have;
        g_top = (Chunk*)((uint8_t*)c + need);
        g_top->size = (ts - add) | PINUSE;
        c->size = need | (c->size & FLAGS);
        g_used += add;
        pthread_mutex_unlock(&g_lock);
        return p;
    }
    if (nx != g_top && !(nx->size & INUSE) && have + CSIZE(nx) >= need) {  /* absorb a free neighbour */
        size_t total = have + CSIZE(nx);
        list_remove(nx);
        g_used += total - have;
        c->size = total | (c->size & FLAGS);
        ((Chunk*)((uint8_t*)c + total))->size |= PINUSE;
        trim_inuse(c, need);
        pthread_mutex_unlock(&g_lock);
        return p;
    }
    void* q = alloc_locked(n);
    if (q) {
        memcpy(q, p, have - 8 < n ? have - 8 : n);
        free_locked(p);
    }
    pthread_mutex_unlock(&g_lock);
    return q;
}

void* usm_memalign(size_t align, size_t n) {
    if (!g_base) return memalign(align, n);
    if (align <= 16) return usm_malloc(n);
    if (align & (align - 1)) return NULL;
    pthread_mutex_lock(&g_lock);
    void* raw = alloc_locked(n + align + MINCHUNK);
    if (!raw) { pthread_mutex_unlock(&g_lock); return NULL; }
    Chunk* c = FROM_USER(raw);
    uintptr_t a = ((uintptr_t)raw + align - 1) & ~(uintptr_t)(align - 1);
    if (a != (uintptr_t)raw) {
        size_t lead = a - (uintptr_t)raw;
        if (lead < MINCHUNK) lead += align;
        /* the first `lead` bytes become a free chunk, the rest (d) stays allocated; user data of d starts at an
           aligned address because d's header is 16 bytes before it */
        size_t total = CSIZE(c);
        unsigned pin = (unsigned)(c->size & PINUSE);
        Chunk* d = (Chunk*)((uint8_t*)c + lead);
        d->size = (total - lead) | INUSE | PINUSE;
        c->size = lead | INUSE | pin;
        free_locked(TO_USER(c));  /* releases `lead` and clears d's PINUSE (via set_free) */
        c = d;
    }
    trim_inuse(c, need_of(n));
    pthread_mutex_unlock(&g_lock);
    return TO_USER(c);
}

char* usm_strdup(const char* s) {
    size_t n = strlen(s) + 1;
    char* d = usm_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
#endif /* __ANDROID__ */
