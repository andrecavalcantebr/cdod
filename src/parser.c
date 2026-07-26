#include "parser.h"

#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Parser: Token[] -> Ast*
 *
 * Estratégia central (ver docs/grammar.ebnf, nota no fim, e docs/
 * codegen_design.md): o parser reconhece construtos CDOD nos pontos que a
 * gramática já lista explicitamente (import/variant/foreach/defer/...), MAS
 * também os "pega" onde quer que apareçam dentro do que pareceria "só C" -
 * "{" é sempre um delimitador universal de bloco (reaberto recursivamente
 * via parse_block, sem o parser precisar entender if/while/for/switch), e
 * durante a varredura de texto cru o parser fica de olho, token a token, por
 * gatilhos CDOD inequívocos (palavra reservada, "?" de ternário,
 * "identificador[", "){" de lambda, "identificador.identificador(") -
 * interrompendo o cru, resolvendo o sub-construto, e retomando dali. Essa
 * varredura vira uma sequência de Fragment (ver ast.h) que reconstrói o C
 * original ao ser concatenada.
 *
 * Regra de desambiguação central: um <Identifier> bruto SOZINHO nunca
 * inicia um CDoDType (evita colidir com definições de função C comuns tipo
 * "int main(void)"). Uma exceção pontual e seguríssima: "IDENT IDENT" (dois
 * identificadores seguidos) imediatamente seguido de "=" ou ";" é sempre uma
 * declaração de variável com tipo nominal (ex: "StepResult r = ...;", teste
 * 10) - esse formato nunca colide com definição de função (que exigiria "("
 * no lugar do "="/";"). */

/* ---- pequenos utilitários ------------------------------------------------ */

static Str token_span(const Token *from, const Token *to) {
    const char *start = from->text.ptr;
    const char *end = to->text.ptr + to->text.len;
    return str_make(start, (size_t)(end - start));
}

static int str_to_int(Str s) {
    int result = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] < '0' || s.ptr[i] > '9') break;
        result = result * 10 + (s.ptr[i] - '0');
    }
    return result;
}

static Str unquote(Str s) {
    if (s.len >= 2 && s.ptr[0] == '"' && s.ptr[s.len - 1] == '"') {
        return str_make(s.ptr + 1, s.len - 2);
    }
    return s;
}

static bool ident_text_is(const Token *t, const char *kw) {
    return t->kind == TOK_IDENTIFIER && str_eq_cstr(t->text, kw);
}

/* ---- DynArray: array crescível genérico (malloc/realloc), copiado pra
 * arena no fim - mesmo padrão de crescimento do Token[] do lexer, só que
 * reaproveitado aqui pra QUALQUER família de nó (Stmt*, TopLevelItem*,
 * FieldNode, VariantCaseNode, Fragment, DimAccess...), evitando repetir a
 * dança malloc/realloc/memcpy a cada lista da gramática. ------------------ */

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

static void *dynarray_finish(DynArray *d, Arena *a) {
    if (d->count == 0) {
        free(d->items);
        return NULL;
    }
    void *result = arena_alloc(a, d->elem_size * d->count, d->align);
    memcpy(result, d->items, d->elem_size * d->count);
    free(d->items);
    return result;
}

/* ---- Parser: struct + navegação ------------------------------------------ */

typedef struct {
    Token *tokens;
    size_t count;
    size_t pos;
    Arena *arena;

    bool had_error;
    Str error_msg;
    int error_line;
    int error_col;
} Parser;

static Token *cur(Parser *p) { return &p->tokens[p->pos]; }
static TokenKind cur_kind(Parser *p) { return cur(p)->kind; }

static TokenKind peek_kind(Parser *p, size_t offset) {
    size_t idx = p->pos + offset;
    if (idx >= p->count) idx = p->count - 1;
    return p->tokens[idx].kind;
}

static bool at_eof(Parser *p) { return cur_kind(p) == TOK_EOF; }

static Token *advance_tok(Parser *p) {
    Token *t = cur(p);
    if (p->pos + 1 < p->count) p->pos++;
    return t;
}

static bool check(Parser *p, TokenKind k) { return cur_kind(p) == k; }

static bool match(Parser *p, TokenKind k) {
    if (check(p, k)) {
        advance_tok(p);
        return true;
    }
    return false;
}

static void parser_error(Parser *p, int line, int col, const char *msg) {
    if (p->had_error) return;
    p->had_error = true;
    p->error_msg = str_from_cstr(msg);
    p->error_line = line;
    p->error_col = col;
}

static Token *expect(Parser *p, TokenKind k, const char *msg) {
    if (check(p, k)) return advance_tok(p);
    parser_error(p, cur(p)->line, cur(p)->col, msg);
    return NULL;
}

static void synchronize_to_semicolon_or_rbrace(Parser *p) {
    while (!check(p, TOK_SEMICOLON) && !check(p, TOK_RBRACE) && !at_eof(p)) advance_tok(p);
    if (check(p, TOK_SEMICOLON)) advance_tok(p);
}

static void skip_balanced_braces(Parser *p) {
    /* assume cur == '{' */
    int depth = 0;
    do {
        TokenKind k = cur_kind(p);
        if (k == TOK_LBRACE) depth++;
        else if (k == TOK_RBRACE) depth--;
        advance_tok(p);
    } while (depth > 0 && !at_eof(p));
}

/* ---- predicados de despacho ---------------------------------------------- */

static bool is_type_modifier_start(TokenKind k) {
    switch (k) {
        case TOK_KW_ERROR:
        case TOK_KW_OPTIONAL:
        case TOK_KW_SOA:
        case TOK_KW_BUFFER:
        case TOK_KW_SLICE:
            return true;
        default:
            return false;
    }
}

static bool is_definite_type_start(Parser *p) {
    TokenKind k = cur_kind(p);
    if (is_type_modifier_start(k)) return true;
    if (k == TOK_PRIMITIVE_TYPE) return true;
    if (k == TOK_KW_MAP) return true;
    if (k == TOK_KW_STRING) return true;
    if (k == TOK_LPAREN) return true; /* tupla */
    return false;
}

static bool is_intrinsic_call_kw(TokenKind k) {
    switch (k) {
        case TOK_KW_LEN:
        case TOK_KW_CAP:
        case TOK_KW_WIDTH:
        case TOK_KW_HEIGHT:
        case TOK_KW_STRIDE:
        case TOK_KW_C_UNPACK:
        case TOK_KW_C_STR:
        case TOK_KW_CONCAT:
        case TOK_KW_FMT:
        case TOK_KW_PRINT:
            return true;
        default:
            return false;
    }
}

static bool is_intrinsic_stmt_kw(TokenKind k) {
    switch (k) {
        case TOK_KW_CLEAR:
        case TOK_KW_RESIZE:
        case TOK_KW_RESERVE:
        case TOK_KW_PUSH:
        case TOK_KW_PUSH_STR:
        case TOK_KW_POP:
        case TOK_KW_SWAP_REMOVE:
            return true;
        default:
            return false;
    }
}

/* "width"/"height"/"len"/"cap"/... são palavras-chave reservadas no léxico
 * (intrínsecas), mas nomes plausíveis de campo/parâmetro/variável no mundo
 * real (ex: "Rectangle(f32 width, f32 height)", teste 04). expect_name()
 * aceita essas keywords como IDENTIFIER em posições de nome/binding (nunca
 * em posição de tipo) - sem isso, expect(p, TOK_IDENTIFIER, ...) falharia
 * sem consumir o token, e um loop que dependa de progresso (ex: lista de
 * campos de variant) travaria para sempre reprocessando o mesmo token. */
static bool is_name_like(TokenKind k) {
    return k == TOK_IDENTIFIER || is_intrinsic_call_kw(k) || is_intrinsic_stmt_kw(k);
}

static Token *expect_name(Parser *p, const char *msg) {
    if (is_name_like(cur_kind(p))) return advance_tok(p);
    parser_error(p, cur(p)->line, cur(p)->col, msg);
    return NULL;
}

static IntrinsicKind intrinsic_kind_for(TokenKind k) {
    switch (k) {
        case TOK_KW_LEN: return INTRINSIC_LEN;
        case TOK_KW_CAP: return INTRINSIC_CAP;
        case TOK_KW_WIDTH: return INTRINSIC_WIDTH;
        case TOK_KW_HEIGHT: return INTRINSIC_HEIGHT;
        case TOK_KW_STRIDE: return INTRINSIC_STRIDE;
        case TOK_KW_C_UNPACK: return INTRINSIC_C_UNPACK;
        case TOK_KW_C_STR: return INTRINSIC_C_STR;
        case TOK_KW_CONCAT: return INTRINSIC_CONCAT;
        case TOK_KW_FMT: return INTRINSIC_FMT;
        case TOK_KW_PRINT: return INTRINSIC_PRINT;
        default: return INTRINSIC_PRINT; /* inatingível */
    }
}

static bool looks_like_soa_array_decl(Parser *p) {
    /* "soa" IDENT IDENT "[" - distingue de "soa" como TypeModifier solto
     * (ex: "soa buffer Particle x;") que não bate nesse padrão de 3
     * lookahead. Token[] materializado permite esse peek sem custo. */
    return cur_kind(p) == TOK_KW_SOA && peek_kind(p, 1) == TOK_IDENTIFIER &&
           peek_kind(p, 2) == TOK_IDENTIFIER && peek_kind(p, 3) == TOK_LBRACKET;
}

/* Palavras-chave de C que o léxico NÃO reserva (só as do CDOD são
 * reservadas, ver token.h) e que por isso lexam como TOK_IDENTIFIER -
 * "return err;"/"goto cleanup;" têm exatamente a forma "IDENT IDENT ;"
 * que looks_like_bare_ident_var_decl() reconhece para tipos nominais
 * (ex: "StepResult r;") - sem essa lista, "return err_result;" (teste 10)
 * seria misparseado como VarDecl{tipo="return", nome="err_result"}. */
static bool is_c_stmt_keyword_excluded_from_bare_type(Str s) {
    static const char *excluded[] = {"return", "goto", "sizeof", "typedef"};
    for (size_t i = 0; i < sizeof(excluded) / sizeof(excluded[0]); i++) {
        if (str_eq_cstr(s, excluded[i])) return true;
    }
    return false;
}

static bool looks_like_bare_ident_var_decl(Parser *p) {
    /* "IDENT IDENT" seguido de "=" ou ";" - tipo nominal sem modificador
     * (ex: "StepResult r = ...;", teste 10). Nunca colide com definição de
     * função C (que teria "(" no lugar), mas colide com "return x;"/
     * "goto label;" - excluídos explicitamente acima. */
    if (cur_kind(p) != TOK_IDENTIFIER || peek_kind(p, 1) != TOK_IDENTIFIER) return false;
    if (peek_kind(p, 2) != TOK_ASSIGN && peek_kind(p, 2) != TOK_SEMICOLON) return false;
    if (is_c_stmt_keyword_excluded_from_bare_type(cur(p)->text)) return false;
    return true;
}

static bool looks_like_tuple_destructure(Parser *p) {
    /* "(" <inicio-de-tipo> IDENT - o nome logo após o (único token de)
     * tipo é o que distingue de um VarDecl com CDoDType tupla (que não tem
     * identificador ali, só ",", ver TupleType em grammar.ebnf). */
    if (cur_kind(p) != TOK_LPAREN) return false;
    TokenKind t1 = peek_kind(p, 1);
    bool type_start = is_type_modifier_start(t1) || t1 == TOK_PRIMITIVE_TYPE ||
                       t1 == TOK_KW_MAP || t1 == TOK_KW_STRING || t1 == TOK_IDENTIFIER;
    if (!type_start) return false;
    return peek_kind(p, 2) == TOK_IDENTIFIER;
}

static size_t skip_parallel_mod_lookahead(Parser *p) {
    size_t i = p->pos;
    if (p->tokens[i].kind != TOK_KW_PARALLEL) return i;
    i++;
    if (i < p->count && p->tokens[i].kind == TOK_LPAREN) {
        int depth = 1;
        i++;
        while (i < p->count && depth > 0) {
            if (p->tokens[i].kind == TOK_LPAREN) depth++;
            else if (p->tokens[i].kind == TOK_RPAREN) depth--;
            i++;
        }
    }
    return i;
}

/* ---- forward decls (mutuamente recursivas) -------------------------------- */

static TypeNode *parse_cdod_type(Parser *p);
static FieldNode parse_field(Parser *p);
static void parse_field_list_into(Parser *p, DynArray *out);
static Expr *parse_expression(Parser *p);
static Expr *parse_expression_primary(Parser *p);
static Expr *parse_alloc_expr(Parser *p);
static Expr *parse_intrinsic_call(Parser *p);
static Expr *parse_slice_or_index(Parser *p);
static void parse_dim_access_list(Parser *p, DynArray *out);
static DimAccess parse_dim_access(Parser *p);
static Expr *parse_member_call_expr(Parser *p);
static LambdaExprNode *try_parse_lambda(Parser *p);
static bool try_parse_field_list_tentative(Parser *p, DynArray *out);
static Expr *parse_ternary_suffix_given_operand(Parser *p, Expr *operand, int line);
static void flush_raw(Parser *p, DynArray *frags, size_t raw_start);
static void scan_fragments_expr_level(Parser *p, const TokenKind *terminators, size_t n_terms,
                                       Fragment **out_frags, size_t *out_count);
static void scan_block_level_fragments(Parser *p, bool is_toplevel, Fragment **out_frags, size_t *out_count);
static Expr *try_wrap_block_level_ternary(Parser *p, DynArray *frags, size_t raw_start, int line);
static Block *parse_block(Parser *p);
static Stmt *parse_statement(Parser *p);
static Stmt *parse_c_statement_fallback(Parser *p);
static ParallelMod *parse_parallel_mod(Parser *p);
static Stmt *parse_foreach_stmt(Parser *p);
static ForeachBinding parse_foreach_binding(Parser *p);
static Stmt *parse_apply_stmt(Parser *p);
static LambdaExprNode *parse_lambda_node_required(Parser *p);
static Stmt *parse_spawn_stmt(Parser *p);
static Stmt *parse_defer_stmt(Parser *p);
static Stmt *parse_tuple_destructure(Parser *p);
static Stmt *parse_soa_array_decl_stmt(Parser *p);
static TopLevelItem *parse_soa_array_decl_top(Parser *p);
static Stmt *parse_intrinsic_stmt(Parser *p);
static RecognizedStructDeclNode *parse_struct_body_fields(Parser *p, Str struct_name);
static TopLevelItem *parse_top_level_item(Parser *p);
static TopLevelItem *parse_c_toplevel_item(Parser *p);
static TopLevelItem *parse_import_decl(Parser *p);
static TopLevelItem *parse_import_c_decl(Parser *p);
static TopLevelItem *parse_extern_block(Parser *p);
static TopLevelItem *parse_variant_decl(Parser *p);
static Program *parse_program(Parser *p);

/* ============================================================================
 * CDoDType / FieldList
 * ========================================================================== */

static TypeNode *parse_cdod_type(Parser *p) {
    int line = cur(p)->line;
    uint32_t mods = 0;
    int dim = 0;

    while (is_type_modifier_start(cur_kind(p))) {
        TokenKind k = cur_kind(p);
        advance_tok(p);
        switch (k) {
            case TOK_KW_ERROR: mods |= TMOD_ERROR; break;
            case TOK_KW_OPTIONAL: mods |= TMOD_OPTIONAL; break;
            case TOK_KW_SOA: mods |= TMOD_SOA; break;
            case TOK_KW_BUFFER:
                mods |= TMOD_BUFFER;
                if (match(p, TOK_LPAREN)) {
                    Token *n = expect(p, TOK_INT_LITERAL, "esperado inteiro em buffer(N)");
                    if (n) dim = str_to_int(n->text);
                    expect(p, TOK_RPAREN, "esperado ')' apos dimensao de buffer");
                }
                break;
            case TOK_KW_SLICE:
                mods |= TMOD_SLICE;
                if (match(p, TOK_LPAREN)) {
                    Token *n = expect(p, TOK_INT_LITERAL, "esperado inteiro em slice(N)");
                    if (n) dim = str_to_int(n->text);
                    expect(p, TOK_RPAREN, "esperado ')' apos dimensao de slice");
                }
                break;
            default:
                break;
        }
    }

    if (cur_kind(p) == TOK_KW_MAP) {
        advance_tok(p);
        TypeNode *key = parse_cdod_type(p);
        expect(p, TOK_COMMA, "esperada ',' entre chave e valor de map");
        TypeNode *val = parse_cdod_type(p);
        return ast_new_type_map(p->arena, mods, dim, key, val, line);
    }
    if (cur_kind(p) == TOK_KW_STRING) {
        advance_tok(p);
        return ast_new_type_string(p->arena, mods, dim, line);
    }
    if (cur_kind(p) == TOK_LPAREN) {
        advance_tok(p);
        DynArray items;
        dynarray_init(&items, sizeof(TypeNode *), _Alignof(TypeNode *));
        TypeNode **first = dynarray_push(&items);
        *first = parse_cdod_type(p);
        while (match(p, TOK_COMMA)) {
            TypeNode **slot = dynarray_push(&items);
            *slot = parse_cdod_type(p);
        }
        expect(p, TOK_RPAREN, "esperado ')' fechando tupla");
        size_t n = items.count;
        TypeNode **arr = dynarray_finish(&items, p->arena);
        return ast_new_type_tuple(p->arena, mods, dim, arr, n, line);
    }
    if (cur_kind(p) == TOK_PRIMITIVE_TYPE || cur_kind(p) == TOK_IDENTIFIER) {
        Str ident = cur(p)->text;
        advance_tok(p);
        return ast_new_type_ident(p->arena, mods, dim, ident, line);
    }

    parser_error(p, cur(p)->line, cur(p)->col, "esperado um tipo CDOD");
    return ast_new_type_ident(p->arena, mods, dim, STR_LIT("<erro>"), line);
}

static FieldNode parse_field(Parser *p) {
    TypeNode *type = parse_cdod_type(p);
    Str name = {0};
    Token *n = expect_name(p, "esperado nome do campo");
    if (n) name = n->text;
    return (FieldNode){.type = type, .name = name};
}

static void parse_field_list_into(Parser *p, DynArray *out) {
    if (check(p, TOK_RPAREN)) return;
    FieldNode *f = dynarray_push(out);
    *f = parse_field(p);
    while (match(p, TOK_COMMA)) {
        FieldNode *f2 = dynarray_push(out);
        *f2 = parse_field(p);
    }
}

/* ============================================================================
 * Expressões
 * ========================================================================== */

static Expr *wrap_ident_as_expr(Parser *p, Token *id_tok) {
    Fragment *f = ARENA_NEW(p->arena, Fragment);
    f->kind = FRAG_RAW;
    f->as.raw = id_tok->text;
    return ast_new_c_expr(p->arena, f, 1, id_tok->line);
}

static Expr *parse_alloc_expr(Parser *p) {
    int line = cur(p)->line;
    advance_tok(p); /* alloc */
    expect(p, TOK_LPAREN, "esperado '(' apos alloc");
    Expr *arena_expr = parse_expression(p);
    expect(p, TOK_COMMA, "esperada ',' apos expressao da arena em alloc");
    TypeNode *type = parse_cdod_type(p);

    DynArray sizes;
    dynarray_init(&sizes, sizeof(Expr *), _Alignof(Expr *));
    while (match(p, TOK_COMMA)) {
        Expr **slot = dynarray_push(&sizes);
        *slot = parse_expression(p);
    }
    size_t n = sizes.count;
    Expr **arr = dynarray_finish(&sizes, p->arena);
    expect(p, TOK_RPAREN, "esperado ')' fechando alloc");
    return ast_new_alloc(p->arena, arena_expr, type, arr, n, line);
}

static Expr *parse_intrinsic_call(Parser *p) {
    int line = cur(p)->line;
    TokenKind kw = cur_kind(p);
    IntrinsicKind kind = intrinsic_kind_for(kw);
    advance_tok(p);
    expect(p, TOK_LPAREN, "esperado '(' apos intrinseca");

    DynArray args;
    dynarray_init(&args, sizeof(Expr *), _Alignof(Expr *));
    Str str_lit = {0};

    switch (kw) {
        case TOK_KW_LEN:
        case TOK_KW_CAP:
        case TOK_KW_WIDTH:
        case TOK_KW_HEIGHT:
        case TOK_KW_STRIDE:
        case TOK_KW_C_UNPACK: {
            Token *id = expect_name(p, "esperado identificador");
            if (id) {
                Expr **slot = dynarray_push(&args);
                *slot = wrap_ident_as_expr(p, id);
            }
            break;
        }
        case TOK_KW_C_STR: {
            expect(p, TOK_AMP, "esperado '&'");
            expect_name(p, "esperado identificador de arena");
            expect(p, TOK_COMMA, "esperada ','");
            Expr **slot = dynarray_push(&args);
            *slot = parse_expression(p);
            break;
        }
        case TOK_KW_CONCAT: {
            expect(p, TOK_AMP, "esperado '&'");
            expect_name(p, "esperado identificador de arena");
            while (match(p, TOK_COMMA)) {
                Expr **slot = dynarray_push(&args);
                *slot = parse_expression(p);
            }
            break;
        }
        case TOK_KW_FMT: {
            expect(p, TOK_AMP, "esperado '&'");
            expect_name(p, "esperado identificador de arena");
            expect(p, TOK_COMMA, "esperada ','");
            Token *s = expect(p, TOK_STRING_LITERAL, "esperada string literal");
            if (s) str_lit = s->text;
            while (match(p, TOK_COMMA)) {
                Expr **slot = dynarray_push(&args);
                *slot = parse_expression(p);
            }
            break;
        }
        case TOK_KW_PRINT: {
            Token *s = expect(p, TOK_STRING_LITERAL, "esperada string literal");
            if (s) str_lit = s->text;
            while (match(p, TOK_COMMA)) {
                Expr **slot = dynarray_push(&args);
                *slot = parse_expression(p);
            }
            break;
        }
        default:
            break;
    }

    expect(p, TOK_RPAREN, "esperado ')' fechando intrinseca");
    size_t n = args.count;
    Expr **arr = dynarray_finish(&args, p->arena);
    return ast_new_intrinsic_call(p->arena, kind, arr, n, str_lit, line);
}

static DimAccess parse_dim_access(Parser *p) {
    if (check(p, TOK_COLON)) {
        advance_tok(p);
        if (check(p, TOK_COMMA) || check(p, TOK_RBRACKET)) {
            return (DimAccess){.kind = DA_FULL, .lo = NULL, .hi = NULL};
        }
        Expr *hi = parse_expression(p);
        return (DimAccess){.kind = DA_RANGE, .lo = NULL, .hi = hi};
    }
    Expr *first = parse_expression(p);
    if (match(p, TOK_COLON)) {
        if (check(p, TOK_COMMA) || check(p, TOK_RBRACKET)) {
            return (DimAccess){.kind = DA_RANGE, .lo = first, .hi = NULL};
        }
        Expr *hi = parse_expression(p);
        return (DimAccess){.kind = DA_RANGE, .lo = first, .hi = hi};
    }
    return (DimAccess){.kind = DA_INDEX, .lo = first, .hi = NULL};
}

static void parse_dim_access_list(Parser *p, DynArray *out) {
    DimAccess *first = dynarray_push(out);
    *first = parse_dim_access(p);
    while (match(p, TOK_COMMA)) {
        DimAccess *next = dynarray_push(out);
        *next = parse_dim_access(p);
    }
}

static Expr *parse_slice_or_index(Parser *p) {
    int line = cur(p)->line;
    Str base = cur(p)->text;
    advance_tok(p); /* identificador */
    advance_tok(p); /* '[' */

    DynArray dims;
    dynarray_init(&dims, sizeof(DimAccess), _Alignof(DimAccess));
    parse_dim_access_list(p, &dims);
    expect(p, TOK_RBRACKET, "esperado ']' fechando indexacao");

    size_t n = dims.count;
    DimAccess *arr = dynarray_finish(&dims, p->arena);
    return ast_new_slice_or_index(p->arena, base, arr, n, line);
}

static Expr *parse_member_call_expr(Parser *p) {
    int line = cur(p)->line;
    Str object = cur(p)->text;
    advance_tok(p); /* identificador */
    advance_tok(p); /* '.' */
    Str member = cur(p)->text;
    advance_tok(p); /* identificador */
    advance_tok(p); /* '(' */

    size_t start = p->pos;
    int depth = 0;
    while (!at_eof(p)) {
        TokenKind k = cur_kind(p);
        if (depth == 0 && k == TOK_RPAREN) break;
        if (k == TOK_LPAREN || k == TOK_LBRACE || k == TOK_LBRACKET) depth++;
        else if (k == TOK_RPAREN || k == TOK_RBRACE || k == TOK_RBRACKET) {
            if (depth > 0) depth--;
        }
        advance_tok(p);
    }
    Str raw_args = {0};
    if (p->pos > start) raw_args = token_span(&p->tokens[start], &p->tokens[p->pos - 1]);
    expect(p, TOK_RPAREN, "esperado ')' fechando chamada");
    return ast_new_member_call(p->arena, object, member, raw_args, line);
}

static bool try_parse_field_list_tentative(Parser *p, DynArray *out) {
    for (;;) {
        if (!is_definite_type_start(p) && cur_kind(p) != TOK_IDENTIFIER) return false;
        size_t before = p->pos;
        TypeNode *type = parse_cdod_type(p);
        if (cur_kind(p) != TOK_IDENTIFIER) {
            p->pos = before;
            return false;
        }
        Str name = cur(p)->text;
        advance_tok(p);
        FieldNode *f = dynarray_push(out);
        *f = (FieldNode){.type = type, .name = name};
        if (!match(p, TOK_COMMA)) break;
    }
    return true;
}

/* Um LambdaExpr NUNCA aparece logo depois de um identificador cru sem
 * operador no meio - "nome(Tipo campo){...}" e sempre uma definicao (ou
 * chamada-com-bloco, inexistente em C) de funcao comum, nunca um lambda
 * em posicao de expressao (que so aparece apos "=", ",", "(", inicio de
 * statement etc). Sem essa checagem, "static float sigmoid(float z) {
 * ... }" (uma funcao C pura, parametro tipado nomeado seguido de corpo)
 * bate exatamente na mesma forma de token que um lambda e seria
 * erroneamente reconhecido como tal. */
static bool lparen_could_start_lambda(Parser *p) {
    if (p->pos == 0) return true;
    return p->tokens[p->pos - 1].kind != TOK_IDENTIFIER;
}

static LambdaExprNode *try_parse_lambda(Parser *p) {
    /* assume cur == '(' */
    size_t saved = p->pos;
    int line = cur(p)->line;
    advance_tok(p); /* '(' */

    DynArray params;
    dynarray_init(&params, sizeof(FieldNode), _Alignof(FieldNode));
    if (!check(p, TOK_RPAREN)) {
        bool ok = try_parse_field_list_tentative(p, &params);
        if (!ok) {
            free(params.items);
            p->pos = saved;
            return NULL;
        }
    }
    if (!check(p, TOK_RPAREN)) {
        free(params.items);
        p->pos = saved;
        return NULL;
    }
    advance_tok(p); /* ')' */
    if (!check(p, TOK_LBRACE)) {
        free(params.items);
        p->pos = saved;
        return NULL;
    }

    Block *body = parse_block(p);
    size_t n = params.count;
    FieldNode *arr = dynarray_finish(&params, p->arena);
    return ast_new_lambda_node(p->arena, arr, n, body, line);
}

static Expr *parse_ternary_suffix_given_operand(Parser *p, Expr *operand, int line) {
    /* '?' já consumido pelo chamador */
    Expr *success = NULL;
    if (!check(p, TOK_COLON) && !check(p, TOK_SEMICOLON) && !check(p, TOK_RPAREN) &&
        !check(p, TOK_COMMA) && !check(p, TOK_RBRACKET) && !at_eof(p)) {
        success = parse_expression(p);
    }
    Expr *fallback = NULL;
    if (match(p, TOK_COLON)) {
        fallback = parse_expression(p);
    }
    return ast_new_tagged_ternary(p->arena, operand, success, fallback, line);
}

static void flush_raw(Parser *p, DynArray *frags, size_t raw_start) {
    if (p->pos > raw_start) {
        Fragment *f = dynarray_push(frags);
        f->kind = FRAG_RAW;
        f->as.raw = token_span(&p->tokens[raw_start], &p->tokens[p->pos - 1]);
    }
}

static bool is_expr_level_trigger(Parser *p) {
    TokenKind k = cur_kind(p);
    if (k == TOK_KW_ALLOC || is_intrinsic_call_kw(k)) return true;
    if (k == TOK_IDENTIFIER && peek_kind(p, 1) == TOK_LBRACKET) return true;
    if (k == TOK_IDENTIFIER && peek_kind(p, 1) == TOK_DOT && peek_kind(p, 2) == TOK_IDENTIFIER &&
        peek_kind(p, 3) == TOK_LPAREN)
        return true;
    return false;
}

static Expr *dispatch_expr_level_trigger(Parser *p) {
    TokenKind k = cur_kind(p);
    if (k == TOK_KW_ALLOC) return parse_alloc_expr(p);
    if (is_intrinsic_call_kw(k)) return parse_intrinsic_call(p);
    if (k == TOK_IDENTIFIER && peek_kind(p, 1) == TOK_DOT) return parse_member_call_expr(p);
    return parse_slice_or_index(p);
}

static void scan_fragments_expr_level(Parser *p, const TokenKind *terminators, size_t n_terms,
                                       Fragment **out_frags, size_t *out_count) {
    DynArray frags;
    dynarray_init(&frags, sizeof(Fragment), _Alignof(Fragment));
    int depth = 0;
    size_t raw_start = p->pos;

    for (;;) {
        if (at_eof(p)) {
            flush_raw(p, &frags, raw_start);
            break;
        }
        TokenKind k = cur_kind(p);

        if (depth == 0) {
            if (k == TOK_QUESTION) {
                flush_raw(p, &frags, raw_start);
                break;
            }
            bool is_term = false;
            for (size_t i = 0; i < n_terms; i++) {
                if (k == terminators[i]) {
                    is_term = true;
                    break;
                }
            }
            if (is_term) {
                flush_raw(p, &frags, raw_start);
                break;
            }
        }

        if (is_expr_level_trigger(p)) {
            flush_raw(p, &frags, raw_start);
            Expr *e = dispatch_expr_level_trigger(p);
            Fragment *f = dynarray_push(&frags);
            f->kind = FRAG_EXPR;
            f->as.expr = e;
            raw_start = p->pos;
            continue;
        }
        if (k == TOK_LPAREN && lparen_could_start_lambda(p)) {
            size_t saved = p->pos;
            LambdaExprNode *lam = try_parse_lambda(p);
            if (lam) {
                /* ver mesma nota em scan_block_level_fragments */
                size_t after = p->pos;
                p->pos = saved;
                flush_raw(p, &frags, raw_start);
                p->pos = after;
                Expr *e = ast_new_lambda_expr(p->arena, lam, lam->line);
                Fragment *f = dynarray_push(&frags);
                f->kind = FRAG_EXPR;
                f->as.expr = e;
                raw_start = p->pos;
                continue;
            }
            p->pos = saved;
        }

        if (k == TOK_LPAREN || k == TOK_LBRACE || k == TOK_LBRACKET) depth++;
        else if (k == TOK_RPAREN || k == TOK_RBRACE || k == TOK_RBRACKET) {
            if (depth > 0) depth--;
        }
        advance_tok(p);
    }

    *out_frags = dynarray_finish(&frags, p->arena);
    *out_count = frags.count;
}

static Expr *parse_expression_primary(Parser *p) {
    int line = cur(p)->line;
    TokenKind k = cur_kind(p);

    if (k == TOK_KW_ALLOC) return parse_alloc_expr(p);
    if (is_intrinsic_call_kw(k)) return parse_intrinsic_call(p);
    if (k == TOK_IDENTIFIER && peek_kind(p, 1) == TOK_LBRACKET) return parse_slice_or_index(p);
    if (k == TOK_IDENTIFIER && peek_kind(p, 1) == TOK_DOT && peek_kind(p, 2) == TOK_IDENTIFIER &&
        peek_kind(p, 3) == TOK_LPAREN)
        return parse_member_call_expr(p);
    if (k == TOK_LPAREN) {
        size_t saved = p->pos;
        LambdaExprNode *lam = try_parse_lambda(p);
        if (lam) return ast_new_lambda_expr(p->arena, lam, lam->line);
        p->pos = saved;
    }

    static const TokenKind terms[] = {TOK_SEMICOLON, TOK_COMMA, TOK_RPAREN, TOK_COLON, TOK_RBRACKET};
    Fragment *frags;
    size_t n;
    scan_fragments_expr_level(p, terms, sizeof(terms) / sizeof(terms[0]), &frags, &n);
    return ast_new_c_expr(p->arena, frags, n, line);
}

static Expr *parse_expression(Parser *p) {
    int line = cur(p)->line;
    Expr *base = parse_expression_primary(p);
    if (check(p, TOK_QUESTION)) {
        advance_tok(p);
        return parse_ternary_suffix_given_operand(p, base, line);
    }
    return base;
}

/* ============================================================================
 * Varredura crua em nível de bloco (TopLevelItem / Statement) - permite
 * pegar construtos CDOD em qualquer profundidade dentro de if/while/for/
 * switch/do, já que "{" sempre reabre recursivamente como Block. ---------- */

static Expr *try_wrap_block_level_ternary(Parser *p, DynArray *frags, size_t raw_start, int line) {
    size_t question_pos = p->pos; /* cur(p) == '?' */
    if (question_pos == raw_start) return NULL;

    int depth = 0;
    size_t eq_pos = (size_t)-1;
    for (size_t i = raw_start; i < question_pos; i++) {
        TokenKind k = p->tokens[i].kind;
        if (k == TOK_LPAREN || k == TOK_LBRACKET || k == TOK_LBRACE) depth++;
        else if (k == TOK_RPAREN || k == TOK_RBRACKET || k == TOK_RBRACE) {
            if (depth > 0) depth--;
        } else if (depth == 0 && k == TOK_ASSIGN) {
            eq_pos = i;
        }
    }

    size_t operand_start = raw_start;
    if (eq_pos != (size_t)-1) {
        Fragment *f = dynarray_push(frags);
        f->kind = FRAG_RAW;
        f->as.raw = token_span(&p->tokens[raw_start], &p->tokens[eq_pos]);
        operand_start = eq_pos + 1;
    }
    if (operand_start >= question_pos) return NULL;

    Fragment *opf = ARENA_NEW(p->arena, Fragment);
    opf->kind = FRAG_RAW;
    opf->as.raw = token_span(&p->tokens[operand_start], &p->tokens[question_pos - 1]);
    Expr *operand = ast_new_c_expr(p->arena, opf, 1, p->tokens[operand_start].line);

    advance_tok(p); /* consome '?' */
    return parse_ternary_suffix_given_operand(p, operand, line);
}

static void scan_block_level_fragments(Parser *p, bool is_toplevel, Fragment **out_frags, size_t *out_count) {
    DynArray frags;
    dynarray_init(&frags, sizeof(Fragment), _Alignof(Fragment));
    int depth = 0;
    size_t raw_start = p->pos;

    for (;;) {
        if (at_eof(p)) {
            flush_raw(p, &frags, raw_start);
            break;
        }
        TokenKind k = cur_kind(p);

        if (depth == 0 && k == TOK_RBRACE) {
            flush_raw(p, &frags, raw_start);
            break;
        }
        if (depth == 0 && k == TOK_SEMICOLON) {
            advance_tok(p);
            flush_raw(p, &frags, raw_start);
            break;
        }
        if (depth == 0 && k == TOK_LBRACE) {
            bool is_initializer = p->pos > 0 && p->tokens[p->pos - 1].kind == TOK_ASSIGN;
            if (is_initializer) {
                skip_balanced_braces(p);
                continue;
            }
            flush_raw(p, &frags, raw_start);
            Block *nested = parse_block(p);
            Fragment *f = dynarray_push(&frags);
            f->kind = FRAG_BLOCK;
            f->as.block = nested;
            raw_start = p->pos;
            if (is_toplevel) {
                if (check(p, TOK_SEMICOLON)) {
                    advance_tok(p);
                    flush_raw(p, &frags, raw_start);
                }
            }
            break;
        }

        if (is_expr_level_trigger(p)) {
            flush_raw(p, &frags, raw_start);
            Expr *e = dispatch_expr_level_trigger(p);
            Fragment *f = dynarray_push(&frags);
            f->kind = FRAG_EXPR;
            f->as.expr = e;
            raw_start = p->pos;
            continue;
        }
        if (k == TOK_LPAREN && lparen_could_start_lambda(p)) {
            size_t saved = p->pos;
            LambdaExprNode *lam = try_parse_lambda(p);
            if (lam) {
                /* try_parse_lambda ja avancou p->pos pro fim do lambda (nao
                   desfaz em caso de sucesso) - rebobina pra "saved" so pra
                   flush_raw fechar o fragmento raw ANTERIOR sem incluir o
                   texto do proprio lambda, depois retoma a posicao real */
                size_t after = p->pos;
                p->pos = saved;
                flush_raw(p, &frags, raw_start);
                p->pos = after;
                Expr *e = ast_new_lambda_expr(p->arena, lam, lam->line);
                Fragment *f = dynarray_push(&frags);
                f->kind = FRAG_EXPR;
                f->as.expr = e;
                raw_start = p->pos;
                continue;
            }
            p->pos = saved;
        }
        if (depth == 0 && k == TOK_QUESTION) {
            Expr *ternary = try_wrap_block_level_ternary(p, &frags, raw_start, cur(p)->line);
            if (ternary) {
                Fragment *f = dynarray_push(&frags);
                f->kind = FRAG_EXPR;
                f->as.expr = ternary;
                raw_start = p->pos;
                continue;
            }
        }

        if (k == TOK_LPAREN || k == TOK_LBRACKET || k == TOK_LBRACE) depth++;
        else if (k == TOK_RPAREN || k == TOK_RBRACKET || k == TOK_RBRACE) {
            if (depth > 0) depth--;
        }
        advance_tok(p);
    }

    *out_frags = dynarray_finish(&frags, p->arena);
    *out_count = frags.count;
}

/* ============================================================================
 * Statements
 * ========================================================================== */

static Block *parse_block(Parser *p) {
    int line = cur(p)->line;
    expect(p, TOK_LBRACE, "esperado '{'");

    DynArray items;
    dynarray_init(&items, sizeof(Stmt *), _Alignof(Stmt *));
    while (!check(p, TOK_RBRACE) && !at_eof(p)) {
        size_t before = p->pos;
        Stmt *s = parse_statement(p);
        if (!s) s = parse_c_statement_fallback(p);
        if (s) {
            Stmt **slot = dynarray_push(&items);
            *slot = s;
        }
        if (p->pos == before) advance_tok(p); /* salvaguarda anti-loop-infinito */
    }
    expect(p, TOK_RBRACE, "esperado '}' fechando bloco");

    size_t n = items.count;
    Stmt **arr = dynarray_finish(&items, p->arena);
    return ast_new_block(p->arena, arr, n, line);
}

static ParallelMod *parse_parallel_mod(Parser *p) {
    if (!match(p, TOK_KW_PARALLEL)) return NULL;
    bool has_reduce = false;
    Str op = {0}, var = {0};
    if (match(p, TOK_LPAREN)) {
        expect(p, TOK_KW_REDUCE, "esperado 'reduce'");
        expect(p, TOK_COLON, "esperado ':'");
        Token *opt = advance_tok(p);
        op = opt->text;
        Token *v = expect_name(p, "esperado identificador da variavel de reducao");
        if (v) var = v->text;
        has_reduce = true;
        expect(p, TOK_RPAREN, "esperado ')' fechando reduce");
    }
    return ast_new_parallel_mod(p->arena, has_reduce, op, var);
}

static ForeachBinding parse_foreach_binding(Parser *p) {
    if (check(p, TOK_LPAREN)) {
        advance_tok(p);
        DynArray items;
        dynarray_init(&items, sizeof(FieldNode), _Alignof(FieldNode));
        parse_field_list_into(p, &items);
        expect(p, TOK_RPAREN, "esperado ')' fechando tupla de foreach");
        size_t n = items.count;
        FieldNode *arr = dynarray_finish(&items, p->arena);
        ForeachBinding b;
        b.kind = FE_TUPLE;
        b.as.tuple.items = arr;
        b.as.tuple.count = n;
        return b;
    }
    TypeNode *type = parse_cdod_type(p);
    bool is_ptr = match(p, TOK_STAR);
    Token *name = expect_name(p, "esperado nome no binding do foreach");
    ForeachBinding b;
    b.kind = FE_SIMPLE;
    b.as.simple.type = type;
    b.as.simple.is_ptr = is_ptr;
    b.as.simple.name = name ? name->text : (Str){0};
    return b;
}

static Stmt *parse_foreach_stmt(Parser *p) {
    int line = cur(p)->line;
    ParallelMod *pm = parse_parallel_mod(p);
    expect(p, TOK_KW_FOREACH, "esperado 'foreach'");
    expect(p, TOK_LPAREN, "esperado '(' apos foreach");
    ForeachBinding binding = parse_foreach_binding(p);
    expect(p, TOK_COLON, "esperado ':' em foreach");
    Expr *collection = parse_expression(p);
    expect(p, TOK_RPAREN, "esperado ')' fechando foreach");
    Block *body = parse_block(p);
    return ast_new_foreach(p->arena, pm, binding, collection, body, line);
}

static LambdaExprNode *parse_lambda_node_required(Parser *p) {
    int line = cur(p)->line;
    expect(p, TOK_LPAREN, "esperado '(' do lambda");
    DynArray params;
    dynarray_init(&params, sizeof(FieldNode), _Alignof(FieldNode));
    parse_field_list_into(p, &params);
    expect(p, TOK_RPAREN, "esperado ')' fechando parametros do lambda");
    Block *body = parse_block(p);
    size_t n = params.count;
    FieldNode *arr = dynarray_finish(&params, p->arena);
    return ast_new_lambda_node(p->arena, arr, n, body, line);
}

static Stmt *parse_apply_stmt(Parser *p) {
    int line = cur(p)->line;
    ParallelMod *pm = parse_parallel_mod(p);
    expect(p, TOK_KW_APPLY, "esperado 'apply'");
    expect(p, TOK_LPAREN, "esperado '(' apos apply");
    Expr *collection = parse_expression(p);
    expect(p, TOK_COMMA, "esperada ',' em apply");
    LambdaExprNode *lambda = parse_lambda_node_required(p);
    expect(p, TOK_RPAREN, "esperado ')' fechando apply");
    expect(p, TOK_SEMICOLON, "esperado ';' apos apply");
    return ast_new_apply_stmt(p->arena, pm, collection, lambda, line);
}

static Stmt *parse_spawn_stmt(Parser *p) {
    int line = cur(p)->line;
    expect(p, TOK_KW_SPAWN, "esperado 'spawn'");
    Block *body = parse_block(p);
    return ast_new_spawn_stmt(p->arena, body, line);
}

static Stmt *parse_defer_stmt(Parser *p) {
    int line = cur(p)->line;
    expect(p, TOK_KW_DEFER, "esperado 'defer'");

    Expr *target = NULL;
    if (match(p, TOK_LPAREN)) {
        target = parse_expression(p);
        expect(p, TOK_RPAREN, "esperado ')' fechando alvo do defer");
    }

    if (match(p, TOK_SEMICOLON)) {
        return ast_new_defer_empty(p->arena, target, line);
    }
    if (check(p, TOK_LBRACE)) {
        Block *block = parse_block(p);
        return ast_new_defer_block(p->arena, target, block, line);
    }
    Stmt *inner = parse_statement(p);
    if (!inner) inner = parse_c_statement_fallback(p);
    return ast_new_defer_stmt_body(p->arena, target, inner, line);
}

static Stmt *parse_tuple_destructure(Parser *p) {
    int line = cur(p)->line;
    expect(p, TOK_LPAREN, "esperado '('");
    DynArray items;
    dynarray_init(&items, sizeof(FieldNode), _Alignof(FieldNode));
    parse_field_list_into(p, &items);
    expect(p, TOK_RPAREN, "esperado ')'");
    expect(p, TOK_ASSIGN, "esperado '=' em desestruturacao de tupla");
    Expr *rhs = parse_expression(p);
    expect(p, TOK_SEMICOLON, "esperado ';'");
    size_t n = items.count;
    FieldNode *arr = dynarray_finish(&items, p->arena);
    return ast_new_tuple_destructure(p->arena, arr, n, rhs, line);
}

typedef struct {
    Str type_name;
    Str name;
    int count;
} SoaArrayFields;

static SoaArrayFields parse_soa_array_fields(Parser *p) {
    expect(p, TOK_KW_SOA, "esperado 'soa'");
    Token *type_tok = expect_name(p, "esperado nome do tipo em soa array");
    Token *name_tok = expect_name(p, "esperado nome da variavel em soa array");
    expect(p, TOK_LBRACKET, "esperado '[' em soa array");
    Token *n_tok = expect(p, TOK_INT_LITERAL, "esperado tamanho em soa array");
    expect(p, TOK_RBRACKET, "esperado ']'");
    expect(p, TOK_SEMICOLON, "esperado ';'");
    SoaArrayFields f;
    f.type_name = type_tok ? type_tok->text : (Str){0};
    f.name = name_tok ? name_tok->text : (Str){0};
    f.count = n_tok ? str_to_int(n_tok->text) : 0;
    return f;
}

static Stmt *parse_soa_array_decl_stmt(Parser *p) {
    int line = cur(p)->line;
    SoaArrayFields f = parse_soa_array_fields(p);
    return ast_new_soa_array_stmt(p->arena, f.type_name, f.name, f.count, line);
}

static TopLevelItem *parse_soa_array_decl_top(Parser *p) {
    int line = cur(p)->line;
    SoaArrayFields f = parse_soa_array_fields(p);
    return ast_new_soa_array_top(p->arena, f.type_name, f.name, f.count, line);
}

static Stmt *parse_intrinsic_stmt(Parser *p) {
    int line = cur(p)->line;
    TokenKind kw = cur_kind(p);
    advance_tok(p);
    expect(p, TOK_LPAREN, "esperado '(' apos intrinseca");

    IntrinsicStmtKind kind = INTRINSIC_STMT_CLEAR;
    Str target = {0}, second = {0};
    Expr *value = NULL;

    switch (kw) {
        case TOK_KW_CLEAR: {
            kind = INTRINSIC_STMT_CLEAR;
            expect(p, TOK_AMP, "esperado '&'");
            Token *t = expect_name(p, "esperado identificador");
            if (t) target = t->text;
            break;
        }
        case TOK_KW_POP: {
            kind = INTRINSIC_STMT_POP;
            expect(p, TOK_AMP, "esperado '&'");
            Token *t = expect_name(p, "esperado identificador");
            if (t) target = t->text;
            break;
        }
        case TOK_KW_SWAP_REMOVE: {
            kind = INTRINSIC_STMT_SWAP_REMOVE;
            expect(p, TOK_AMP, "esperado '&'");
            Token *t = expect_name(p, "esperado identificador");
            if (t) target = t->text;
            expect(p, TOK_COMMA, "esperada ','");
            value = parse_expression(p);
            break;
        }
        case TOK_KW_RESIZE:
        case TOK_KW_RESERVE:
        case TOK_KW_PUSH:
        case TOK_KW_PUSH_STR: {
            kind = kw == TOK_KW_RESIZE    ? INTRINSIC_STMT_RESIZE
                   : kw == TOK_KW_RESERVE ? INTRINSIC_STMT_RESERVE
                   : kw == TOK_KW_PUSH    ? INTRINSIC_STMT_PUSH
                                          : INTRINSIC_STMT_PUSH_STR;
            expect(p, TOK_AMP, "esperado '&'");
            Token *t1 = expect_name(p, "esperado identificador");
            if (t1) target = t1->text;
            expect(p, TOK_COMMA, "esperada ','");
            expect(p, TOK_AMP, "esperado '&'");
            Token *t2 = expect_name(p, "esperado identificador");
            if (t2) second = t2->text;
            expect(p, TOK_COMMA, "esperada ','");
            value = parse_expression(p);
            break;
        }
        default:
            break;
    }

    expect(p, TOK_RPAREN, "esperado ')' fechando intrinseca");
    expect(p, TOK_SEMICOLON, "esperado ';'");
    return ast_new_intrinsic_stmt(p->arena, kind, target, second, value, line);
}

static Stmt *parse_statement(Parser *p) {
    if (check(p, TOK_RBRACE)) return NULL;

    TokenKind k = cur_kind(p);
    size_t after_parallel = skip_parallel_mod_lookahead(p);
    TokenKind after_parallel_kind = p->tokens[after_parallel].kind;

    if (k == TOK_KW_FOREACH || (k == TOK_KW_PARALLEL && after_parallel_kind == TOK_KW_FOREACH))
        return parse_foreach_stmt(p);
    if (k == TOK_KW_APPLY || (k == TOK_KW_PARALLEL && after_parallel_kind == TOK_KW_APPLY))
        return parse_apply_stmt(p);
    if (k == TOK_KW_SPAWN) return parse_spawn_stmt(p);
    if (k == TOK_KW_DEFER) return parse_defer_stmt(p);
    if (is_intrinsic_stmt_kw(k)) return parse_intrinsic_stmt(p);
    if (looks_like_soa_array_decl(p)) return parse_soa_array_decl_stmt(p);
    if (looks_like_tuple_destructure(p)) return parse_tuple_destructure(p);

    if (is_definite_type_start(p) || looks_like_bare_ident_var_decl(p)) {
        size_t saved = p->pos;
        int line = cur(p)->line;
        TypeNode *type = parse_cdod_type(p);
        bool is_ptr = match(p, TOK_STAR);
        if (check(p, TOK_IDENTIFIER) &&
            (peek_kind(p, 1) == TOK_ASSIGN || peek_kind(p, 1) == TOK_SEMICOLON)) {
            Str name = cur(p)->text;
            advance_tok(p);
            Expr *init = NULL;
            if (match(p, TOK_ASSIGN)) init = parse_expression(p);
            expect(p, TOK_SEMICOLON, "esperado ';' apos declaracao de variavel");
            VarDeclNode *vd = ast_new_var_decl(p->arena, type, is_ptr, name, init, line);
            return ast_new_var_decl_stmt(p->arena, vd, line);
        }
        p->pos = saved;
    }

    return NULL;
}

static Stmt *parse_c_statement_fallback(Parser *p) {
    int line = cur(p)->line;
    Fragment *frags;
    size_t n;
    scan_block_level_fragments(p, /*is_toplevel=*/false, &frags, &n);
    if (n == 0) return NULL;
    return ast_new_c_stmt(p->arena, frags, n, line);
}

/* ============================================================================
 * TopLevelItem
 * ========================================================================== */

static TopLevelItem *parse_import_decl(Parser *p) {
    int line = cur(p)->line;
    expect(p, TOK_KW_IMPORT, "esperado 'import'");
    Token *mod = expect(p, TOK_STRING_LITERAL, "esperada string literal do modulo");
    Str module_lit = mod ? unquote(mod->text) : (Str){0};
    Str alias = {0};
    if (match(p, TOK_KW_AS)) {
        Token *a = expect_name(p, "esperado alias apos 'as'");
        if (a) alias = a->text;
    }
    expect(p, TOK_SEMICOLON, "esperado ';'");
    return ast_new_import_decl(p->arena, module_lit, alias, line);
}

static TopLevelItem *parse_import_c_decl(Parser *p) {
    int line = cur(p)->line;
    expect(p, TOK_KW_IMPORT_C, "esperado 'import_c'");
    bool angled = false;
    Str header = {0};
    if (match(p, TOK_LT)) {
        angled = true;
        size_t start = p->pos;
        while (!check(p, TOK_GT) && !at_eof(p)) advance_tok(p);
        if (p->pos > start) header = token_span(&p->tokens[start], &p->tokens[p->pos - 1]);
        expect(p, TOK_GT, "esperado '>' fechando nome de header");
    } else {
        Token *s = expect(p, TOK_STRING_LITERAL, "esperado nome de header");
        if (s) header = unquote(s->text);
    }
    expect(p, TOK_SEMICOLON, "esperado ';'");
    return ast_new_import_c(p->arena, angled, header, line);
}

static TopLevelItem *parse_extern_block(Parser *p) {
    int line = cur(p)->line;
    expect(p, TOK_KW_EXTERN, "esperado 'extern'");
    expect(p, TOK_LBRACE, "esperado '{'");

    DynArray items;
    dynarray_init(&items, sizeof(ExternItemNode), _Alignof(ExternItemNode));
    while (!check(p, TOK_RBRACE) && !at_eof(p)) {
        size_t before = p->pos; /* salvaguarda anti-loop-infinito */
        if (match(p, TOK_KW_TYPE)) {
            Token *n = expect_name(p, "esperado nome do tipo");
            expect(p, TOK_SEMICOLON, "esperado ';'");
            ExternItemNode *item = dynarray_push(&items);
            *item = (ExternItemNode){.kind = EXTERN_TYPE, .name = n ? n->text : (Str){0}, .raw_sig = {0}};
        } else {
            size_t start = p->pos;
            Str name = {0};
            int depth = 0;
            Token *last_ident = NULL;
            while (!at_eof(p)) {
                TokenKind k = cur_kind(p);
                if (depth == 0 && k == TOK_SEMICOLON) break;
                if (depth == 0 && k == TOK_LPAREN && last_ident && name.len == 0) {
                    name = last_ident->text;
                }
                if (k == TOK_IDENTIFIER) last_ident = cur(p);
                if (k == TOK_LPAREN || k == TOK_LBRACKET || k == TOK_LBRACE) depth++;
                else if (k == TOK_RPAREN || k == TOK_RBRACKET || k == TOK_RBRACE) {
                    if (depth > 0) depth--;
                }
                advance_tok(p);
            }
            Str raw_sig = {0};
            if (p->pos > start) raw_sig = token_span(&p->tokens[start], &p->tokens[p->pos - 1]);
            expect(p, TOK_SEMICOLON, "esperado ';'");
            ExternItemNode *item = dynarray_push(&items);
            *item = (ExternItemNode){.kind = EXTERN_FUNC, .name = name, .raw_sig = raw_sig};
        }
        if (p->pos == before) advance_tok(p);
    }
    expect(p, TOK_RBRACE, "esperado '}' fechando extern");

    size_t n = items.count;
    ExternItemNode *arr = dynarray_finish(&items, p->arena);
    return ast_new_extern_block(p->arena, arr, n, line);
}

static TopLevelItem *parse_variant_decl(Parser *p) {
    int line = cur(p)->line;
    expect(p, TOK_KW_VARIANT, "esperado 'variant'");
    Token *name_tok = expect_name(p, "esperado nome do variant");
    Str name = name_tok ? name_tok->text : (Str){0};
    expect(p, TOK_LBRACE, "esperado '{'");

    DynArray cases;
    dynarray_init(&cases, sizeof(VariantCaseNode), _Alignof(VariantCaseNode));
    while (!check(p, TOK_RBRACE) && !at_eof(p)) {
        size_t before = p->pos; /* salvaguarda anti-loop-infinito */
        Token *case_name_tok = expect_name(p, "esperado nome do caso");
        Str case_name = case_name_tok ? case_name_tok->text : (Str){0};
        expect(p, TOK_LPAREN, "esperado '('");
        DynArray fields;
        dynarray_init(&fields, sizeof(FieldNode), _Alignof(FieldNode));
        parse_field_list_into(p, &fields);
        expect(p, TOK_RPAREN, "esperado ')'");
        expect(p, TOK_SEMICOLON, "esperado ';'");
        size_t fn = fields.count;
        FieldNode *farr = dynarray_finish(&fields, p->arena);
        VariantCaseNode *vc = dynarray_push(&cases);
        *vc = (VariantCaseNode){.name = case_name, .fields = farr, .field_count = fn};
        if (p->pos == before) advance_tok(p);
    }
    expect(p, TOK_RBRACE, "esperado '}' fechando variant");

    size_t n = cases.count;
    VariantCaseNode *arr = dynarray_finish(&cases, p->arena);
    return ast_new_variant(p->arena, name, arr, n, line);
}

static RecognizedStructDeclNode *parse_struct_body_fields(Parser *p, Str struct_name) {
    expect(p, TOK_LBRACE, "esperado '{'");

    DynArray fields;
    dynarray_init(&fields, sizeof(RecognizedStructFieldNode), _Alignof(RecognizedStructFieldNode));

    while (!check(p, TOK_RBRACE) && !at_eof(p)) {
        Token *type_tok = advance_tok(p);
        while (check(p, TOK_STAR)) advance_tok(p); /* ponteiros ignorados no reconhecimento */
        if (!check(p, TOK_IDENTIFIER)) {
            synchronize_to_semicolon_or_rbrace(p);
            continue;
        }
        for (;;) {
            Token *field_tok = expect_name(p, "esperado nome de campo");
            if (field_tok) {
                RecognizedStructFieldNode *slot = dynarray_push(&fields);
                slot->type = type_tok->text;
                slot->field = field_tok->text;
            }
            if (!match(p, TOK_COMMA)) break;
        }
        expect(p, TOK_SEMICOLON, "esperado ';' apos campo de struct");
    }
    expect(p, TOK_RBRACE, "esperado '}' fechando struct");

    RecognizedStructDeclNode *rec = ARENA_NEW(p->arena, RecognizedStructDeclNode);
    rec->name = struct_name;
    size_t n = fields.count;
    rec->fields = dynarray_finish(&fields, p->arena);
    rec->field_count = n;
    return rec;
}

static TopLevelItem *parse_c_toplevel_item(Parser *p) {
    int line = cur(p)->line;

    if (ident_text_is(cur(p), "struct") && peek_kind(p, 1) == TOK_IDENTIFIER && peek_kind(p, 2) == TOK_LBRACE) {
        size_t start = p->pos;
        advance_tok(p); /* struct */
        Token *name_tok = advance_tok(p);
        RecognizedStructDeclNode *rec = parse_struct_body_fields(p, name_tok->text);
        if (check(p, TOK_SEMICOLON)) advance_tok(p);
        Fragment *f = ARENA_NEW(p->arena, Fragment);
        f->kind = FRAG_RAW;
        f->as.raw = token_span(&p->tokens[start], &p->tokens[p->pos - 1]);
        TopLevelItem *item = ast_new_c_toplevel(p->arena, f, 1, line);
        item->as.c_toplevel->rec_struct = rec;
        return item;
    }

    if ((ident_text_is(cur(p), "enum") || ident_text_is(cur(p), "union")) &&
        (peek_kind(p, 1) == TOK_LBRACE || (peek_kind(p, 1) == TOK_IDENTIFIER && peek_kind(p, 2) == TOK_LBRACE))) {
        size_t start = p->pos;
        advance_tok(p); /* enum/union */
        if (check(p, TOK_IDENTIFIER)) advance_tok(p);
        skip_balanced_braces(p);
        if (check(p, TOK_SEMICOLON)) advance_tok(p);
        Fragment *f = ARENA_NEW(p->arena, Fragment);
        f->kind = FRAG_RAW;
        f->as.raw = token_span(&p->tokens[start], &p->tokens[p->pos - 1]);
        return ast_new_c_toplevel(p->arena, f, 1, line);
    }

    Fragment *frags;
    size_t n;
    scan_block_level_fragments(p, /*is_toplevel=*/true, &frags, &n);
    if (n == 0) {
        parser_error(p, cur(p)->line, cur(p)->col, "token inesperado no nivel superior");
        advance_tok(p);
        return NULL;
    }
    return ast_new_c_toplevel(p->arena, frags, n, line);
}

static TopLevelItem *parse_top_level_item(Parser *p) {
    TokenKind k = cur_kind(p);

    if (k == TOK_KW_IMPORT) return parse_import_decl(p);
    if (k == TOK_KW_IMPORT_C) return parse_import_c_decl(p);
    if (k == TOK_KW_EXTERN) return parse_extern_block(p);
    if (k == TOK_KW_VARIANT) return parse_variant_decl(p);
    if (looks_like_soa_array_decl(p)) return parse_soa_array_decl_top(p);

    if (is_definite_type_start(p) || looks_like_bare_ident_var_decl(p)) {
        size_t saved = p->pos;
        int line = cur(p)->line;
        TypeNode *type = parse_cdod_type(p);
        bool is_ptr = match(p, TOK_STAR);
        if (check(p, TOK_IDENTIFIER)) {
            Str name = cur(p)->text;
            advance_tok(p);

            if (check(p, TOK_LPAREN) && !is_ptr) {
                /* FunctionDecl (extensao formalizada em grammar.ebnf) */
                advance_tok(p); /* ( */
                DynArray params;
                dynarray_init(&params, sizeof(FieldNode), _Alignof(FieldNode));
                if (check(p, TOK_IDENTIFIER) && str_eq_cstr(cur(p)->text, "void") &&
                    peek_kind(p, 1) == TOK_RPAREN) {
                    advance_tok(p); /* void */
                } else {
                    parse_field_list_into(p, &params);
                }
                expect(p, TOK_RPAREN, "esperado ')' fechando parametros");
                size_t pn = params.count;
                FieldNode *parr = dynarray_finish(&params, p->arena);

                Block *body = NULL;
                if (match(p, TOK_SEMICOLON)) {
                    /* prototipo */
                } else if (check(p, TOK_LBRACE)) {
                    body = parse_block(p);
                } else {
                    expect(p, TOK_SEMICOLON, "esperado ';' ou bloco apos parametros da funcao");
                }
                FunctionDeclNode *fn = ast_new_function_decl(p->arena, name, parr, pn, type, body, line);
                return ast_new_func_decl_top(p->arena, fn, line);
            }
            if (check(p, TOK_ASSIGN) || check(p, TOK_SEMICOLON)) {
                Expr *init = NULL;
                if (match(p, TOK_ASSIGN)) init = parse_expression(p);
                expect(p, TOK_SEMICOLON, "esperado ';' apos declaracao de variavel");
                VarDeclNode *vd = ast_new_var_decl(p->arena, type, is_ptr, name, init, line);
                return ast_new_var_decl_top(p->arena, vd, line);
            }
        }
        p->pos = saved;
    }

    return parse_c_toplevel_item(p);
}

static Program *parse_program(Parser *p) {
    DynArray items;
    dynarray_init(&items, sizeof(TopLevelItem *), _Alignof(TopLevelItem *));
    while (!at_eof(p)) {
        size_t before = p->pos;
        TopLevelItem *item = parse_top_level_item(p);
        if (item) {
            TopLevelItem **slot = dynarray_push(&items);
            *slot = item;
        }
        if (p->pos == before) advance_tok(p); /* salvaguarda anti-loop-infinito */
    }
    size_t n = items.count;
    TopLevelItem **arr = dynarray_finish(&items, p->arena);
    return ast_new_program(p->arena, arr, n);
}

/* ============================================================================
 * Entrada pública
 * ========================================================================== */

ParseResult parse(Arena *arena, Token *tokens, size_t token_count) {
    Parser p = {0};
    p.tokens = tokens;
    p.count = token_count;
    p.pos = 0;
    p.arena = arena;

    Program *prog = parse_program(&p);

    return (ParseResult){
        .program = prog,
        .had_error = p.had_error,
        .error_msg = p.error_msg,
        .error_line = p.error_line,
        .error_col = p.error_col,
    };
}
