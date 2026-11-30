/* Force-included (-include) into every TinyKaraoke and TinyVoice source in the
 * test build: allocation calls go through counters in test_main.c, so a test
 * can prove the audio-thread entry points never allocate. */
#ifndef TK_ALLOC_HOOK_H
#define TK_ALLOC_HOOK_H
#include <stddef.h>
#include <stdlib.h>
void *tk_malloc(size_t n);
void *tk_calloc(size_t a, size_t b);
void *tk_realloc(void *p, size_t n);
void  tk_free(void *p);
#define malloc(n) tk_malloc(n)
#define calloc(a, b) tk_calloc(a, b)
#define realloc(p, n) tk_realloc(p, n)
#define free(p) tk_free(p)
#endif
