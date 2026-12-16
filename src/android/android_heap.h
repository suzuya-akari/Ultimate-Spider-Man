/* The guest arena (android_heap.c). */
#pragma once
#include <stddef.h>
/* reserves up to `want` bytes (less if the system refuses) and returns the base in *base_out; 1 on success */
int usm_heap_init(size_t want, void** base_out);
int usm_heap_contains(const void* p);
size_t usm_heap_size(void);
size_t usm_heap_used(void);
size_t usm_heap_top_free(void);
