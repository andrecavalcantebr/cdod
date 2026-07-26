#include "core.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- xmalloc / xrealloc ---------------------------------------------- */

void *xmalloc(size_t size) {
    void *p = malloc(size);
    if (!p) {
        fprintf(stderr, "cdod: out of memory (malloc %zu bytes)\n", size);
        exit(EXIT_FAILURE);
    }
    return p;
}

void *xrealloc(void *ptr, size_t size) {
    void *p = realloc(ptr, size);
    if (!p) {
        fprintf(stderr, "cdod: out of memory (realloc %zu bytes)\n", size);
        exit(EXIT_FAILURE);
    }
    return p;
}

/* ---- Arena ------------------------------------------------------------ */

static uintptr_t align_up(uintptr_t p, size_t align) {
    return (p + align - 1) & ~(uintptr_t)(align - 1);
}

static ArenaBlock *arena_new_block(Arena *a, size_t min_cap) {
    size_t cap = a->default_block;
    if (cap < min_cap) cap = min_cap;

    ArenaBlock *block = xmalloc(sizeof(ArenaBlock) + cap);
    block->next = NULL;
    block->cap = cap;
    block->used = 0;

    if (a->current) {
        a->current->next = block;
    } else {
        a->first = block;
    }
    a->current = block;
    return block;
}

void arena_init(Arena *a, size_t default_block) {
    a->first = NULL;
    a->current = NULL;
    a->default_block = default_block ? default_block : (64 * 1024);
}

void *arena_alloc(Arena *a, size_t size, size_t align) {
    if (align == 0) align = 1;

    ArenaBlock *block = a->current;
    if (block) {
        uintptr_t data_start = (uintptr_t)(block + 1);
        uintptr_t aligned = align_up(data_start + block->used, align);
        size_t used_after = (size_t)(aligned - data_start) + size;
        if (used_after <= block->cap) {
            block->used = used_after;
            return (void *)aligned;
        }
    }

    /* bloco atual não tem espaço (ou não existe ainda): pede um novo,
     * com folga suficiente pro pior caso de alinhamento */
    block = arena_new_block(a, size + align);
    uintptr_t data_start = (uintptr_t)(block + 1);
    uintptr_t aligned = align_up(data_start, align);
    size_t used_after = (size_t)(aligned - data_start) + size;
    block->used = used_after;
    return (void *)aligned;
}

void arena_reset(Arena *a) {
    for (ArenaBlock *b = a->first; b; b = b->next) {
        memset((char *)(b + 1), 0, b->used);
        b->used = 0;
    }
    a->current = a->first;
}

void arena_destroy(Arena *a) {
    ArenaBlock *b = a->first;
    while (b) {
        ArenaBlock *next = b->next;
        free(b);
        b = next;
    }
    a->first = NULL;
    a->current = NULL;
}

/* ---- Str ---------------------------------------------------------------*/

Str str_make(const char *p, size_t len) {
    return (Str){p, len};
}

Str str_from_cstr(const char *s) {
    return (Str){s, strlen(s)};
}

Str str_slice(Str s, size_t start, size_t end) {
    assert(start <= end && end <= s.len);
    return (Str){s.ptr + start, end - start};
}

bool str_eq(Str a, Str b) {
    if (a.len != b.len) return false;
    if (a.len == 0) return true;
    return memcmp(a.ptr, b.ptr, a.len) == 0;
}

bool str_eq_cstr(Str a, const char *b) {
    size_t blen = strlen(b);
    if (a.len != blen) return false;
    if (blen == 0) return true;
    return memcmp(a.ptr, b, blen) == 0;
}

Str str_dup_arena(Arena *a, Str s) {
    char *copy = ARENA_NEW_ARRAY(a, char, s.len);
    if (s.len) memcpy(copy, s.ptr, s.len);
    return (Str){copy, s.len};
}

/* ---- Buffer ------------------------------------------------------------*/

void buffer_init(Buffer *b, Arena *arena, size_t initial_cap) {
    b->arena = arena;
    b->len = 0;
    b->cap = 0;
    b->ptr = NULL;
    if (initial_cap > 0) {
        b->ptr = ARENA_NEW_ARRAY(arena, char, initial_cap);
        b->cap = initial_cap;
    }
}

void buffer_reserve(Buffer *b, size_t need) {
    if (need <= b->cap) return;

    size_t new_cap = b->cap ? b->cap * 2 : 64;
    while (new_cap < need) new_cap *= 2;

    char *new_ptr = ARENA_NEW_ARRAY(b->arena, char, new_cap);
    if (b->len) memcpy(new_ptr, b->ptr, b->len);
    b->ptr = new_ptr; /* bloco antigo fica órfão na arena, ver core.h */
    b->cap = new_cap;
}

void buffer_append(Buffer *b, const char *data, size_t n) {
    if (n == 0) return;
    buffer_reserve(b, b->len + n);
    memcpy(b->ptr + b->len, data, n);
    b->len += n;
}

void buffer_append_str(Buffer *b, Str s) {
    buffer_append(b, s.ptr, s.len);
}

void buffer_append_cstr(Buffer *b, const char *s) {
    buffer_append(b, s, strlen(s));
}

void buffer_append_char(Buffer *b, char c) {
    buffer_append(b, &c, 1);
}

void buffer_appendf(Buffer *b, const char *fmt, ...) {
    va_list args, args_copy;
    va_start(args, fmt);
    va_copy(args_copy, args);
    int needed = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (needed < 0) {
        va_end(args_copy);
        return;
    }

    size_t n = (size_t)needed;
    buffer_reserve(b, b->len + n + 1); /* +1: vsnprintf sempre escreve um NUL */
    vsnprintf(b->ptr + b->len, n + 1, fmt, args_copy);
    va_end(args_copy);
    b->len += n;
}

Str buffer_as_str(const Buffer *b) {
    return (Str){b->ptr, b->len};
}
