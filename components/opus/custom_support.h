#ifndef MIKROBI_OPUS_CUSTOM_SUPPORT_H
#define MIKROBI_OPUS_CUSTOM_SUPPORT_H

#include <stdlib.h>

// Private libopus build. Only in-place init and bounded stack scratch are supported.
// Make an accidental switch to allocating APIs fail immediately in every preset.
#define OVERRIDE_OPUS_ALLOC
#define OVERRIDE_OPUS_REALLOC
#define OVERRIDE_OPUS_FREE
static inline void *opus_alloc(size_t bytes) {
    (void)bytes;
    abort();
}
static inline void *opus_realloc(void *ptr, size_t bytes) {
    (void)ptr;
    (void)bytes;
    abort();
}
static inline void opus_free(void *ptr) {
    (void)ptr;
    abort();
}

#endif
