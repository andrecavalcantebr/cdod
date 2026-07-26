#ifndef CDOD_CORE_H
#define CDOD_CORE_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Arena ---------------------------------------------------------- */
/* Bump allocator com blocos encadeados: cresce sob demanda, ponteiros
 * permanecem estáveis pela vida da arena (nunca move memória já
 * entregue). Falha de malloc() aborta o processo (ver xmalloc em core.c) -
 * projeto educacional, OOM é irrecuperável. */

typedef struct ArenaBlock {
    struct ArenaBlock *next;
    size_t cap;
    size_t used;
    /* dados do bloco ficam logo após o header, no mesmo malloc() */
} ArenaBlock;

typedef struct {
    ArenaBlock *first;
    ArenaBlock *current;
    size_t default_block;
} Arena;

void  arena_init(Arena *a, size_t default_block);
void *arena_alloc(Arena *a, size_t size, size_t align);
void  arena_reset(Arena *a);
void  arena_destroy(Arena *a);

/* malloc()/realloc() que abortam o processo em falha de alocação -
 * usadas pelo próprio core.c e por outros estágios (ex: array temporário
 * de tokens no lexer) para manter um único ponto de tratamento de OOM. */
void *xmalloc(size_t size);
void *xrealloc(void *ptr, size_t size);

#define ARENA_NEW(a, T)          ((T *)arena_alloc((a), sizeof(T), _Alignof(T)))
#define ARENA_NEW_ARRAY(a, T, n) ((T *)arena_alloc((a), sizeof(T) * (size_t)(n), _Alignof(T)))

/* ---- Str -------------------------------------------------------------- */
/* View não-dona sobre um intervalo de bytes ({ptr,len}). Não copia, não
 * termina em NUL - usada no lugar de char*+strlen() em todo o lexer/ast. */

typedef struct {
    const char *ptr;
    size_t len;
} Str;

Str  str_make(const char *p, size_t len);
Str  str_from_cstr(const char *s);
Str  str_slice(Str s, size_t start, size_t end);
bool str_eq(Str a, Str b);
bool str_eq_cstr(Str a, const char *b);
Str  str_dup_arena(Arena *a, Str s);

#define STR_LIT(lit) ((Str){(lit), sizeof(lit) - 1})
#define STR_FMT      "%.*s"
#define STR_ARG(s)   (int)(s).len, (s).ptr

/* ---- Buffer ------------------------------------------------------------ */
/* Dono de memória crescível, alocada sobre uma Arena: ao estourar `cap`,
 * pede um bloco maior à arena e copia o conteúdo - o bloco antigo fica
 * "órfão" na arena até arena_destroy(), nunca é liberado/realocado
 * individualmente. Consequência útil: um Str obtido via buffer_as_str()
 * antes de um crescimento posterior continua válido (memória órfã não é
 * reciclada), diferente de um buffer malloc/realloc clássico. */

typedef struct {
    Arena *arena;
    char *ptr;
    size_t len;
    size_t cap;
} Buffer;

void buffer_init(Buffer *b, Arena *arena, size_t initial_cap);
void buffer_reserve(Buffer *b, size_t need);
void buffer_append(Buffer *b, const char *data, size_t n);
void buffer_append_str(Buffer *b, Str s);
void buffer_append_cstr(Buffer *b, const char *s);
void buffer_append_char(Buffer *b, char c);
void buffer_appendf(Buffer *b, const char *fmt, ...);
Str  buffer_as_str(const Buffer *b);

#endif /* CDOD_CORE_H */
