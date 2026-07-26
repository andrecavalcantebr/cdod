#include "lexer.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Str source;
    size_t pos;
    int line;
    int col;

    Token *tokens; /* array temporário malloc/realloc - a arena não faz realloc */
    size_t count;
    size_t cap;

    bool had_error;
    Str error_msg;
    int error_line;
    int error_col;
} Lexer;

static bool at_end(const Lexer *lx) {
    return lx->pos >= lx->source.len;
}

static char peek(const Lexer *lx) {
    return at_end(lx) ? '\0' : lx->source.ptr[lx->pos];
}

static char peek2(const Lexer *lx) {
    return (lx->pos + 1 >= lx->source.len) ? '\0' : lx->source.ptr[lx->pos + 1];
}

static char advance(Lexer *lx) {
    char c = lx->source.ptr[lx->pos++];
    if (c == '\n') {
        lx->line++;
        lx->col = 1;
    } else {
        lx->col++;
    }
    return c;
}

static bool match(Lexer *lx, char expected) {
    if (at_end(lx) || peek(lx) != expected) return false;
    advance(lx);
    return true;
}

static void lex_error(Lexer *lx, int line, int col, const char *msg) {
    if (lx->had_error) return; /* só guarda o primeiro erro */
    lx->had_error = true;
    lx->error_msg = str_from_cstr(msg);
    lx->error_line = line;
    lx->error_col = col;
}

static void push_token(Lexer *lx, TokenKind kind, Str text, int line, int col) {
    if (lx->count >= lx->cap) {
        lx->cap = lx->cap ? lx->cap * 2 : 128;
        lx->tokens = xrealloc(lx->tokens, lx->cap * sizeof(Token));
    }
    lx->tokens[lx->count++] = (Token){.kind = kind, .text = text, .line = line, .col = col};
}

/* ---- keywords / tipos primitivos ---------------------------------------*/

typedef struct {
    const char *name;
    TokenKind kind;
} KeywordEntry;

static const KeywordEntry keywords[] = {
    {"import", TOK_KW_IMPORT},     {"import_c", TOK_KW_IMPORT_C}, {"as", TOK_KW_AS},
    {"extern", TOK_KW_EXTERN},     {"type", TOK_KW_TYPE},         {"variant", TOK_KW_VARIANT},
    {"soa", TOK_KW_SOA},           {"buffer", TOK_KW_BUFFER},     {"slice", TOK_KW_SLICE},
    {"map", TOK_KW_MAP},           {"string", TOK_KW_STRING},     {"error", TOK_KW_ERROR},
    {"optional", TOK_KW_OPTIONAL}, {"foreach", TOK_KW_FOREACH},   {"apply", TOK_KW_APPLY},
    {"parallel", TOK_KW_PARALLEL}, {"reduce", TOK_KW_REDUCE},     {"defer", TOK_KW_DEFER},
    {"spawn", TOK_KW_SPAWN},       {"alloc", TOK_KW_ALLOC},

    {"len", TOK_KW_LEN},       {"cap", TOK_KW_CAP},         {"width", TOK_KW_WIDTH},
    {"height", TOK_KW_HEIGHT}, {"stride", TOK_KW_STRIDE},   {"c_unpack", TOK_KW_C_UNPACK},
    {"c_str", TOK_KW_C_STR},   {"concat", TOK_KW_CONCAT},   {"fmt", TOK_KW_FMT},
    {"print", TOK_KW_PRINT},   {"clear", TOK_KW_CLEAR},     {"resize", TOK_KW_RESIZE},
    {"reserve", TOK_KW_RESERVE}, {"push", TOK_KW_PUSH},     {"push_str", TOK_KW_PUSH_STR},
    {"pop", TOK_KW_POP},       {"swap_remove", TOK_KW_SWAP_REMOVE},
};
static const size_t keyword_count = sizeof(keywords) / sizeof(keywords[0]);

static const char *primitive_types[] = {
    "i8", "i16", "i32", "i64", "i128",
    "ui8", "ui16", "ui32", "ui64", "ui128",
    "f16", "f32", "f64", "f128",
};
static const size_t primitive_type_count = sizeof(primitive_types) / sizeof(primitive_types[0]);

/* ---- scanners por categoria de token ------------------------------------*/

static void skip_whitespace_and_comments(Lexer *lx) {
    for (;;) {
        char c = peek(lx);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            advance(lx);
        } else if (c == '/' && peek2(lx) == '/') {
            while (!at_end(lx) && peek(lx) != '\n') advance(lx);
        } else if (c == '/' && peek2(lx) == '*') {
            int line = lx->line, col = lx->col;
            advance(lx);
            advance(lx);
            while (!at_end(lx) && !(peek(lx) == '*' && peek2(lx) == '/')) advance(lx);
            if (at_end(lx)) {
                lex_error(lx, line, col, "comentario de bloco nao terminado");
            } else {
                advance(lx);
                advance(lx);
            }
        } else {
            break;
        }
    }
}

static void lex_ident_or_keyword(Lexer *lx) {
    int line = lx->line, col = lx->col;
    size_t start = lx->pos;
    while (!at_end(lx) && (isalnum((unsigned char)peek(lx)) || peek(lx) == '_')) advance(lx);
    Str text = str_slice(lx->source, start, lx->pos);

    for (size_t i = 0; i < keyword_count; i++) {
        if (str_eq_cstr(text, keywords[i].name)) {
            push_token(lx, keywords[i].kind, text, line, col);
            return;
        }
    }
    for (size_t i = 0; i < primitive_type_count; i++) {
        if (str_eq_cstr(text, primitive_types[i])) {
            push_token(lx, TOK_PRIMITIVE_TYPE, text, line, col);
            return;
        }
    }
    push_token(lx, TOK_IDENTIFIER, text, line, col);
}

static void lex_number(Lexer *lx) {
    int line = lx->line, col = lx->col;
    size_t start = lx->pos;
    bool is_float = false;

    while (!at_end(lx) && isdigit((unsigned char)peek(lx))) advance(lx);

    if (!at_end(lx) && peek(lx) == '.' && isdigit((unsigned char)peek2(lx))) {
        is_float = true;
        advance(lx); /* '.' */
        while (!at_end(lx) && isdigit((unsigned char)peek(lx))) advance(lx);
    }

    if (!at_end(lx) && (peek(lx) == 'f' || peek(lx) == 'F')) {
        is_float = true;
        advance(lx);
    } else if (!at_end(lx) && (peek(lx) == 'l' || peek(lx) == 'L')) {
        advance(lx);
    }

    Str text = str_slice(lx->source, start, lx->pos);
    push_token(lx, is_float ? TOK_FLOAT_LITERAL : TOK_INT_LITERAL, text, line, col);
}

static void lex_string(Lexer *lx) {
    int line = lx->line, col = lx->col;
    size_t start = lx->pos;
    advance(lx); /* '"' de abertura */

    while (!at_end(lx) && peek(lx) != '"') {
        if (peek(lx) == '\n') {
            lex_error(lx, line, col, "string literal nao terminada");
            break;
        }
        if (peek(lx) == '\\') {
            advance(lx);
            if (!at_end(lx)) advance(lx); /* caractere escapado */
            continue;
        }
        advance(lx);
    }

    if (at_end(lx)) {
        lex_error(lx, line, col, "string literal nao terminada");
    } else if (peek(lx) == '"') {
        advance(lx); /* '"' de fechamento */
    }

    Str text = str_slice(lx->source, start, lx->pos);
    push_token(lx, TOK_STRING_LITERAL, text, line, col);
}

static void lex_char(Lexer *lx) {
    int line = lx->line, col = lx->col;
    size_t start = lx->pos;
    advance(lx); /* '\'' de abertura */

    if (!at_end(lx) && peek(lx) == '\\') {
        advance(lx);
        if (!at_end(lx)) advance(lx);
    } else if (!at_end(lx)) {
        advance(lx);
    }

    if (!at_end(lx) && peek(lx) == '\'') {
        advance(lx);
    } else {
        lex_error(lx, line, col, "char literal nao terminado");
    }

    Str text = str_slice(lx->source, start, lx->pos);
    push_token(lx, TOK_CHAR_LITERAL, text, line, col);
}

static void lex_operator(Lexer *lx) {
    int line = lx->line, col = lx->col;
    size_t start = lx->pos;
    char c = advance(lx);
    TokenKind kind;

    switch (c) {
        case '(': kind = TOK_LPAREN; break;
        case ')': kind = TOK_RPAREN; break;
        case '{': kind = TOK_LBRACE; break;
        case '}': kind = TOK_RBRACE; break;
        case '[': kind = TOK_LBRACKET; break;
        case ']': kind = TOK_RBRACKET; break;
        case ',': kind = TOK_COMMA; break;
        case ':': kind = TOK_COLON; break;
        case ';': kind = TOK_SEMICOLON; break;
        case '.': kind = TOK_DOT; break;
        case '?': kind = TOK_QUESTION; break;
        case '*': kind = TOK_STAR; break;
        case '&': kind = TOK_AMP; break;
        case '+': kind = TOK_PLUS; break;
        case '/': kind = TOK_SLASH; break;
        case '%': kind = TOK_PERCENT; break;
        case '|': kind = TOK_PIPE; break;
        case '^': kind = TOK_CARET; break;
        case '#': kind = TOK_HASH; break;
        case '-': kind = match(lx, '>') ? TOK_ARROW : TOK_MINUS; break;
        case '=': kind = match(lx, '=') ? TOK_EQ : TOK_ASSIGN; break;
        case '<': kind = match(lx, '=') ? TOK_LE : TOK_LT; break;
        case '>': kind = match(lx, '=') ? TOK_GE : TOK_GT; break;
        case '!':
            if (match(lx, '=')) {
                kind = TOK_NE;
            } else {
                kind = TOK_UNKNOWN;
                lex_error(lx, line, col, "caractere invalido");
            }
            break;
        default:
            kind = TOK_UNKNOWN;
            lex_error(lx, line, col, "caractere invalido");
            break;
    }

    Str text = str_slice(lx->source, start, lx->pos);
    push_token(lx, kind, text, line, col);
}

static void lex_token(Lexer *lx) {
    skip_whitespace_and_comments(lx);
    if (at_end(lx)) return;

    char c = peek(lx);
    if (isalpha((unsigned char)c) || c == '_') {
        lex_ident_or_keyword(lx);
    } else if (isdigit((unsigned char)c)) {
        lex_number(lx);
    } else if (c == '"') {
        lex_string(lx);
    } else if (c == '\'') {
        lex_char(lx);
    } else {
        lex_operator(lx);
    }
}

LexResult lex(Arena *arena, Str source) {
    Lexer lx = {0};
    lx.source = source;
    lx.line = 1;
    lx.col = 1;

    while (!at_end(&lx)) {
        size_t before = lx.pos;
        lex_token(&lx);
        if (lx.pos == before && !at_end(&lx)) {
            /* salvaguarda defensiva: nunca deveria disparar, evita loop infinito */
            advance(&lx);
        }
    }
    push_token(&lx, TOK_EOF, str_make(source.ptr + source.len, 0), lx.line, lx.col);

    Token *final_tokens = ARENA_NEW_ARRAY(arena, Token, lx.count);
    memcpy(final_tokens, lx.tokens, lx.count * sizeof(Token));
    free(lx.tokens);

    return (LexResult){
        .tokens = final_tokens,
        .count = lx.count,
        .had_error = lx.had_error,
        .error_msg = lx.error_msg,
        .error_line = lx.error_line,
        .error_col = lx.error_col,
    };
}

/* ---- token_kind_name -----------------------------------------------------*/

const char *token_kind_name(TokenKind kind) {
    switch (kind) {
        case TOK_EOF: return "EOF";
        case TOK_UNKNOWN: return "UNKNOWN";
        case TOK_IDENTIFIER: return "IDENTIFIER";
        case TOK_PRIMITIVE_TYPE: return "PRIMITIVE_TYPE";
        case TOK_INT_LITERAL: return "INT_LITERAL";
        case TOK_FLOAT_LITERAL: return "FLOAT_LITERAL";
        case TOK_STRING_LITERAL: return "STRING_LITERAL";
        case TOK_CHAR_LITERAL: return "CHAR_LITERAL";

        case TOK_KW_IMPORT: return "KW_IMPORT";
        case TOK_KW_IMPORT_C: return "KW_IMPORT_C";
        case TOK_KW_AS: return "KW_AS";
        case TOK_KW_EXTERN: return "KW_EXTERN";
        case TOK_KW_TYPE: return "KW_TYPE";
        case TOK_KW_VARIANT: return "KW_VARIANT";
        case TOK_KW_SOA: return "KW_SOA";
        case TOK_KW_BUFFER: return "KW_BUFFER";
        case TOK_KW_SLICE: return "KW_SLICE";
        case TOK_KW_MAP: return "KW_MAP";
        case TOK_KW_STRING: return "KW_STRING";
        case TOK_KW_ERROR: return "KW_ERROR";
        case TOK_KW_OPTIONAL: return "KW_OPTIONAL";
        case TOK_KW_FOREACH: return "KW_FOREACH";
        case TOK_KW_APPLY: return "KW_APPLY";
        case TOK_KW_PARALLEL: return "KW_PARALLEL";
        case TOK_KW_REDUCE: return "KW_REDUCE";
        case TOK_KW_DEFER: return "KW_DEFER";
        case TOK_KW_SPAWN: return "KW_SPAWN";
        case TOK_KW_ALLOC: return "KW_ALLOC";

        case TOK_KW_LEN: return "KW_LEN";
        case TOK_KW_CAP: return "KW_CAP";
        case TOK_KW_WIDTH: return "KW_WIDTH";
        case TOK_KW_HEIGHT: return "KW_HEIGHT";
        case TOK_KW_STRIDE: return "KW_STRIDE";
        case TOK_KW_C_UNPACK: return "KW_C_UNPACK";
        case TOK_KW_C_STR: return "KW_C_STR";
        case TOK_KW_CONCAT: return "KW_CONCAT";
        case TOK_KW_FMT: return "KW_FMT";
        case TOK_KW_PRINT: return "KW_PRINT";
        case TOK_KW_CLEAR: return "KW_CLEAR";
        case TOK_KW_RESIZE: return "KW_RESIZE";
        case TOK_KW_RESERVE: return "KW_RESERVE";
        case TOK_KW_PUSH: return "KW_PUSH";
        case TOK_KW_PUSH_STR: return "KW_PUSH_STR";
        case TOK_KW_POP: return "KW_POP";
        case TOK_KW_SWAP_REMOVE: return "KW_SWAP_REMOVE";

        case TOK_LPAREN: return "LPAREN";
        case TOK_RPAREN: return "RPAREN";
        case TOK_LBRACE: return "LBRACE";
        case TOK_RBRACE: return "RBRACE";
        case TOK_LBRACKET: return "LBRACKET";
        case TOK_RBRACKET: return "RBRACKET";
        case TOK_COMMA: return "COMMA";
        case TOK_COLON: return "COLON";
        case TOK_SEMICOLON: return "SEMICOLON";
        case TOK_DOT: return "DOT";
        case TOK_ARROW: return "ARROW";
        case TOK_QUESTION: return "QUESTION";
        case TOK_ASSIGN: return "ASSIGN";
        case TOK_STAR: return "STAR";
        case TOK_AMP: return "AMP";
        case TOK_PLUS: return "PLUS";
        case TOK_MINUS: return "MINUS";
        case TOK_SLASH: return "SLASH";
        case TOK_PERCENT: return "PERCENT";
        case TOK_PIPE: return "PIPE";
        case TOK_CARET: return "CARET";
        case TOK_LT: return "LT";
        case TOK_GT: return "GT";
        case TOK_EQ: return "EQ";
        case TOK_NE: return "NE";
        case TOK_LE: return "LE";
        case TOK_GE: return "GE";
        case TOK_HASH: return "HASH";
    }
    return "?";
}
