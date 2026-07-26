/*
    FILE: cdod.h
    DESC: runtime publico dos programas gerados pelo transpilador cdod
          (Arena bump-allocator e CdodError) - nao faz parte do
          compilador em si, e linkado pelos binarios PRODUZIDOS a partir
          de um .cdod (ver docs/codegen_design.md)
    AUTHOR: Andre Cavalcante
    DATE: July, 2026
    LICENSE: MIT
*/

#ifndef CDOD_RUNTIME_H
#define CDOD_RUNTIME_H

#include <stddef.h>

typedef struct ArenaBlock {
    unsigned char *base;
    size_t cap;
    size_t used;
    struct ArenaBlock *next;
} ArenaBlock;

typedef struct {
    ArenaBlock *head;
    ArenaBlock *tail;
} Arena;

/* alias minusculo: "arena" no .cdod vira isto, sem logica extra no
   parser/codegen (ver docs/codegen_design.md secao 5.5) */
typedef Arena arena;

void  init_arena(Arena *a);
void  reset_arena(Arena *a);
void *arena_alloc(Arena *a, size_t size, size_t align);

typedef struct {
    const char *message;
    int code;
} CdodError;

#endif /* CDOD_RUNTIME_H */
