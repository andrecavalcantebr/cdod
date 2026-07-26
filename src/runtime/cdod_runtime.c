/*
    FILE: cdod_runtime.c
    DESC: implementacao do Arena bump-allocator usado pelos programas
          gerados pelo transpilador cdod (ver inc/cdod.h) - compilado
          separadamente em libcdod.a, nunca junto do binario do
          compilador (evita colisao de nomes com src/core.c)
    AUTHOR: Andre Cavalcante
    DATE: July, 2026
    LICENSE: MIT
*/

#include "cdod.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CDOD_ARENA_DEFAULT_BLOCK (64 * 1024)

static uintptr_t cdod_align_up(uintptr_t p, size_t align) {
    return (p + align - 1) & ~(uintptr_t)(align - 1);
}

static ArenaBlock *cdod_arena_new_block(Arena *a, size_t min_cap) {
    size_t cap = min_cap < CDOD_ARENA_DEFAULT_BLOCK ? CDOD_ARENA_DEFAULT_BLOCK : min_cap;

    ArenaBlock *block = malloc(sizeof(ArenaBlock));
    if (!block) abort();
    block->base = malloc(cap);
    if (!block->base) abort();
    block->cap = cap;
    block->used = 0;
    block->next = NULL;

    if (a->tail) {
        a->tail->next = block;
    } else {
        a->head = block;
    }
    a->tail = block;
    return block;
}

void init_arena(Arena *a) {
    a->head = NULL;
    a->tail = NULL;
}

void *arena_alloc(Arena *a, size_t size, size_t align) {
    if (align == 0) align = 1;

    ArenaBlock *block = a->tail;
    if (block) {
        uintptr_t base = (uintptr_t)block->base;
        uintptr_t aligned = cdod_align_up(base + block->used, align);
        size_t used_after = (size_t)(aligned - base) + size;
        if (used_after <= block->cap) {
            block->used = used_after;
            return (void *)aligned;
        }
    }

    block = cdod_arena_new_block(a, size + align);
    uintptr_t base = (uintptr_t)block->base;
    uintptr_t aligned = cdod_align_up(base, align);
    block->used = (size_t)(aligned - base) + size;
    return (void *)aligned;
}

void reset_arena(Arena *a) {
    if (!a->head) return;

    memset(a->head->base, 0, a->head->used);
    a->head->used = 0;

    ArenaBlock *b = a->head->next;
    while (b) {
        ArenaBlock *next = b->next;
        free(b->base);
        free(b);
        b = next;
    }
    a->head->next = NULL;
    a->tail = a->head;
}
