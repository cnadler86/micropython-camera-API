#pragma once
#include <stdlib.h>
#define MALLOC_CAP_DMA (1 << 3)
#define MALLOC_CAP_INTERNAL (1 << 11)
// Simulates a small internal RAM
#define heap_caps_malloc(size, caps) ((size) > 100000 ? NULL : malloc(size))
#define heap_caps_free(ptr) free(ptr)
