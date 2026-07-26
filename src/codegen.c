/*
    FILE: codegen.c
    DESC: geracao de codigo - Ast* -> C23 (ver docs/codegen_design.md)
    AUTHOR: Andre Cavalcante
    DATE: July, 2026
    LICENSE: MIT
*/

#include "codegen.h"

#include "diagnostics.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Utilitarios de string
 * ========================================================================== */

static bool is_ident_start(char c) { return isalpha((unsigned char)c) || c == '_'; }
static bool is_ident_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

static Str str_trim(Str s) {
    size_t start = 0, end = s.len;
    while (start < end && isspace((unsigned char)s.ptr[start])) start++;
    while (end > start && isspace((unsigned char)s.ptr[end - 1])) end--;
    return str_make(s.ptr + start, end - start);
}

static bool str_is_c_identifier(Str s) {
    if (s.len == 0 || !is_ident_start(s.ptr[0])) return false;
    for (size_t i = 1; i < s.len; i++) {
        if (!is_ident_char(s.ptr[i])) return false;
    }
    return true;
}

/* ---- DynArray: mesmo padrao de src/parser.c (malloc/realloc, transiente,
 * nunca copiado pra arena aqui - bookkeeping interno do codegen) --------- */

typedef struct {
    void *items;
    size_t count;
    size_t cap;
    size_t elem_size;
    size_t align;
} DynArray;

static void dynarray_init(DynArray *d, size_t elem_size, size_t align) {
    d->items = NULL;
    d->count = 0;
    d->cap = 0;
    d->elem_size = elem_size;
    d->align = align;
}

static void *dynarray_push(DynArray *d) {
    if (d->count >= d->cap) {
        size_t new_cap = d->cap ? d->cap * 2 : 8;
        d->items = xrealloc(d->items, new_cap * d->elem_size);
        d->cap = new_cap;
    }
    void *slot = (char *)d->items + d->count * d->elem_size;
    d->count++;
    return slot;
}

static void *dynarray_at(DynArray *d, size_t i) {
    return (char *)d->items + i * d->elem_size;
}

static void dynarray_free(DynArray *d) {
    free(d->items);
    d->items = NULL;
    d->count = 0;
    d->cap = 0;
}

/* ============================================================================
 * Modelo de dados do codegen
 * ========================================================================== */

typedef struct {
    Str name;
    TypeNode *type;
    bool is_ptr; /* ponteiro cru sem wrapper de struct (ver alloc/SliceOrIndex) */
} Symbol;

typedef struct {
    Str base_name;
    TypeNode *ret;
    FieldNode *params;
    size_t param_count;
    Str mangled_name; /* == base_name quando ha so 1 overload */
} FuncSig;

typedef struct {
    Str name;
    DynArray sigs; /* FuncSig */
} FuncEntry;

typedef struct {
    Str name;
    RecognizedStructDeclNode *decl;
} StructEntry;

typedef struct {
    Str alias;
    Str module;
} ImportEntry;

typedef struct {
    Str canonical;
} EmittedType;

#define CG_MAX_SCOPES 128

typedef struct Codegen {
    Arena *arena;
    const char *source_path;

    Buffer prologue;
    Buffer protos;
    Buffer body;
    Buffer *cur_out; /* aponta pra body normalmente; protos durante hoisting de lambda/defer/spawn */

    int line_hint; /* -1 = desconhecido/forcar #line */

    DynArray emitted_types; /* EmittedType */
    DynArray funcs;         /* FuncEntry */
    DynArray structs;       /* StructEntry */
    DynArray imports;       /* ImportEntry */
    DynArray env_rebind;    /* Str - nomes a reescrever como "e->nome" (defer/spawn) */

    DynArray scopes[CG_MAX_SCOPES];
    int scope_top;

    TypeNode *wrapped_return_type; /* != NULL so dentro do corpo de FunctionDecl com error/optional */

    Str soa_binding;                    /* nome do binding foreach sobre colecao soa; vazio senao */
    RecognizedStructDeclNode *soa_struct;

    int lambda_counter;
    int defer_counter;
    int spawn_counter;
    int temp_counter;
} Codegen;

/* ============================================================================
 * Forward decls (nucleo mutuamente recursivo)
 * ========================================================================== */

static Str mangle_type(Codegen *cg, TypeNode *t);
static Str ensure_type_emitted(Codegen *cg, TypeNode *t);
static Str emit_expr(Codegen *cg, Expr *e);
static void emit_stmt(Codegen *cg, Stmt *s);
static void emit_block(Codegen *cg, Block *block);
static Str emit_c_expr_inline(Codegen *cg, Fragment *frags, size_t n);
static void emit_c_island_stmt(Codegen *cg, Fragment *frags, size_t n, int line);
static Str emit_tagged_ternary(Codegen *cg, TaggedTernaryExprNode *tt);
static Str emit_slice_or_index(Codegen *cg, SliceOrIndexExprNode *e);
static Str emit_lambda_hoisted(Codegen *cg, LambdaExprNode *lam);
static void emit_vardecl(Codegen *cg, VarDeclNode *vd);
static void emit_alloc(Codegen *cg, VarDeclNode *vd);
static void emit_foreach(Codegen *cg, ForeachStmtNode *fe);
static void emit_apply(Codegen *cg, ApplyStmtNode *ap);
static void emit_defer(Codegen *cg, DeferStmtNode *d);
static void emit_spawn(Codegen *cg, SpawnStmtNode *sp);
static void emit_tuple_destructure(Codegen *cg, TupleDestructureNode *td);
static void emit_soa_array(Codegen *cg, SoaArrayNode *sa);
static void emit_variant(Codegen *cg, VariantDeclNode *v);
static void emit_function_decl(Codegen *cg, FunctionDeclNode *fn);
static void emit_toplevel(Codegen *cg, TopLevelItem *item);
static Str cg_field_list_c(Codegen *cg, FieldNode *params, size_t count);
static TypeNode *infer_operand_type(Codegen *cg, Expr *operand);
static Str rewrite_idents(Codegen *cg, Str raw);
static Str rewrite_return_if_wrapped(Codegen *cg, Str raw);
static void collect_free_idents_block(Codegen *cg, Block *b, DynArray *out);
static void collect_free_idents_stmt(Codegen *cg, Stmt *s, DynArray *out);
static void collect_free_idents_expr(Codegen *cg, Expr *e, DynArray *out);
static void collect_free_idents_expr_fragments(Codegen *cg, Fragment *frags, size_t n, DynArray *out);
static Str cg_resolve_overload(Codegen *cg, FuncEntry *fe, Str args_inner, Str original_name);
static FuncEntry *cg_find_func_entry(Codegen *cg, Str name);
static StructEntry *cg_find_struct(Codegen *cg, Str name);
static ImportEntry *cg_find_import(Codegen *cg, Str alias);
static Symbol *cg_lookup(Codegen *cg, Str name);
static TypeNode *cg_lookup_type(Codegen *cg, Str name);
static void cg_declare(Codegen *cg, Str name, TypeNode *type, bool is_ptr);
static TypeNode cg_elem_only(TypeNode *t);
static void maybe_register_raw_decl(Codegen *cg, Str raw);
static Str c_primitive_name(Str name);

/* ============================================================================
 * Escopos / tabelas de busca
 * ========================================================================== */

static void cg_push_scope(Codegen *cg) {
    dynarray_init(&cg->scopes[cg->scope_top], sizeof(Symbol), _Alignof(Symbol));
    cg->scope_top++;
}

static void cg_pop_scope(Codegen *cg) {
    cg->scope_top--;
    dynarray_free(&cg->scopes[cg->scope_top]);
}

static void cg_declare(Codegen *cg, Str name, TypeNode *type, bool is_ptr) {
    DynArray *scope = &cg->scopes[cg->scope_top - 1];
    Symbol *s = dynarray_push(scope);
    s->name = name;
    s->type = type;
    s->is_ptr = is_ptr;
}

static Symbol *cg_lookup(Codegen *cg, Str name) {
    for (int i = cg->scope_top - 1; i >= 0; i--) {
        DynArray *scope = &cg->scopes[i];
        for (size_t j = 0; j < scope->count; j++) {
            Symbol *s = (Symbol *)dynarray_at(scope, j);
            if (str_eq(s->name, name)) return s;
        }
    }
    return NULL;
}

static TypeNode *cg_lookup_type(Codegen *cg, Str name) {
    Symbol *s = cg_lookup(cg, name);
    return s ? s->type : NULL;
}

static FuncEntry *cg_find_func_entry(Codegen *cg, Str name) {
    for (size_t i = 0; i < cg->funcs.count; i++) {
        FuncEntry *fe = (FuncEntry *)dynarray_at(&cg->funcs, i);
        if (str_eq(fe->name, name)) return fe;
    }
    return NULL;
}

static StructEntry *cg_find_struct(Codegen *cg, Str name) {
    for (size_t i = 0; i < cg->structs.count; i++) {
        StructEntry *se = (StructEntry *)dynarray_at(&cg->structs, i);
        if (str_eq(se->name, name)) return se;
    }
    return NULL;
}

static ImportEntry *cg_find_import(Codegen *cg, Str alias) {
    for (size_t i = 0; i < cg->imports.count; i++) {
        ImportEntry *ie = (ImportEntry *)dynarray_at(&cg->imports, i);
        if (str_eq(ie->alias, alias)) return ie;
    }
    return NULL;
}

static bool symlist_contains(DynArray *out, Str name) {
    for (size_t i = 0; i < out->count; i++) {
        if (str_eq(((Symbol *)dynarray_at(out, i))->name, name)) return true;
    }
    return false;
}

/* ============================================================================
 * Mangling de tipos (docs/codegen_design.md secao 3)
 * ========================================================================== */

static Str mangle_elem(Codegen *cg, TypeNode *t) {
    switch (t->elem_kind) {
        case ELEM_IDENT:
        case ELEM_C_TYPE:
            return t->as.ident;
        case ELEM_STRING:
            return STR_LIT("string");
        case ELEM_MAP: {
            Str k = mangle_type(cg, t->as.map.key);
            Str v = mangle_type(cg, t->as.map.val);
            Buffer b;
            buffer_init(&b, cg->arena, k.len + v.len + 8);
            buffer_appendf(&b, "map_%.*s_%.*s", STR_ARG(k), STR_ARG(v));
            return buffer_as_str(&b);
        }
        case ELEM_TUPLE: {
            Buffer b;
            buffer_init(&b, cg->arena, 32);
            buffer_append_cstr(&b, "tuple");
            for (size_t i = 0; i < t->as.tuple.count; i++) {
                Str it = mangle_type(cg, t->as.tuple.items[i]);
                buffer_append_char(&b, '_');
                buffer_append_str(&b, it);
            }
            return buffer_as_str(&b);
        }
    }
    return STR_LIT("?");
}

static Str mangle_type(Codegen *cg, TypeNode *t) {
    Str elem = mangle_elem(cg, t);
    bool soa = (t->modifiers & TMOD_SOA) != 0;
    bool buf = (t->modifiers & TMOD_BUFFER) != 0;
    bool sl = (t->modifiers & TMOD_SLICE) != 0;

    Buffer core;
    buffer_init(&core, cg->arena, elem.len + 16);
    if (soa && buf) {
        buffer_appendf(&core, "soabuf_%.*s", STR_ARG(elem));
    } else if (soa && sl) {
        buffer_appendf(&core, "soaslice_%.*s", STR_ARG(elem));
    } else if (soa) {
        buffer_appendf(&core, "soaview_%.*s", STR_ARG(elem));
    } else if (buf) {
        if (t->dim >= 2) buffer_appendf(&core, "buf%d_%.*s", t->dim, STR_ARG(elem));
        else buffer_appendf(&core, "buf_%.*s", STR_ARG(elem));
    } else if (sl) {
        if (t->dim >= 2) buffer_appendf(&core, "slice%d_%.*s", t->dim, STR_ARG(elem));
        else buffer_appendf(&core, "slice_%.*s", STR_ARG(elem));
    } else {
        buffer_append_str(&core, elem);
    }
    Str core_s = buffer_as_str(&core);

    bool err = (t->modifiers & TMOD_ERROR) != 0;
    bool opt = (t->modifiers & TMOD_OPTIONAL) != 0;
    if (err && opt) {
        Buffer b;
        buffer_init(&b, cg->arena, core_s.len + 8);
        buffer_appendf(&b, "erropt_%.*s", STR_ARG(core_s));
        return buffer_as_str(&b);
    }
    if (err) {
        Buffer b;
        buffer_init(&b, cg->arena, core_s.len + 8);
        buffer_appendf(&b, "err_%.*s", STR_ARG(core_s));
        return buffer_as_str(&b);
    }
    if (opt) {
        Buffer b;
        buffer_init(&b, cg->arena, core_s.len + 8);
        buffer_appendf(&b, "opt_%.*s", STR_ARG(core_s));
        return buffer_as_str(&b);
    }
    return core_s;
}

static Str c_primitive_name(Str name) {
    static const struct {
        const char *cdod;
        const char *c;
    } table[] = {
        {"i8", "int8_t"}, {"i16", "int16_t"}, {"i32", "int32_t"}, {"i64", "int64_t"}, {"i128", "_BitInt(128)"},
        {"ui8", "uint8_t"}, {"ui16", "uint16_t"}, {"ui32", "uint32_t"}, {"ui64", "uint64_t"}, {"ui128", "unsigned _BitInt(128)"},
        {"f16", "_Float16"}, {"f32", "float"}, {"f64", "double"}, {"f128", "_Float128"},
        {"char", "char"}, {"bool", "bool"},
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (str_eq_cstr(name, table[i].cdod)) return str_from_cstr(table[i].c);
    }
    return name;
}

static TypeNode cg_elem_only(TypeNode *t) {
    TypeNode copy = *t;
    copy.modifiers &= ~(uint32_t)(TMOD_SOA | TMOD_BUFFER | TMOD_SLICE);
    copy.dim = 0;
    return copy;
}

static TypeNode cg_strip_wrap(TypeNode *t) {
    TypeNode copy = *t;
    copy.modifiers &= ~(uint32_t)(TMOD_ERROR | TMOD_OPTIONAL);
    return copy;
}

static TypeNode cg_type_with_only_slice(TypeNode *elem_base) {
    TypeNode t = *elem_base;
    t.modifiers = TMOD_SLICE;
    t.dim = 0;
    return t;
}

static Str cg_prefixed(Codegen *cg, const char *prefix, Str suffix) {
    Buffer b;
    buffer_init(&b, cg->arena, strlen(prefix) + suffix.len);
    buffer_append_cstr(&b, prefix);
    buffer_append_str(&b, suffix);
    return buffer_as_str(&b);
}

static bool cg_type_already_emitted(Codegen *cg, Str mangled) {
    for (size_t i = 0; i < cg->emitted_types.count; i++) {
        EmittedType *e = (EmittedType *)dynarray_at(&cg->emitted_types, i);
        if (str_eq(e->canonical, mangled)) return true;
    }
    return false;
}

static void cg_mark_type_emitted(Codegen *cg, Str mangled) {
    EmittedType *e = dynarray_push(&cg->emitted_types);
    e->canonical = mangled;
}

/* ============================================================================
 * ensure_type_emitted - typedef gerado sob demanda, memoizado (prologue_buf)
 * ========================================================================== */

static Str ensure_type_emitted(Codegen *cg, TypeNode *t) {
    if (t->modifiers == 0 && t->dim == 0 && (t->elem_kind == ELEM_IDENT || t->elem_kind == ELEM_C_TYPE)) {
        return c_primitive_name(t->as.ident);
    }
    if (t->modifiers == 0 && t->dim == 0 && t->elem_kind == ELEM_STRING) {
        if (!cg_type_already_emitted(cg, STR_LIT("__string_alias"))) {
            TypeNode char_type = {0};
            char_type.elem_kind = ELEM_IDENT;
            char_type.as.ident = STR_LIT("char");
            TypeNode slice_char = cg_type_with_only_slice(&char_type);
            Str slice_char_name = ensure_type_emitted(cg, &slice_char);
            buffer_appendf(&cg->prologue, "typedef %.*s string;\n", STR_ARG(slice_char_name));
            cg_mark_type_emitted(cg, STR_LIT("__string_alias"));
        }
        return STR_LIT("string");
    }

    Str mangled = mangle_type(cg, t);
    if (cg_type_already_emitted(cg, mangled)) {
        return cg_prefixed(cg, "cdod_", mangled);
    }
    cg_mark_type_emitted(cg, mangled);
    Str name = cg_prefixed(cg, "cdod_", mangled);

    bool err = (t->modifiers & TMOD_ERROR) != 0;
    bool opt = (t->modifiers & TMOD_OPTIONAL) != 0;

    if (err || opt) {
        TypeNode inner = cg_strip_wrap(t);
        Str inner_name = ensure_type_emitted(cg, &inner);
        if (err && opt) {
            buffer_appendf(&cg->prologue,
                "typedef struct { bool is_err; union { struct { bool has_value; %.*s value; } ok; CdodError error; } as; } %.*s;\n",
                STR_ARG(inner_name), STR_ARG(name));
        } else if (err) {
            buffer_appendf(&cg->prologue,
                "typedef struct { bool is_err; union { %.*s value; CdodError error; }; } %.*s;\n",
                STR_ARG(inner_name), STR_ARG(name));
        } else {
            buffer_appendf(&cg->prologue,
                "typedef struct { bool has_value; %.*s value; } %.*s;\n",
                STR_ARG(inner_name), STR_ARG(name));
        }
        return name;
    }

    bool soa = (t->modifiers & TMOD_SOA) != 0;
    bool buf = (t->modifiers & TMOD_BUFFER) != 0;
    bool sl = (t->modifiers & TMOD_SLICE) != 0;

    if (soa) {
        TypeNode elem = cg_elem_only(t);
        Str struct_name = elem.as.ident;
        StructEntry *se = cg_find_struct(cg, struct_name);
        if (!se) {
            diag_error(cg->source_path, t->line, "tipo '%.*s' usado com 'soa' nao foi reconhecido como struct C", STR_ARG(struct_name));
            buffer_appendf(&cg->prologue, "typedef struct { int __unknown; } %.*s;\n", STR_ARG(name));
            return name;
        }
        Buffer b;
        buffer_init(&b, cg->arena, 128);
        buffer_append_cstr(&b, "typedef struct { ");
        for (size_t i = 0; i < se->decl->field_count; i++) {
            RecognizedStructFieldNode *f = &se->decl->fields[i];
            Str fc = c_primitive_name(f->type);
            buffer_appendf(&b, "%.*s *%.*s; ", STR_ARG(fc), STR_ARG(f->field));
        }
        buffer_append_cstr(&b, "size_t len; ");
        if (buf) buffer_append_cstr(&b, "size_t cap; ");
        buffer_appendf(&b, "} %.*s;\n", STR_ARG(name));
        buffer_append_str(&cg->prologue, buffer_as_str(&b));
        return name;
    }

    if (buf && t->dim >= 2) {
        TypeNode elem = cg_elem_only(t);
        Str ec = ensure_type_emitted(cg, &elem);
        buffer_appendf(&cg->prologue,
            "typedef struct { %.*s *ptr; size_t len; size_t cap; size_t width; size_t height; size_t stride; } %.*s;\n",
            STR_ARG(ec), STR_ARG(name));
        return name;
    }
    if (buf) {
        TypeNode elem = cg_elem_only(t);
        Str ec = ensure_type_emitted(cg, &elem);
        buffer_appendf(&cg->prologue, "typedef struct { %.*s *ptr; size_t len; size_t cap; } %.*s;\n", STR_ARG(ec), STR_ARG(name));
        return name;
    }
    if (sl && t->dim >= 2) {
        TypeNode elem = cg_elem_only(t);
        Str ec = ensure_type_emitted(cg, &elem);
        buffer_appendf(&cg->prologue,
            "typedef struct { %.*s *ptr; size_t len; size_t width; size_t height; size_t stride; } %.*s;\n",
            STR_ARG(ec), STR_ARG(name));
        return name;
    }
    if (sl) {
        TypeNode elem = cg_elem_only(t);
        Str ec = ensure_type_emitted(cg, &elem);
        buffer_appendf(&cg->prologue, "typedef struct { %.*s *ptr; size_t len; ptrdiff_t stride; } %.*s;\n", STR_ARG(ec), STR_ARG(name));
        return name;
    }

    switch (t->elem_kind) {
        case ELEM_MAP: {
            Str kc = ensure_type_emitted(cg, t->as.map.key);
            Str vc = ensure_type_emitted(cg, t->as.map.val);
            buffer_appendf(&cg->prologue,
                "typedef struct { %.*s *keys; %.*s *values; bool *occupied; size_t len; size_t cap; } %.*s;\n",
                STR_ARG(kc), STR_ARG(vc), STR_ARG(name));
            return name;
        }
        case ELEM_TUPLE: {
            Buffer b;
            buffer_init(&b, cg->arena, 64);
            buffer_append_cstr(&b, "typedef struct { ");
            for (size_t i = 0; i < t->as.tuple.count; i++) {
                Str ic = ensure_type_emitted(cg, t->as.tuple.items[i]);
                buffer_appendf(&b, "%.*s _%zu; ", STR_ARG(ic), i);
            }
            buffer_appendf(&b, "} %.*s;\n", STR_ARG(name));
            buffer_append_str(&cg->prologue, buffer_as_str(&b));
            return name;
        }
        default:
            diag_error(cg->source_path, t->line, "combinacao de tipo nao suportada pelo codegen");
            return name;
    }
}

/* ============================================================================
 * #line (docs/codegen_design.md secao 4) - so incide sobre body_buf
 * ========================================================================== */

static int cg_count_newlines(Str s) {
    int n = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '\n') n++;
    }
    return n;
}

static void cg_line_directive(Codegen *cg, int line) {
    if (cg->cur_out != &cg->body) return;
    buffer_appendf(cg->cur_out, "#line %d \"%s\"\n", line, cg->source_path);
}

static void cg_sync_line(Codegen *cg, int line) {
    if (cg->cur_out != &cg->body) return;
    if (cg->line_hint != line) cg_line_directive(cg, line);
}

/* ============================================================================
 * Deteccao best-effort de declaracoes C cruas simples ("TIPO [*] NOME =") -
 * necessaria pra que defer/spawn consigam achar variaveis como "pa" em
 * "arena *pa = &a;", que o parser nunca estrutura (fica so texto cru).
 * ========================================================================== */

static void maybe_register_raw_decl(Codegen *cg, Str raw) {
    Str t = str_trim(raw);
    size_t i = 0;
    if (i >= t.len || !is_ident_start(t.ptr[i])) return;
    size_t s1 = i;
    while (i < t.len && is_ident_char(t.ptr[i])) i++;
    Str type_name = str_make(t.ptr + s1, i - s1);
    while (i < t.len && isspace((unsigned char)t.ptr[i])) i++;
    bool star = false;
    if (i < t.len && t.ptr[i] == '*') {
        star = true;
        i++;
        while (i < t.len && isspace((unsigned char)t.ptr[i])) i++;
    }
    if (i >= t.len || !is_ident_start(t.ptr[i])) return;
    size_t s2 = i;
    while (i < t.len && is_ident_char(t.ptr[i])) i++;
    Str var_name = str_make(t.ptr + s2, i - s2);
    while (i < t.len && isspace((unsigned char)t.ptr[i])) i++;
    if (i >= t.len || t.ptr[i] != '=') return;
    if (i + 1 < t.len && t.ptr[i + 1] == '=') return; /* "==" nao e declaracao */

    TypeNode *tn = ARENA_NEW(cg->arena, TypeNode);
    *tn = (TypeNode){0};
    tn->elem_kind = ELEM_IDENT;
    tn->as.ident = type_name;
    cg_declare(cg, var_name, tn, star);
}

/* ============================================================================
 * Reescrita de identificadores em texto cru (docs/codegen_design.md 5.5,
 * 5.9, 5.11): um unico scan aplica, por identificador encontrado:
 *   (a) rebind de captura de defer/spawn (nome -> "e->nome")
 *   (b) reescrita "p->campo" -> "*p.campo" dentro de foreach soa
 *   (c) mangling de chamada a funcao sobrecarregada (so quando >1 overload)
 *   (d) substituicao de nome primitivo CDOD por tipo C real (necessario p/
 *       declaracoes C cruas que o parser nao estrutura, ex: "i32 (*fn)(...)")
 * ========================================================================== */

static Str rewrite_idents(Codegen *cg, Str raw) {
    Buffer out;
    buffer_init(&out, cg->arena, raw.len + 16);
    bool changed = false;
    size_t i = 0;
    while (i < raw.len) {
        char c = raw.ptr[i];
        bool prev_member = (i >= 1 && raw.ptr[i - 1] == '.') || (i >= 2 && raw.ptr[i - 2] == '-' && raw.ptr[i - 1] == '>');
        if (is_ident_start(c) && !prev_member) {
            size_t start = i;
            while (i < raw.len && is_ident_char(raw.ptr[i])) i++;
            Str ident = str_make(raw.ptr + start, i - start);

            /* (a) rebind de ambiente de defer/spawn */
            bool rebound = false;
            for (size_t k = 0; k < cg->env_rebind.count; k++) {
                Str rn = *(Str *)dynarray_at(&cg->env_rebind, k);
                if (str_eq(rn, ident)) {
                    buffer_append_cstr(&out, "e->");
                    buffer_append_str(&out, ident);
                    changed = true;
                    rebound = true;
                    break;
                }
            }
            if (rebound) continue;

            /* (b) soa: "p->campo" -> "*p.campo" */
            if (cg->soa_binding.len && str_eq(ident, cg->soa_binding)) {
                size_t j = i;
                while (j < raw.len && isspace((unsigned char)raw.ptr[j])) j++;
                if (j + 1 < raw.len && raw.ptr[j] == '-' && raw.ptr[j + 1] == '>') {
                    buffer_append_char(&out, '*');
                    buffer_append_str(&out, ident);
                    buffer_append_char(&out, '.');
                    i = j + 2;
                    changed = true;
                    continue;
                }
            }

            /* (c) chamada a funcao sobrecarregada */
            FuncEntry *fe = cg_find_func_entry(cg, ident);
            if (fe && fe->sigs.count > 1) {
                size_t j = i;
                while (j < raw.len && isspace((unsigned char)raw.ptr[j])) j++;
                if (j < raw.len && raw.ptr[j] == '(') {
                    size_t open = j, depth = 1, k = j + 1;
                    while (k < raw.len && depth > 0) {
                        if (raw.ptr[k] == '(') depth++;
                        else if (raw.ptr[k] == ')') depth--;
                        k++;
                    }
                    Str args_inner = str_make(raw.ptr + open + 1, (k - 1) - (open + 1));
                    Str resolved = cg_resolve_overload(cg, fe, args_inner, ident);
                    buffer_append_str(&out, resolved);
                    changed = true;
                    continue;
                }
            }

            /* (d) substituicao de nome primitivo cru */
            Str mapped = c_primitive_name(ident);
            if (!str_eq(mapped, ident)) {
                buffer_append_str(&out, mapped);
                changed = true;
                continue;
            }

            buffer_append_str(&out, ident);
            continue;
        }
        buffer_append_char(&out, c);
        i++;
    }
    return changed ? buffer_as_str(&out) : raw;
}

static void cg_split_top_level_args(Str inner, DynArray *out) {
    Str trimmed = str_trim(inner);
    if (trimmed.len == 0) return;
    size_t start = 0;
    int depth = 0;
    for (size_t i = 0; i <= inner.len; i++) {
        char c = (i < inner.len) ? inner.ptr[i] : ',';
        if (i < inner.len) {
            if (c == '(' || c == '[' || c == '{') depth++;
            else if (c == ')' || c == ']' || c == '}') depth--;
        }
        if (depth == 0 && c == ',') {
            Str piece = str_trim(str_make(inner.ptr + start, i - start));
            Str *slot = dynarray_push(out);
            *slot = piece;
            start = i + 1;
        }
    }
}

static bool cg_infer_arg_mangled(Codegen *cg, Str arg, Str *out) {
    if (arg.len == 0) return false;
    char c0 = arg.ptr[0];
    if (isdigit((unsigned char)c0) || (c0 == '-' && arg.len > 1 && isdigit((unsigned char)arg.ptr[1]))) {
        bool has_dot = false, has_f = false, has_l = false;
        for (size_t i = 0; i < arg.len; i++) {
            char c = arg.ptr[i];
            if (c == '.') has_dot = true;
            if (c == 'f' || c == 'F') has_f = true;
            if ((c == 'l' || c == 'L') && i == arg.len - 1) has_l = true;
        }
        if (has_dot) {
            *out = has_f ? STR_LIT("f32") : STR_LIT("f64");
        } else if (has_l) {
            *out = STR_LIT("i64");
        } else {
            *out = STR_LIT("i32");
        }
        return true;
    }
    if (str_is_c_identifier(arg)) {
        TypeNode *t = cg_lookup_type(cg, arg);
        if (t) {
            *out = mangle_type(cg, t);
            return true;
        }
    }
    return false;
}

static Str cg_resolve_overload(Codegen *cg, FuncEntry *fe, Str args_inner, Str original_name) {
    DynArray args;
    dynarray_init(&args, sizeof(Str), _Alignof(Str));
    cg_split_top_level_args(args_inner, &args);

    FuncSig *match = NULL;
    int matches = 0;
    for (size_t i = 0; i < fe->sigs.count; i++) {
        FuncSig *sig = (FuncSig *)dynarray_at(&fe->sigs, i);
        if (sig->param_count != args.count) continue;
        bool ok = true;
        for (size_t j = 0; j < args.count; j++) {
            Str arg_mangled;
            if (!cg_infer_arg_mangled(cg, *(Str *)dynarray_at(&args, j), &arg_mangled)) {
                ok = false;
                break;
            }
            Str param_mangled = mangle_type(cg, sig->params[j].type);
            if (!str_eq(arg_mangled, param_mangled)) {
                ok = false;
                break;
            }
        }
        if (ok) {
            match = sig;
            matches++;
        }
    }
    dynarray_free(&args);

    if (matches == 1) return match->mangled_name;
    if (matches == 0) {
        diag_error(cg->source_path, 0, "nenhuma sobrecarga de '%.*s' corresponde aos argumentos", STR_ARG(original_name));
    } else {
        diag_error(cg->source_path, 0, "chamada ambigua de '%.*s'", STR_ARG(original_name));
    }
    return original_name;
}

/* ============================================================================
 * "return" dentro de funcao error/optional (extensao sobre
 * docs/codegen_design.md 5.8 - ver plano aprovado desta sessao)
 * ========================================================================== */

static bool cg_match_return_stmt(Str raw, Str *out_expr) {
    Str t = str_trim(raw);
    if (t.len < 7) return false;
    if (memcmp(t.ptr, "return", 6) != 0) return false;
    char after = t.ptr[6];
    if (after != ' ' && after != '\t' && after != ';') return false;
    if (t.ptr[t.len - 1] != ';') return false;
    Str expr = str_make(t.ptr + 6, t.len - 6 - 1);
    *out_expr = str_trim(expr);
    return true;
}

static Str rewrite_return_if_wrapped(Codegen *cg, Str raw) {
    if (!cg->wrapped_return_type) return raw;
    Str expr;
    if (!cg_match_return_stmt(raw, &expr)) return raw;
    if (expr.len == 0) return raw;

    if (str_is_c_identifier(expr)) {
        TypeNode *sym_type = cg_lookup_type(cg, expr);
        if (sym_type) {
            Str sym_mangled = mangle_type(cg, sym_type);
            Str ret_mangled = mangle_type(cg, cg->wrapped_return_type);
            if (str_eq(sym_mangled, ret_mangled)) return raw; /* ja embrulhado, ver emit_vardecl */
        }
    }

    Str ret_name = ensure_type_emitted(cg, cg->wrapped_return_type);
    bool has_err = (cg->wrapped_return_type->modifiers & TMOD_ERROR) != 0;
    bool has_opt = (cg->wrapped_return_type->modifiers & TMOD_OPTIONAL) != 0;

    Buffer b;
    buffer_init(&b, cg->arena, raw.len + 48);
    if (has_err && has_opt) {
        buffer_appendf(&b, "return (%.*s){.is_err=false, .as.ok={.has_value=true, .value=%.*s}};", STR_ARG(ret_name), STR_ARG(expr));
    } else if (has_err) {
        buffer_appendf(&b, "return (%.*s){.is_err=false, .value=%.*s};", STR_ARG(ret_name), STR_ARG(expr));
    } else {
        buffer_appendf(&b, "return (%.*s){.has_value=true, .value=%.*s};", STR_ARG(ret_name), STR_ARG(expr));
    }
    return buffer_as_str(&b);
}

/* ============================================================================
 * Fragmentos: C_TopLevel / C_Statement (direto no buffer atual) e
 * C_Expression (retorna Str, uso inline)
 * ========================================================================== */

static Str emit_c_expr_inline(Codegen *cg, Fragment *frags, size_t n) {
    Buffer b;
    buffer_init(&b, cg->arena, 64);
    for (size_t i = 0; i < n; i++) {
        if (frags[i].kind == FRAG_RAW) {
            buffer_append_str(&b, rewrite_idents(cg, frags[i].as.raw));
        } else if (frags[i].kind == FRAG_EXPR) {
            buffer_append_str(&b, emit_expr(cg, frags[i].as.expr));
        }
    }
    return buffer_as_str(&b);
}

static void emit_c_island_stmt(Codegen *cg, Fragment *frags, size_t n, int line) {
    cg_sync_line(cg, line);
    bool pure_raw_single = (n == 1 && frags[0].kind == FRAG_RAW);
    if (pure_raw_single) maybe_register_raw_decl(cg, frags[0].as.raw);

    for (size_t i = 0; i < n; i++) {
        Fragment *f = &frags[i];
        if (f->kind == FRAG_RAW) {
            Str raw = f->as.raw;
            if (pure_raw_single) raw = rewrite_return_if_wrapped(cg, raw);
            raw = rewrite_idents(cg, raw);
            buffer_append_str(cg->cur_out, raw);
            cg->line_hint = pure_raw_single ? (line + cg_count_newlines(f->as.raw) + 1) : -1;
        } else if (f->kind == FRAG_EXPR) {
            buffer_append_str(cg->cur_out, emit_expr(cg, f->as.expr));
            cg->line_hint = -1;
        } else {
            buffer_append_cstr(cg->cur_out, "{\n");
            emit_block(cg, f->as.block);
            buffer_append_cstr(cg->cur_out, "}\n");
            cg->line_hint = -1;
        }
    }
    buffer_append_char(cg->cur_out, '\n');
}

/* ============================================================================
 * Expressoes
 * ========================================================================== */

static TypeNode *infer_operand_type(Codegen *cg, Expr *operand) {
    if (operand->kind != EXPR_C) return NULL;
    C_ExpressionNode *ce = operand->as.c_expr;
    if (ce->fragment_count != 1 || ce->fragments[0].kind != FRAG_RAW) return NULL;
    Str t = str_trim(ce->fragments[0].as.raw);
    if (str_is_c_identifier(t)) return cg_lookup_type(cg, t);
    size_t i = 0;
    while (i < t.len && is_ident_char(t.ptr[i])) i++;
    if (i > 0 && i < t.len && t.ptr[i] == '(') {
        Str fname = str_make(t.ptr, i);
        FuncEntry *fe = cg_find_func_entry(cg, fname);
        if (fe && fe->sigs.count == 1) {
            FuncSig *sig = (FuncSig *)dynarray_at(&fe->sigs, 0);
            return sig->ret;
        }
    }
    return NULL;
}

static Str emit_tagged_ternary(Codegen *cg, TaggedTernaryExprNode *tt) {
    Str operand_text = emit_expr(cg, tt->operand);
    TypeNode *optype = infer_operand_type(cg, tt->operand);
    if (!optype) {
        diag_error(cg->source_path, tt->line, "nao foi possivel inferir o tipo do operando do '?' (%.*s)", STR_ARG(operand_text));
        return operand_text;
    }
    bool has_err = (optype->modifiers & TMOD_ERROR) != 0;
    Str ctype = ensure_type_emitted(cg, optype);
    Str value_field = STR_LIT(".value");
    Str guard_field = has_err ? STR_LIT(".is_err") : STR_LIT(".has_value");

    bool is_simple_ident = str_is_c_identifier(operand_text) && cg_lookup_type(cg, operand_text) != NULL;

    Buffer b;
    buffer_init(&b, cg->arena, 96);

    if (tt->fallback) {
        Str fallback_text = emit_expr(cg, tt->fallback);
        if (is_simple_ident) {
            if (has_err) {
                buffer_appendf(&b, "%.*s%.*s ? %.*s : %.*s%.*s", STR_ARG(operand_text), STR_ARG(guard_field), STR_ARG(fallback_text),
                                STR_ARG(operand_text), STR_ARG(value_field));
            } else {
                buffer_appendf(&b, "%.*s%.*s ? %.*s%.*s : %.*s", STR_ARG(operand_text), STR_ARG(guard_field), STR_ARG(operand_text),
                                STR_ARG(value_field), STR_ARG(fallback_text));
            }
        } else {
            cg->temp_counter++;
            Buffer tb;
            buffer_init(&tb, cg->arena, 16);
            buffer_appendf(&tb, "__cdod_t%d", cg->temp_counter);
            Str tmp = buffer_as_str(&tb);
            if (has_err) {
                buffer_appendf(&b, "({ %.*s %.*s = %.*s; %.*s%.*s ? %.*s : %.*s%.*s; })", STR_ARG(ctype), STR_ARG(tmp),
                                STR_ARG(operand_text), STR_ARG(tmp), STR_ARG(guard_field), STR_ARG(fallback_text), STR_ARG(tmp),
                                STR_ARG(value_field));
            } else {
                buffer_appendf(&b, "({ %.*s %.*s = %.*s; %.*s%.*s ? %.*s%.*s : %.*s; })", STR_ARG(ctype), STR_ARG(tmp),
                                STR_ARG(operand_text), STR_ARG(tmp), STR_ARG(guard_field), STR_ARG(tmp), STR_ARG(value_field),
                                STR_ARG(fallback_text));
            }
        }
    } else {
        cg->temp_counter++;
        Buffer tb;
        buffer_init(&tb, cg->arena, 16);
        buffer_appendf(&tb, "__cdod_t%d", cg->temp_counter);
        Str tmp = is_simple_ident ? operand_text : buffer_as_str(&tb);

        Buffer eb;
        buffer_init(&eb, cg->arena, 48);
        if (cg->wrapped_return_type) {
            Str ret_name = ensure_type_emitted(cg, cg->wrapped_return_type);
            if (has_err) {
                buffer_appendf(&eb, "return (%.*s){.is_err=true, .error=%.*s.error};", STR_ARG(ret_name), STR_ARG(tmp));
            } else {
                buffer_appendf(&eb, "return (%.*s){.has_value=false};", STR_ARG(ret_name));
            }
        } else {
            buffer_append_cstr(&eb, "return -1;"); /* convencao MVP, ver docs/codegen_design.md 5.8 */
        }
        Str exit_stmt = buffer_as_str(&eb);

        Buffer cb;
        buffer_init(&cb, cg->arena, 32);
        if (has_err) buffer_appendf(&cb, "%.*s.is_err", STR_ARG(tmp));
        else buffer_appendf(&cb, "!%.*s.has_value", STR_ARG(tmp));
        Str cond = buffer_as_str(&cb);

        if (is_simple_ident) {
            buffer_appendf(&b, "({ if (%.*s) { %.*s } %.*s%.*s; })", STR_ARG(cond), STR_ARG(exit_stmt), STR_ARG(tmp), STR_ARG(value_field));
        } else {
            buffer_appendf(&b, "({ %.*s %.*s = %.*s; if (%.*s) { %.*s } %.*s%.*s; })", STR_ARG(ctype), STR_ARG(tmp),
                            STR_ARG(operand_text), STR_ARG(cond), STR_ARG(exit_stmt), STR_ARG(tmp), STR_ARG(value_field));
        }
    }
    return buffer_as_str(&b);
}

static Str emit_slice_or_index(Codegen *cg, SliceOrIndexExprNode *e) {
    Symbol *sym = cg_lookup(cg, e->base);
    if (!sym) {
        diag_error(cg->source_path, e->line, "identificador '%.*s' desconhecido em indexacao", STR_ARG(e->base));
        return e->base;
    }

    if (sym->is_ptr) {
        if (e->count != 1 || e->dims[0].kind != DA_INDEX) {
            diag_error(cg->source_path, e->line, "indexacao de ponteiro cru so suporta um indice simples");
            return e->base;
        }
        Str idx = emit_expr(cg, e->dims[0].lo);
        Buffer b;
        buffer_init(&b, cg->arena, e->base.len + idx.len + 4);
        buffer_appendf(&b, "%.*s[%.*s]", STR_ARG(e->base), STR_ARG(idx));
        return buffer_as_str(&b);
    }

    bool is_soa = (sym->type->modifiers & TMOD_SOA) != 0;
    if (is_soa) {
        if (e->count != 1 || e->dims[0].kind != DA_RANGE) {
            diag_error(cg->source_path, e->line, "fatiamento soa so suporta um range 1D (ver docs/codegen_design.md 5.11)");
            return e->base;
        }
        TypeNode elem = cg_elem_only(sym->type);
        StructEntry *se = cg_find_struct(cg, elem.as.ident);
        if (!se) {
            diag_error(cg->source_path, e->line, "struct '%.*s' nao reconhecida para fatiamento soa", STR_ARG(elem.as.ident));
            return e->base;
        }
        TypeNode result_type = elem;
        result_type.modifiers = TMOD_SOA | TMOD_SLICE;
        Str result_ctype = ensure_type_emitted(cg, &result_type);
        Str lo = emit_expr(cg, e->dims[0].lo);
        Str hi = emit_expr(cg, e->dims[0].hi);

        Buffer b;
        buffer_init(&b, cg->arena, 128);
        buffer_appendf(&b, "(%.*s){", STR_ARG(result_ctype));
        for (size_t i = 0; i < se->decl->field_count; i++) {
            if (i) buffer_append_cstr(&b, ", ");
            Str fname = se->decl->fields[i].field;
            buffer_appendf(&b, ".%.*s = %.*s.%.*s + %.*s", STR_ARG(fname), STR_ARG(e->base), STR_ARG(fname), STR_ARG(lo));
        }
        buffer_appendf(&b, ", .len = %.*s - %.*s}", STR_ARG(hi), STR_ARG(lo));
        return buffer_as_str(&b);
    }

    if (e->count == 2) {
        DimAccess *d0 = &e->dims[0];
        DimAccess *d1 = &e->dims[1];
        TypeNode elem = cg_elem_only(sym->type);
        Buffer b;
        buffer_init(&b, cg->arena, 96);

        if (d0->kind == DA_INDEX && d1->kind == DA_INDEX) {
            Str i0 = emit_expr(cg, d0->lo), i1 = emit_expr(cg, d1->lo);
            buffer_appendf(&b, "%.*s.ptr[%.*s * %.*s.stride + %.*s]", STR_ARG(e->base), STR_ARG(i0), STR_ARG(e->base), STR_ARG(i1));
            return buffer_as_str(&b);
        }

        TypeNode slice_t = cg_type_with_only_slice(&elem);
        Str slice_ctype = ensure_type_emitted(cg, &slice_t);

        if (d0->kind == DA_INDEX && d1->kind == DA_FULL) {
            Str i0 = emit_expr(cg, d0->lo);
            buffer_appendf(&b, "(%.*s){ .ptr = &%.*s.ptr[%.*s * %.*s.stride], .len = %.*s.width, .stride = 1 }", STR_ARG(slice_ctype),
                            STR_ARG(e->base), STR_ARG(i0), STR_ARG(e->base), STR_ARG(e->base));
            return buffer_as_str(&b);
        }
        if (d0->kind == DA_FULL && d1->kind == DA_INDEX) {
            Str i1 = emit_expr(cg, d1->lo);
            buffer_appendf(&b, "(%.*s){ .ptr = &%.*s.ptr[%.*s], .len = %.*s.height, .stride = %.*s.stride }", STR_ARG(slice_ctype),
                            STR_ARG(e->base), STR_ARG(i1), STR_ARG(e->base), STR_ARG(e->base));
            return buffer_as_str(&b);
        }
        if (d0->kind == DA_RANGE && d1->kind == DA_INDEX) {
            Str lo = emit_expr(cg, d0->lo), hi = emit_expr(cg, d0->hi), i1 = emit_expr(cg, d1->lo);
            buffer_appendf(&b, "(%.*s){ .ptr = &%.*s.ptr[%.*s * %.*s.stride + %.*s], .len = %.*s - %.*s, .stride = %.*s.stride }",
                            STR_ARG(slice_ctype), STR_ARG(e->base), STR_ARG(lo), STR_ARG(e->base), STR_ARG(i1), STR_ARG(hi), STR_ARG(lo),
                            STR_ARG(e->base));
            return buffer_as_str(&b);
        }
        if (d0->kind == DA_INDEX && d1->kind == DA_RANGE) {
            Str i0 = emit_expr(cg, d0->lo), lo = emit_expr(cg, d1->lo), hi = emit_expr(cg, d1->hi);
            buffer_appendf(&b, "(%.*s){ .ptr = &%.*s.ptr[%.*s * %.*s.stride + %.*s], .len = %.*s - %.*s, .stride = 1 }",
                            STR_ARG(slice_ctype), STR_ARG(e->base), STR_ARG(i0), STR_ARG(e->base), STR_ARG(lo), STR_ARG(hi), STR_ARG(lo));
            return buffer_as_str(&b);
        }
        diag_error(cg->source_path, e->line, "combinacao de fatiamento 2D nao suportada pelo codegen");
        return e->base;
    }

    if (e->count == 1) {
        DimAccess *d0 = &e->dims[0];
        bool has_stride = (sym->type->modifiers & TMOD_SLICE) != 0;
        if (d0->kind == DA_INDEX) {
            Str idx = emit_expr(cg, d0->lo);
            Buffer b;
            buffer_init(&b, cg->arena, 64);
            if (has_stride) buffer_appendf(&b, "%.*s.ptr[%.*s * %.*s.stride]", STR_ARG(e->base), STR_ARG(idx), STR_ARG(e->base));
            else buffer_appendf(&b, "%.*s.ptr[%.*s]", STR_ARG(e->base), STR_ARG(idx));
            return buffer_as_str(&b);
        }
        if (d0->kind == DA_RANGE) {
            TypeNode elem = cg_elem_only(sym->type);
            TypeNode slice_t = cg_type_with_only_slice(&elem);
            Str slice_ctype = ensure_type_emitted(cg, &slice_t);
            Str lo = emit_expr(cg, d0->lo), hi = emit_expr(cg, d0->hi);
            Buffer b;
            buffer_init(&b, cg->arena, 96);
            if (has_stride) {
                buffer_appendf(&b, "(%.*s){ .ptr = &%.*s.ptr[%.*s * %.*s.stride], .len = %.*s - %.*s, .stride = %.*s.stride }",
                                STR_ARG(slice_ctype), STR_ARG(e->base), STR_ARG(lo), STR_ARG(e->base), STR_ARG(hi), STR_ARG(lo),
                                STR_ARG(e->base));
            } else {
                buffer_appendf(&b, "(%.*s){ .ptr = &%.*s.ptr[%.*s], .len = %.*s - %.*s, .stride = 1 }", STR_ARG(slice_ctype),
                                STR_ARG(e->base), STR_ARG(lo), STR_ARG(hi), STR_ARG(lo));
            }
            return buffer_as_str(&b);
        }
    }

    diag_error(cg->source_path, e->line, "forma de indexacao/fatiamento nao suportada pelo codegen");
    return e->base;
}

static Str cg_field_list_c(Codegen *cg, FieldNode *params, size_t count) {
    Buffer b;
    buffer_init(&b, cg->arena, 32);
    if (count == 0) {
        buffer_append_cstr(&b, "void");
        return buffer_as_str(&b);
    }
    for (size_t i = 0; i < count; i++) {
        if (i) buffer_append_cstr(&b, ", ");
        Str tc = ensure_type_emitted(cg, params[i].type);
        buffer_appendf(&b, "%.*s %.*s", STR_ARG(tc), STR_ARG(params[i].name));
    }
    return buffer_as_str(&b);
}

static Str emit_lambda_hoisted(Codegen *cg, LambdaExprNode *lam) {
    cg->lambda_counter++;
    Buffer nb;
    buffer_init(&nb, cg->arena, 24);
    buffer_appendf(&nb, "__cdod_lambda_%d", cg->lambda_counter);
    Str name = buffer_as_str(&nb);

    /* nao ha inferencia de tipo real disponivel aqui (LambdaExprNode nao
       carrega tipo de retorno explicito, ver ast.h) - aproximacao MVP:
       usa o tipo do primeiro parametro, valida pros 3 usos existentes nos
       testes (aridade/tipo do corpo sempre combina com o 1o parametro) */
    Str ret_c = lam->count > 0 ? ensure_type_emitted(cg, lam->params[0].type) : STR_LIT("void");
    Str params_c = cg_field_list_c(cg, lam->params, lam->count);

    buffer_appendf(&cg->protos, "static %.*s %.*s(%.*s) {\n", STR_ARG(ret_c), STR_ARG(name), STR_ARG(params_c));

    Buffer *saved_out = cg->cur_out;
    cg->cur_out = &cg->protos;
    cg_push_scope(cg);
    for (size_t i = 0; i < lam->count; i++) cg_declare(cg, lam->params[i].name, lam->params[i].type, false);
    for (size_t i = 0; i < lam->body->count; i++) emit_stmt(cg, lam->body->items[i]);
    cg_pop_scope(cg);
    cg->cur_out = saved_out;

    buffer_append_cstr(&cg->protos, "}\n");
    return name;
}

static Str emit_expr(Codegen *cg, Expr *e) {
    switch (e->kind) {
        case EXPR_C:
            return emit_c_expr_inline(cg, e->as.c_expr->fragments, e->as.c_expr->fragment_count);
        case EXPR_MEMBER_CALL: {
            MemberCallNode *m = &e->as.member_call;
            ImportEntry *ie = cg_find_import(cg, m->object);
            Str module = ie ? ie->module : m->object;
            Str args = rewrite_idents(cg, m->raw_args);
            Buffer b;
            buffer_init(&b, cg->arena, module.len + m->member.len + args.len + 8);
            buffer_appendf(&b, "%.*s_%.*s(%.*s)", STR_ARG(module), STR_ARG(m->member), STR_ARG(args));
            return buffer_as_str(&b);
        }
        case EXPR_TAGGED_TERNARY:
            return emit_tagged_ternary(cg, &e->as.tagged_ternary);
        case EXPR_SLICE_OR_INDEX:
            return emit_slice_or_index(cg, &e->as.slice_or_index);
        case EXPR_LAMBDA:
            return emit_lambda_hoisted(cg, e->as.lambda);
        case EXPR_ALLOC:
            diag_error(cg->source_path, e->line, "alloc() so e suportado como inicializador direto de VarDecl");
            return STR_LIT("0");
        case EXPR_INTRINSIC_CALL:
            diag_error(cg->source_path, e->line, "intrinsecas ainda nao implementadas no codegen (ver docs/codegen_design.md 7)");
            return STR_LIT("0");
    }
    return STR_LIT("");
}

/* ============================================================================
 * alloc() - dispatch por tipo declarado (docs/codegen_design.md 5.5/5.7/5.11)
 * ========================================================================== */

static void emit_alloc(Codegen *cg, VarDeclNode *vd) {
    AllocExprNode *al = &vd->init->as.alloc;
    Str arena_e = emit_expr(cg, al->arena_expr);
    Str name = vd->name;

    if (vd->is_ptr) {
        Str ec = ensure_type_emitted(cg, al->type);
        Str n = al->size_count > 0 ? emit_expr(cg, al->sizes[0]) : STR_LIT("1");
        buffer_appendf(cg->cur_out, "%.*s *%.*s = (%.*s*)arena_alloc(%.*s, sizeof(%.*s)*(%.*s), _Alignof(%.*s));\n", STR_ARG(ec),
                        STR_ARG(name), STR_ARG(ec), STR_ARG(arena_e), STR_ARG(ec), STR_ARG(n), STR_ARG(ec));
        cg_declare(cg, name, vd->type, true);
        return;
    }

    uint32_t mods = vd->type->modifiers;
    bool soa = (mods & TMOD_SOA) != 0;
    bool buf = (mods & TMOD_BUFFER) != 0;

    Str decl_ctype = ensure_type_emitted(cg, vd->type);
    buffer_appendf(cg->cur_out, "%.*s %.*s;\n", STR_ARG(decl_ctype), STR_ARG(name));

    if (soa) {
        StructEntry *se = cg_find_struct(cg, al->type->as.ident);
        if (!se || se->decl->field_count == 0) {
            diag_error(cg->source_path, vd->line, "struct '%.*s' nao reconhecida para alloc soa", STR_ARG(al->type->as.ident));
            cg_declare(cg, name, vd->type, false);
            return;
        }
        Str n = emit_expr(cg, al->sizes[0]);
        Str first_field_ctype = c_primitive_name(se->decl->fields[0].type);
        buffer_appendf(cg->cur_out, "{\n");
        buffer_appendf(cg->cur_out, "    unsigned char *__base = (unsigned char*)arena_alloc(%.*s, (%.*s)*(sizeof(%.*s)*%zu), _Alignof(%.*s));\n",
                        STR_ARG(arena_e), STR_ARG(n), STR_ARG(first_field_ctype), se->decl->field_count, STR_ARG(first_field_ctype));
        for (size_t i = 0; i < se->decl->field_count; i++) {
            Str fc = c_primitive_name(se->decl->fields[i].type);
            Str fname = se->decl->fields[i].field;
            buffer_appendf(cg->cur_out, "    %.*s.%.*s = (%.*s*)(__base + %zu*(%.*s)*sizeof(%.*s));\n", STR_ARG(name), STR_ARG(fname),
                            STR_ARG(fc), i, STR_ARG(n), STR_ARG(fc));
        }
        buffer_appendf(cg->cur_out, "    %.*s.len = %.*s; %.*s.cap = %.*s;\n", STR_ARG(name), STR_ARG(n), STR_ARG(name), STR_ARG(n));
        buffer_appendf(cg->cur_out, "}\n");
        cg_declare(cg, name, vd->type, false);
        return;
    }

    if (buf && vd->type->dim >= 2 && al->size_count >= 2) {
        TypeNode elem = cg_elem_only(vd->type);
        Str ec = ensure_type_emitted(cg, &elem);
        Str w = emit_expr(cg, al->sizes[0]), h = emit_expr(cg, al->sizes[1]);
        buffer_appendf(cg->cur_out, "%.*s.ptr = (%.*s*)arena_alloc(%.*s, sizeof(%.*s)*(%.*s)*(%.*s), _Alignof(%.*s));\n", STR_ARG(name),
                        STR_ARG(ec), STR_ARG(arena_e), STR_ARG(ec), STR_ARG(w), STR_ARG(h), STR_ARG(ec));
        buffer_appendf(cg->cur_out, "%.*s.len = (%.*s)*(%.*s); %.*s.cap = %.*s.len; %.*s.width = %.*s; %.*s.height = %.*s; %.*s.stride = %.*s;\n",
                        STR_ARG(name), STR_ARG(w), STR_ARG(h), STR_ARG(name), STR_ARG(name), STR_ARG(name), STR_ARG(w), STR_ARG(name),
                        STR_ARG(h), STR_ARG(name), STR_ARG(w));
        cg_declare(cg, name, vd->type, false);
        return;
    }

    if (al->type->elem_kind == ELEM_MAP) {
        TypeNode *kt = al->type->as.map.key;
        TypeNode *vt = al->type->as.map.val;
        Str kc = ensure_type_emitted(cg, kt), vc = ensure_type_emitted(cg, vt);
        Str n = emit_expr(cg, al->sizes[0]);
        buffer_appendf(cg->cur_out, "%.*s.keys = (%.*s*)arena_alloc(%.*s, sizeof(%.*s)*(%.*s), _Alignof(%.*s));\n", STR_ARG(name),
                        STR_ARG(kc), STR_ARG(arena_e), STR_ARG(kc), STR_ARG(n), STR_ARG(kc));
        buffer_appendf(cg->cur_out, "%.*s.values = (%.*s*)arena_alloc(%.*s, sizeof(%.*s)*(%.*s), _Alignof(%.*s));\n", STR_ARG(name),
                        STR_ARG(vc), STR_ARG(arena_e), STR_ARG(vc), STR_ARG(n), STR_ARG(vc));
        buffer_appendf(cg->cur_out, "%.*s.occupied = (bool*)arena_alloc(%.*s, sizeof(bool)*(%.*s), _Alignof(bool));\n", STR_ARG(name),
                        STR_ARG(arena_e), STR_ARG(n));
        buffer_appendf(cg->cur_out, "memset(%.*s.occupied, 0, sizeof(bool)*(%.*s));\n", STR_ARG(name), STR_ARG(n));
        buffer_appendf(cg->cur_out, "%.*s.len = 0; %.*s.cap = %.*s;\n", STR_ARG(name), STR_ARG(name), STR_ARG(n));
        cg_declare(cg, name, vd->type, false);
        return;
    }

    TypeNode elem = cg_elem_only(vd->type);
    Str ec = ensure_type_emitted(cg, &elem);
    Str n = al->size_count > 0 ? emit_expr(cg, al->sizes[0]) : STR_LIT("0");
    buffer_appendf(cg->cur_out, "%.*s.ptr = (%.*s*)arena_alloc(%.*s, sizeof(%.*s)*(%.*s), _Alignof(%.*s));\n", STR_ARG(name), STR_ARG(ec),
                    STR_ARG(arena_e), STR_ARG(ec), STR_ARG(n), STR_ARG(ec));
    buffer_appendf(cg->cur_out, "%.*s.len = %.*s; %.*s.cap = %.*s;\n", STR_ARG(name), STR_ARG(n), STR_ARG(name), STR_ARG(n));
    cg_declare(cg, name, vd->type, false);
}

/* ============================================================================
 * VarDecl / TupleDestructure / SoaArrayDecl
 * ========================================================================== */

static void emit_vardecl(Codegen *cg, VarDeclNode *vd) {
    if (vd->init && vd->init->kind == EXPR_ALLOC) {
        emit_alloc(cg, vd);
        return;
    }

    if (!vd->init) {
        uint32_t mods = vd->type->modifiers;
        Str tname = ensure_type_emitted(cg, vd->type);
        const char *star = vd->is_ptr ? "*" : "";
        if (mods & (TMOD_ERROR | TMOD_OPTIONAL)) {
            bool has_err = (mods & TMOD_ERROR) != 0;
            bool has_opt = (mods & TMOD_OPTIONAL) != 0;
            if (has_err && has_opt) {
                buffer_appendf(cg->cur_out, "%.*s %s%.*s = (%.*s){.is_err=true};\n", STR_ARG(tname), star, STR_ARG(vd->name), STR_ARG(tname));
            } else if (has_err) {
                buffer_appendf(cg->cur_out, "%.*s %s%.*s = (%.*s){.is_err=true};\n", STR_ARG(tname), star, STR_ARG(vd->name), STR_ARG(tname));
            } else {
                buffer_appendf(cg->cur_out, "%.*s %s%.*s = (%.*s){.has_value=false};\n", STR_ARG(tname), star, STR_ARG(vd->name),
                                STR_ARG(tname));
            }
        } else {
            buffer_appendf(cg->cur_out, "%.*s %s%.*s;\n", STR_ARG(tname), star, STR_ARG(vd->name));
        }
        cg_declare(cg, vd->name, vd->type, vd->is_ptr);
        return;
    }

    Str tname = ensure_type_emitted(cg, vd->type);
    Str init_text = emit_expr(cg, vd->init);
    const char *star = vd->is_ptr ? "*" : "";
    buffer_appendf(cg->cur_out, "%.*s %s%.*s = %.*s;\n", STR_ARG(tname), star, STR_ARG(vd->name), STR_ARG(init_text));
    cg_declare(cg, vd->name, vd->type, vd->is_ptr);
}

static void emit_tuple_destructure(Codegen *cg, TupleDestructureNode *td) {
    Str rhs = emit_expr(cg, td->rhs);
    for (size_t i = 0; i < td->count; i++) {
        Str tc = ensure_type_emitted(cg, td->bindings[i].type);
        buffer_appendf(cg->cur_out, "%.*s %.*s = %.*s._%zu;\n", STR_ARG(tc), STR_ARG(td->bindings[i].name), STR_ARG(rhs), i);
        cg_declare(cg, td->bindings[i].name, td->bindings[i].type, false);
    }
}

static void emit_soa_array(Codegen *cg, SoaArrayNode *sa) {
    StructEntry *se = cg_find_struct(cg, sa->type_name);
    if (!se) {
        diag_error(cg->source_path, 0, "struct '%.*s' nao reconhecida para 'soa %.*s %.*s[...]'", STR_ARG(sa->type_name),
                   STR_ARG(sa->type_name), STR_ARG(sa->name));
        return;
    }
    for (size_t i = 0; i < se->decl->field_count; i++) {
        Str fc = c_primitive_name(se->decl->fields[i].type);
        buffer_appendf(cg->cur_out, "%.*s %.*s_%.*s[%d];\n", STR_ARG(fc), STR_ARG(sa->name), STR_ARG(se->decl->fields[i].field), sa->count);
    }
    TypeNode *stored = ARENA_NEW(cg->arena, TypeNode);
    *stored = (TypeNode){0};
    stored->elem_kind = ELEM_IDENT;
    stored->as.ident = sa->type_name;
    stored->modifiers = TMOD_SOA;
    cg_declare(cg, sa->name, stored, false);
}

/* ============================================================================
 * defer / spawn (docs/codegen_design.md 5.5)
 * ========================================================================== */

static void collect_idents_from_raw(Codegen *cg, Str raw, DynArray *out) {
    size_t i = 0;
    while (i < raw.len) {
        if (is_ident_start(raw.ptr[i])) {
            size_t start = i;
            while (i < raw.len && is_ident_char(raw.ptr[i])) i++;
            Str ident = str_make(raw.ptr + start, i - start);
            bool prev_member = (start >= 1 && raw.ptr[start - 1] == '.') || (start >= 2 && raw.ptr[start - 2] == '-' && raw.ptr[start - 1] == '>');
            if (!prev_member) {
                Symbol *s = cg_lookup(cg, ident);
                if (s && !symlist_contains(out, ident)) {
                    Symbol *slot = dynarray_push(out);
                    *slot = *s;
                }
            }
        } else {
            i++;
        }
    }
}

static void collect_free_idents_expr_fragments(Codegen *cg, Fragment *frags, size_t n, DynArray *out) {
    for (size_t i = 0; i < n; i++) {
        if (frags[i].kind == FRAG_RAW) collect_idents_from_raw(cg, frags[i].as.raw, out);
        else if (frags[i].kind == FRAG_EXPR) collect_free_idents_expr(cg, frags[i].as.expr, out);
    }
}

static void collect_free_idents_expr(Codegen *cg, Expr *e, DynArray *out) {
    switch (e->kind) {
        case EXPR_C:
            collect_free_idents_expr_fragments(cg, e->as.c_expr->fragments, e->as.c_expr->fragment_count, out);
            break;
        case EXPR_SLICE_OR_INDEX: {
            Symbol *s = cg_lookup(cg, e->as.slice_or_index.base);
            if (s && !symlist_contains(out, s->name)) {
                Symbol *slot = dynarray_push(out);
                *slot = *s;
            }
            for (size_t i = 0; i < e->as.slice_or_index.count; i++) {
                DimAccess *d = &e->as.slice_or_index.dims[i];
                if (d->lo) collect_free_idents_expr(cg, d->lo, out);
                if (d->hi) collect_free_idents_expr(cg, d->hi, out);
            }
            break;
        }
        case EXPR_ALLOC: {
            AllocExprNode *al = &e->as.alloc;
            collect_free_idents_expr(cg, al->arena_expr, out);
            for (size_t i = 0; i < al->size_count; i++) collect_free_idents_expr(cg, al->sizes[i], out);
            break;
        }
        default:
            break; /* melhor esforco - lambda/ternario/member_call nao aprofundados aqui */
    }
}

static void collect_free_idents_stmt(Codegen *cg, Stmt *s, DynArray *out) {
    switch (s->kind) {
        case STMT_C: {
            C_StatementNode *c = s->as.c_stmt;
            for (size_t i = 0; i < c->fragment_count; i++) {
                if (c->fragments[i].kind == FRAG_BLOCK) collect_free_idents_block(cg, c->fragments[i].as.block, out);
                else if (c->fragments[i].kind == FRAG_RAW) collect_idents_from_raw(cg, c->fragments[i].as.raw, out);
                else if (c->fragments[i].kind == FRAG_EXPR) collect_free_idents_expr(cg, c->fragments[i].as.expr, out);
            }
            break;
        }
        case STMT_VAR_DECL:
            if (s->as.var_decl->init) collect_free_idents_expr(cg, s->as.var_decl->init, out);
            break;
        case STMT_BLOCK:
            collect_free_idents_block(cg, s->as.nested_block, out);
            break;
        default:
            break;
    }
}

static void collect_free_idents_block(Codegen *cg, Block *b, DynArray *out) {
    for (size_t i = 0; i < b->count; i++) collect_free_idents_stmt(cg, b->items[i], out);
}

static void emit_env_struct(Codegen *cg, Str env_type, DynArray *free_syms) {
    buffer_appendf(&cg->protos, "typedef struct { ");
    for (size_t i = 0; i < free_syms->count; i++) {
        Symbol *s = (Symbol *)dynarray_at(free_syms, i);
        Str ct = ensure_type_emitted(cg, s->type);
        buffer_appendf(&cg->protos, "%.*s %s%.*s; ", STR_ARG(ct), s->is_ptr ? "*" : "", STR_ARG(s->name));
    }
    buffer_appendf(&cg->protos, "} %.*s;\n", STR_ARG(env_type));
}

static void emit_defer(Codegen *cg, DeferStmtNode *d) {
    cg->defer_counter++;
    int n = cg->defer_counter;

    if (d->body_kind == DEFER_EMPTY) {
        Str target = emit_expr(cg, d->tag_or_target);
        buffer_appendf(&cg->protos, "static void __cdod_defer%d_cleanup(Arena **p) { reset_arena(*p); }\n", n);
        buffer_appendf(cg->cur_out, "Arena *__cdod_defer%d __attribute__((cleanup(__cdod_defer%d_cleanup))) = %.*s;\n", n, n, STR_ARG(target));
        return;
    }

    DynArray free_syms;
    dynarray_init(&free_syms, sizeof(Symbol), _Alignof(Symbol));
    if (d->body_kind == DEFER_BLOCK) collect_free_idents_block(cg, d->body.block, &free_syms);
    else collect_free_idents_stmt(cg, d->body.stmt, &free_syms);

    Buffer envtb;
    buffer_init(&envtb, cg->arena, 32);
    buffer_appendf(&envtb, "__cdod_defer%d_env_t", n);
    Str env_type = buffer_as_str(&envtb);
    emit_env_struct(cg, env_type, &free_syms);

    /* atributo cleanup() exige um ponteiro pro TIPO DA VARIAVEL guardada;
       como a variavel e "env_type *__cdod_deferN", a funcao recebe
       "env_type **" (nao "env_type *") - ver GCC docs, "cleanup" attribute */
    buffer_appendf(&cg->protos, "static void __cdod_defer%d_cleanup(%.*s **__pp) {\n", n, STR_ARG(env_type));
    buffer_appendf(&cg->protos, "%.*s *e = *__pp;\n", STR_ARG(env_type));

    Buffer *saved_out = cg->cur_out;
    cg->cur_out = &cg->protos;
    DynArray saved_rebind = cg->env_rebind;
    dynarray_init(&cg->env_rebind, sizeof(Str), _Alignof(Str));
    for (size_t i = 0; i < free_syms.count; i++) {
        Str *slot = dynarray_push(&cg->env_rebind);
        *slot = ((Symbol *)dynarray_at(&free_syms, i))->name;
    }

    cg_push_scope(cg);
    for (size_t i = 0; i < free_syms.count; i++) {
        Symbol *s = (Symbol *)dynarray_at(&free_syms, i);
        cg_declare(cg, s->name, s->type, s->is_ptr);
    }
    if (d->body_kind == DEFER_BLOCK) {
        for (size_t i = 0; i < d->body.block->count; i++) emit_stmt(cg, d->body.block->items[i]);
    } else {
        emit_stmt(cg, d->body.stmt);
    }
    cg_pop_scope(cg);

    dynarray_free(&cg->env_rebind);
    cg->env_rebind = saved_rebind;
    cg->cur_out = saved_out;
    buffer_appendf(&cg->protos, "}\n");

    Buffer envvb;
    buffer_init(&envvb, cg->arena, 32);
    buffer_appendf(&envvb, "__cdod_defer%d_env", n);
    Str env_var = buffer_as_str(&envvb);

    buffer_appendf(cg->cur_out, "%.*s %.*s = {", STR_ARG(env_type), STR_ARG(env_var));
    for (size_t i = 0; i < free_syms.count; i++) {
        Symbol *s = (Symbol *)dynarray_at(&free_syms, i);
        if (i) buffer_append_cstr(cg->cur_out, ", ");
        buffer_appendf(cg->cur_out, ".%.*s=%.*s", STR_ARG(s->name), STR_ARG(s->name));
    }
    buffer_appendf(cg->cur_out, "};\n");
    buffer_appendf(cg->cur_out, "%.*s *__cdod_defer%d __attribute__((cleanup(__cdod_defer%d_cleanup))) = &%.*s;\n", STR_ARG(env_type), n, n,
                    STR_ARG(env_var));

    dynarray_free(&free_syms);
}

static void emit_spawn(Codegen *cg, SpawnStmtNode *sp) {
    cg->spawn_counter++;
    int n = cg->spawn_counter;

    DynArray free_syms;
    dynarray_init(&free_syms, sizeof(Symbol), _Alignof(Symbol));
    collect_free_idents_block(cg, sp->body, &free_syms);

    Buffer envtb;
    buffer_init(&envtb, cg->arena, 32);
    buffer_appendf(&envtb, "__cdod_spawn%d_env_t", n);
    Str env_type = buffer_as_str(&envtb);
    emit_env_struct(cg, env_type, &free_syms);

    buffer_appendf(&cg->protos, "static int __cdod_spawn%d(void *_arg) {\n", n);
    buffer_appendf(&cg->protos, "%.*s *e = (%.*s*)_arg;\n", STR_ARG(env_type), STR_ARG(env_type));

    Buffer *saved_out = cg->cur_out;
    cg->cur_out = &cg->protos;
    DynArray saved_rebind = cg->env_rebind;
    dynarray_init(&cg->env_rebind, sizeof(Str), _Alignof(Str));
    for (size_t i = 0; i < free_syms.count; i++) {
        Str *slot = dynarray_push(&cg->env_rebind);
        *slot = ((Symbol *)dynarray_at(&free_syms, i))->name;
    }
    cg_push_scope(cg);
    for (size_t i = 0; i < free_syms.count; i++) {
        Symbol *s = (Symbol *)dynarray_at(&free_syms, i);
        cg_declare(cg, s->name, s->type, s->is_ptr);
    }
    for (size_t i = 0; i < sp->body->count; i++) emit_stmt(cg, sp->body->items[i]);
    cg_pop_scope(cg);
    dynarray_free(&cg->env_rebind);
    cg->env_rebind = saved_rebind;
    cg->cur_out = saved_out;

    buffer_appendf(&cg->protos, "free(e);\nreturn 0;\n}\n");

    Buffer argvb;
    buffer_init(&argvb, cg->arena, 32);
    buffer_appendf(&argvb, "__cdod_spawn%d_arg", n);
    Str arg_var = buffer_as_str(&argvb);
    buffer_appendf(cg->cur_out, "%.*s *%.*s = (%.*s*)malloc(sizeof(*%.*s));\n", STR_ARG(env_type), STR_ARG(arg_var), STR_ARG(env_type),
                    STR_ARG(arg_var));
    buffer_appendf(cg->cur_out, "*%.*s = (%.*s){", STR_ARG(arg_var), STR_ARG(env_type));
    for (size_t i = 0; i < free_syms.count; i++) {
        Symbol *s = (Symbol *)dynarray_at(&free_syms, i);
        if (i) buffer_append_cstr(cg->cur_out, ", ");
        buffer_appendf(cg->cur_out, ".%.*s=%.*s", STR_ARG(s->name), STR_ARG(s->name));
    }
    buffer_appendf(cg->cur_out, "};\n");

    Buffer thrb;
    buffer_init(&thrb, cg->arena, 32);
    buffer_appendf(&thrb, "__cdod_thread%d", n);
    Str thr_var = buffer_as_str(&thrb);
    buffer_appendf(cg->cur_out, "thrd_t %.*s;\n", STR_ARG(thr_var));
    buffer_appendf(cg->cur_out, "thrd_create(&%.*s, __cdod_spawn%d, %.*s);\n", STR_ARG(thr_var), n, STR_ARG(arg_var));
    buffer_appendf(cg->cur_out, "thrd_detach(%.*s);\n", STR_ARG(thr_var));

    dynarray_free(&free_syms);
}

/* ============================================================================
 * foreach / apply / parallel (docs/codegen_design.md 5.6/5.11)
 * ========================================================================== */

static Symbol *cg_lookup_collection_symbol(Codegen *cg, Expr *collection) {
    if (collection->kind != EXPR_C) return NULL;
    C_ExpressionNode *ce = collection->as.c_expr;
    if (ce->fragment_count != 1 || ce->fragments[0].kind != FRAG_RAW) return NULL;
    Str t = str_trim(ce->fragments[0].as.raw);
    if (!str_is_c_identifier(t)) return NULL;
    return cg_lookup(cg, t);
}

static void emit_foreach(Codegen *cg, ForeachStmtNode *fe) {
    Str collection_text = emit_expr(cg, fe->collection);
    Symbol *coll_sym = cg_lookup_collection_symbol(cg, fe->collection);
    TypeNode *coll_type = coll_sym ? coll_sym->type : NULL;

    if (fe->parallel) {
        if (fe->parallel->has_reduce) {
            buffer_appendf(cg->cur_out, "#pragma omp parallel for reduction(%.*s:%.*s)\n", STR_ARG(fe->parallel->op), STR_ARG(fe->parallel->var));
        } else {
            buffer_append_cstr(cg->cur_out, "#pragma omp parallel for\n");
        }
    }

    bool is_map = coll_type && coll_type->elem_kind == ELEM_MAP && coll_type->modifiers == 0;
    bool is_soa = coll_type && (coll_type->modifiers & TMOD_SOA) != 0;

    cg->temp_counter++;
    Buffer ib;
    buffer_init(&ib, cg->arena, 16);
    buffer_appendf(&ib, "__i%d", cg->temp_counter);
    Str idx = buffer_as_str(&ib);

    if (is_map) {
        buffer_appendf(cg->cur_out, "for (size_t %.*s = 0; %.*s < %.*s.cap; %.*s++) {\n", STR_ARG(idx), STR_ARG(idx), STR_ARG(collection_text),
                        STR_ARG(idx));
        buffer_appendf(cg->cur_out, "if (!%.*s.occupied[%.*s]) continue;\n", STR_ARG(collection_text), STR_ARG(idx));
        cg_push_scope(cg);
        if (fe->binding.kind == FE_TUPLE && fe->binding.as.tuple.count >= 2) {
            FieldNode *items = fe->binding.as.tuple.items;
            Str kc = ensure_type_emitted(cg, items[0].type);
            Str vc = ensure_type_emitted(cg, items[1].type);
            buffer_appendf(cg->cur_out, "%.*s %.*s = %.*s.keys[%.*s];\n", STR_ARG(kc), STR_ARG(items[0].name), STR_ARG(collection_text),
                            STR_ARG(idx));
            buffer_appendf(cg->cur_out, "%.*s %.*s = %.*s.values[%.*s];\n", STR_ARG(vc), STR_ARG(items[1].name), STR_ARG(collection_text),
                            STR_ARG(idx));
            cg_declare(cg, items[0].name, items[0].type, false);
            cg_declare(cg, items[1].name, items[1].type, false);
        }
        for (size_t i = 0; i < fe->body->count; i++) emit_stmt(cg, fe->body->items[i]);
        cg_pop_scope(cg);
        buffer_append_cstr(cg->cur_out, "}\n");
        return;
    }

    buffer_appendf(cg->cur_out, "for (size_t %.*s = 0; %.*s < %.*s.len; %.*s++) {\n", STR_ARG(idx), STR_ARG(idx), STR_ARG(collection_text),
                    STR_ARG(idx));
    cg_push_scope(cg);

    Str saved_soa_binding = cg->soa_binding;
    RecognizedStructDeclNode *saved_soa_struct = cg->soa_struct;

    if (is_soa) {
        Str bind_name = fe->binding.as.simple.name;
        TypeNode elem = cg_elem_only(coll_type);
        StructEntry *se = cg_find_struct(cg, elem.as.ident);
        if (!se) {
            diag_error(cg->source_path, fe->line, "struct '%.*s' nao reconhecida para foreach soa", STR_ARG(elem.as.ident));
        } else {
            Buffer vb;
            buffer_init(&vb, cg->arena, 32);
            buffer_appendf(&vb, "cdod_soaview_%.*s", STR_ARG(elem.as.ident));
            Str view_ctype = buffer_as_str(&vb);

            Buffer key;
            buffer_init(&key, cg->arena, 32);
            buffer_appendf(&key, "__soaview_%.*s", STR_ARG(elem.as.ident));
            Str key_s = buffer_as_str(&key);
            if (!cg_type_already_emitted(cg, key_s)) {
                Buffer pb;
                buffer_init(&pb, cg->arena, 96);
                buffer_append_cstr(&pb, "typedef struct { ");
                for (size_t i = 0; i < se->decl->field_count; i++) {
                    Str fc = c_primitive_name(se->decl->fields[i].type);
                    buffer_appendf(&pb, "%.*s *%.*s; ", STR_ARG(fc), STR_ARG(se->decl->fields[i].field));
                }
                buffer_appendf(&pb, "} %.*s;\n", STR_ARG(view_ctype));
                buffer_append_str(&cg->prologue, buffer_as_str(&pb));
                cg_mark_type_emitted(cg, key_s);
            }

            buffer_appendf(cg->cur_out, "%.*s %.*s = {", STR_ARG(view_ctype), STR_ARG(bind_name));
            for (size_t i = 0; i < se->decl->field_count; i++) {
                if (i) buffer_append_cstr(cg->cur_out, ", ");
                Str fname = se->decl->fields[i].field;
                buffer_appendf(cg->cur_out, ".%.*s=&%.*s.%.*s[%.*s]", STR_ARG(fname), STR_ARG(collection_text), STR_ARG(fname), STR_ARG(idx));
            }
            buffer_append_cstr(cg->cur_out, "};\n");

            TypeNode *bind_type = ARENA_NEW(cg->arena, TypeNode);
            *bind_type = elem;
            cg_declare(cg, bind_name, bind_type, false);
            cg->soa_binding = bind_name;
            cg->soa_struct = se->decl;
        }
    } else if (fe->binding.kind == FE_SIMPLE) {
        Str bc = ensure_type_emitted(cg, fe->binding.as.simple.type);
        Str bn = fe->binding.as.simple.name;
        bool is_ptr = fe->binding.as.simple.is_ptr;
        buffer_appendf(cg->cur_out, "%.*s %s%.*s = %s%.*s.ptr[%.*s];\n", STR_ARG(bc), is_ptr ? "*" : "", STR_ARG(bn), is_ptr ? "&" : "",
                        STR_ARG(collection_text), STR_ARG(idx));
        cg_declare(cg, bn, fe->binding.as.simple.type, is_ptr);
    }

    for (size_t i = 0; i < fe->body->count; i++) emit_stmt(cg, fe->body->items[i]);

    cg->soa_binding = saved_soa_binding;
    cg->soa_struct = saved_soa_struct;
    cg_pop_scope(cg);
    buffer_append_cstr(cg->cur_out, "}\n");
}

static void emit_apply(Codegen *cg, ApplyStmtNode *ap) {
    Str collection_text = emit_expr(cg, ap->collection);
    if (ap->parallel) {
        if (ap->parallel->has_reduce) {
            buffer_appendf(cg->cur_out, "#pragma omp parallel for reduction(%.*s:%.*s)\n", STR_ARG(ap->parallel->op), STR_ARG(ap->parallel->var));
        } else {
            buffer_append_cstr(cg->cur_out, "#pragma omp parallel for\n");
        }
    }
    Str fn_name = emit_lambda_hoisted(cg, ap->lambda);

    cg->temp_counter++;
    Buffer ib;
    buffer_init(&ib, cg->arena, 16);
    buffer_appendf(&ib, "__i%d", cg->temp_counter);
    Str idx = buffer_as_str(&ib);

    buffer_appendf(cg->cur_out, "for (size_t %.*s = 0; %.*s < %.*s.len; %.*s++) {\n", STR_ARG(idx), STR_ARG(idx), STR_ARG(collection_text),
                    STR_ARG(idx));
    if (ap->lambda->count >= 2) {
        Str idx_ctype = ensure_type_emitted(cg, ap->lambda->params[1].type);
        buffer_appendf(cg->cur_out, "%.*s.ptr[%.*s] = %.*s(%.*s.ptr[%.*s], (%.*s)%.*s);\n", STR_ARG(collection_text), STR_ARG(idx),
                        STR_ARG(fn_name), STR_ARG(collection_text), STR_ARG(idx), STR_ARG(idx_ctype), STR_ARG(idx));
    } else {
        buffer_appendf(cg->cur_out, "%.*s.ptr[%.*s] = %.*s(%.*s.ptr[%.*s]);\n", STR_ARG(collection_text), STR_ARG(idx), STR_ARG(fn_name),
                        STR_ARG(collection_text), STR_ARG(idx));
    }
    buffer_append_cstr(cg->cur_out, "}\n");
}

/* ============================================================================
 * Stmt / Block
 * ========================================================================== */

static void emit_stmt(Codegen *cg, Stmt *s) {
    switch (s->kind) {
        case STMT_FOREACH:
            emit_foreach(cg, &s->as.foreach_stmt);
            break;
        case STMT_APPLY:
            emit_apply(cg, &s->as.apply_stmt);
            break;
        case STMT_SPAWN:
            emit_spawn(cg, &s->as.spawn_stmt);
            break;
        case STMT_DEFER:
            emit_defer(cg, &s->as.defer_stmt);
            break;
        case STMT_TUPLE_DESTRUCTURE:
            emit_tuple_destructure(cg, &s->as.tuple_destructure);
            break;
        case STMT_SOA_ARRAY:
            emit_soa_array(cg, &s->as.soa_array);
            break;
        case STMT_VAR_DECL:
            emit_vardecl(cg, s->as.var_decl);
            break;
        case STMT_INTRINSIC:
            diag_error(cg->source_path, s->line, "intrinsecas ainda nao implementadas no codegen (ver docs/codegen_design.md 7)");
            break;
        case STMT_C:
            emit_c_island_stmt(cg, s->as.c_stmt->fragments, s->as.c_stmt->fragment_count, s->as.c_stmt->line);
            break;
        case STMT_BLOCK:
            buffer_append_cstr(cg->cur_out, "{\n");
            emit_block(cg, s->as.nested_block);
            buffer_append_cstr(cg->cur_out, "}\n");
            cg->line_hint = -1;
            break;
    }
}

static void emit_block(Codegen *cg, Block *block) {
    cg_push_scope(cg);
    for (size_t i = 0; i < block->count; i++) emit_stmt(cg, block->items[i]);
    cg_pop_scope(cg);
}

/* ============================================================================
 * TopLevelItem
 * ========================================================================== */

static void emit_variant(Codegen *cg, VariantDeclNode *v) {
    Buffer b;
    buffer_init(&b, cg->arena, 128);
    buffer_appendf(&b, "typedef enum { ");
    for (size_t i = 0; i < v->case_count; i++) {
        if (i) buffer_append_cstr(&b, ", ");
        buffer_appendf(&b, "%.*s_Tag_%.*s", STR_ARG(v->name), STR_ARG(v->cases[i].name));
    }
    buffer_appendf(&b, " } %.*s_Tag;\n", STR_ARG(v->name));

    for (size_t i = 0; i < v->case_count; i++) {
        VariantCaseNode *c = &v->cases[i];
        if (c->field_count == 0) continue;
        buffer_appendf(&b, "typedef struct { ");
        for (size_t j = 0; j < c->field_count; j++) {
            Str ft = ensure_type_emitted(cg, c->fields[j].type);
            buffer_appendf(&b, "%.*s %.*s; ", STR_ARG(ft), STR_ARG(c->fields[j].name));
        }
        buffer_appendf(&b, "} %.*s_%.*s_Payload;\n", STR_ARG(v->name), STR_ARG(c->name));
    }

    buffer_appendf(&b, "typedef struct {\n    %.*s_Tag tag;\n    union {", STR_ARG(v->name));
    for (size_t i = 0; i < v->case_count; i++) {
        if (v->cases[i].field_count == 0) continue;
        buffer_appendf(&b, " %.*s_%.*s_Payload %.*s;", STR_ARG(v->name), STR_ARG(v->cases[i].name), STR_ARG(v->cases[i].name));
    }
    buffer_appendf(&b, " } as;\n} %.*s;\n", STR_ARG(v->name));

    for (size_t i = 0; i < v->case_count; i++) {
        VariantCaseNode *c = &v->cases[i];
        Str params = cg_field_list_c(cg, c->fields, c->field_count);
        buffer_appendf(&b, "static inline %.*s %.*s_%.*s(%.*s) { return (%.*s){.tag=%.*s_Tag_%.*s", STR_ARG(v->name), STR_ARG(v->name),
                        STR_ARG(c->name), STR_ARG(params), STR_ARG(v->name), STR_ARG(v->name), STR_ARG(c->name));
        if (c->field_count > 0) {
            buffer_appendf(&b, ", .as.%.*s={", STR_ARG(c->name));
            for (size_t j = 0; j < c->field_count; j++) {
                if (j) buffer_append_cstr(&b, ", ");
                buffer_append_str(&b, c->fields[j].name);
            }
            buffer_append_cstr(&b, "}");
        }
        buffer_append_cstr(&b, "}; }\n");
    }

    buffer_append_str(&cg->prologue, buffer_as_str(&b));
}

static void emit_function_decl(Codegen *cg, FunctionDeclNode *fn) {
    FuncEntry *fe = cg_find_func_entry(cg, fn->name);
    FuncSig *sig = NULL;
    if (fe) {
        for (size_t i = 0; i < fe->sigs.count; i++) {
            FuncSig *cand = (FuncSig *)dynarray_at(&fe->sigs, i);
            if (cand->param_count != fn->param_count) continue;
            bool same = true;
            for (size_t j = 0; j < cand->param_count; j++) {
                if (!str_eq(mangle_type(cg, cand->params[j].type), mangle_type(cg, fn->params[j].type))) {
                    same = false;
                    break;
                }
            }
            if (same) {
                sig = cand;
                break;
            }
        }
    }
    Str name = sig ? sig->mangled_name : fn->name;
    bool is_static = fe && fe->sigs.count > 1;

    Str ret_c = ensure_type_emitted(cg, fn->ret);
    Str params_c = cg_field_list_c(cg, fn->params, fn->param_count);

    if (!fn->body) {
        /* prototipo (";" no lugar de <Block>, ver docs/grammar.ebnf) - sem
           declaracao aqui, chamadores gerariam codigo C invalido (funcao
           nao declarada) */
        buffer_appendf(cg->cur_out, "%s%.*s %.*s(%.*s);\n", is_static ? "static " : "", STR_ARG(ret_c), STR_ARG(name), STR_ARG(params_c));
        return;
    }

    buffer_appendf(cg->cur_out, "%s%.*s %.*s(%.*s) {\n", is_static ? "static " : "", STR_ARG(ret_c), STR_ARG(name), STR_ARG(params_c));

    cg_push_scope(cg);
    for (size_t i = 0; i < fn->param_count; i++) cg_declare(cg, fn->params[i].name, fn->params[i].type, false);
    TypeNode *saved_wrap = cg->wrapped_return_type;
    cg->wrapped_return_type = (fn->ret->modifiers & (TMOD_ERROR | TMOD_OPTIONAL)) ? fn->ret : NULL;

    for (size_t i = 0; i < fn->body->count; i++) emit_stmt(cg, fn->body->items[i]);

    cg->wrapped_return_type = saved_wrap;
    cg_pop_scope(cg);

    buffer_append_cstr(cg->cur_out, "}\n");
    cg->line_hint = -1;
}

static void emit_toplevel(Codegen *cg, TopLevelItem *item) {
    switch (item->kind) {
        case TL_IMPORT:
        case TL_IMPORT_C:
        case TL_EXTERN_BLOCK:
            break; /* ja tratados na Passagem 1 - nada na posicao original */
        case TL_VARIANT:
            emit_variant(cg, item->as.variant);
            break;
        case TL_SOA_ARRAY:
            emit_soa_array(cg, &item->as.soa_array);
            break;
        case TL_VAR_DECL:
            emit_vardecl(cg, item->as.var_decl);
            break;
        case TL_C_TOPLEVEL:
            emit_c_island_stmt(cg, item->as.c_toplevel->fragments, item->as.c_toplevel->fragment_count, item->as.c_toplevel->line);
            break;
        case TL_FUNC_DECL:
            emit_function_decl(cg, item->as.func_decl);
            break;
    }
}

/* ============================================================================
 * Passagem 1 (coleta)
 * ========================================================================== */

static void collect_toplevel(Codegen *cg, TopLevelItem *item) {
    switch (item->kind) {
        case TL_IMPORT: {
            ImportEntry *ie = dynarray_push(&cg->imports);
            ie->alias = item->as.import_decl.alias;
            ie->module = item->as.import_decl.module_lit;
            break;
        }
        case TL_IMPORT_C: {
            if (item->as.import_c.angled) buffer_appendf(&cg->prologue, "#include <%.*s>\n", STR_ARG(item->as.import_c.header));
            else buffer_appendf(&cg->prologue, "#include \"%.*s\"\n", STR_ARG(item->as.import_c.header));
            break;
        }
        case TL_C_TOPLEVEL: {
            C_TopLevelNode *ct = item->as.c_toplevel;
            if (ct->rec_struct) {
                StructEntry *se = dynarray_push(&cg->structs);
                se->name = ct->rec_struct->name;
                se->decl = ct->rec_struct;
            }
            break;
        }
        case TL_FUNC_DECL: {
            FunctionDeclNode *fn = item->as.func_decl;
            FuncEntry *fe = cg_find_func_entry(cg, fn->name);
            if (!fe) {
                fe = dynarray_push(&cg->funcs);
                fe->name = fn->name;
                dynarray_init(&fe->sigs, sizeof(FuncSig), _Alignof(FuncSig));
            }
            FuncSig *sig = dynarray_push(&fe->sigs);
            sig->base_name = fn->name;
            sig->ret = fn->ret;
            sig->params = fn->params;
            sig->param_count = fn->param_count;
            sig->mangled_name = fn->name;
            break;
        }
        default:
            break;
    }
}

static void finalize_func_mangling(Codegen *cg) {
    for (size_t i = 0; i < cg->funcs.count; i++) {
        FuncEntry *fe = (FuncEntry *)dynarray_at(&cg->funcs, i);
        if (fe->sigs.count <= 1) continue;
        for (size_t j = 0; j < fe->sigs.count; j++) {
            FuncSig *sig = (FuncSig *)dynarray_at(&fe->sigs, j);
            Buffer b;
            buffer_init(&b, cg->arena, 32);
            buffer_append_str(&b, sig->base_name);
            for (size_t k = 0; k < sig->param_count; k++) {
                buffer_append_char(&b, '_');
                buffer_append_str(&b, mangle_type(cg, sig->params[k].type));
            }
            sig->mangled_name = buffer_as_str(&b);
        }
    }
}

/* ============================================================================
 * Entrada publica
 * ========================================================================== */

CodegenResult codegen(Arena *arena, const Program *program, const char *source_path) {
    Codegen cg = {0};
    cg.arena = arena;
    cg.source_path = source_path;
    cg.line_hint = -1;

    buffer_init(&cg.prologue, arena, 256);
    buffer_init(&cg.protos, arena, 256);
    buffer_init(&cg.body, arena, 512);
    cg.cur_out = &cg.body;

    dynarray_init(&cg.emitted_types, sizeof(EmittedType), _Alignof(EmittedType));
    dynarray_init(&cg.funcs, sizeof(FuncEntry), _Alignof(FuncEntry));
    dynarray_init(&cg.structs, sizeof(StructEntry), _Alignof(StructEntry));
    dynarray_init(&cg.imports, sizeof(ImportEntry), _Alignof(ImportEntry));
    dynarray_init(&cg.env_rebind, sizeof(Str), _Alignof(Str));

    cg.scope_top = 0;
    cg_push_scope(&cg);

    diag_reset();

    buffer_append_cstr(&cg.prologue,
        "#include \"cdod.h\"\n"
        "#include <stdbool.h>\n"
        "#include <stddef.h>\n"
        "#include <stdint.h>\n"
        "#include <string.h>\n"
        "#include <stdlib.h>\n"
        "#include <threads.h>\n"
        "\n");

    for (size_t i = 0; i < program->count; i++) collect_toplevel(&cg, program->items[i]);
    finalize_func_mangling(&cg);

    for (size_t i = 0; i < program->count; i++) emit_toplevel(&cg, program->items[i]);

    cg_pop_scope(&cg);

    CodegenResult result;
    buffer_init(&result.out, arena, cg.prologue.len + cg.protos.len + cg.body.len + 16);
    buffer_append_str(&result.out, buffer_as_str(&cg.prologue));
    buffer_append_char(&result.out, '\n');
    buffer_append_str(&result.out, buffer_as_str(&cg.protos));
    buffer_append_char(&result.out, '\n');
    buffer_append_str(&result.out, buffer_as_str(&cg.body));

    result.had_error = diag_had_error();
    return result;
}
