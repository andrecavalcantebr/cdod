#ifndef CDOD_TOKEN_H
#define CDOD_TOKEN_H

#include "core.h"

typedef enum {
    TOK_EOF = 0,
    TOK_UNKNOWN,

    TOK_IDENTIFIER,
    TOK_PRIMITIVE_TYPE, /* i8..i128, ui8..ui128, f16..f128 - nome fica em Token.text */
    TOK_INT_LITERAL,
    TOK_FLOAT_LITERAL,
    TOK_STRING_LITERAL,
    TOK_CHAR_LITERAL,

    /* keywords CDOD */
    TOK_KW_IMPORT,
    TOK_KW_IMPORT_C,
    TOK_KW_AS,
    TOK_KW_EXTERN,
    TOK_KW_TYPE,
    TOK_KW_VARIANT,
    TOK_KW_SOA,
    TOK_KW_BUFFER,
    TOK_KW_SLICE,
    TOK_KW_MAP,
    TOK_KW_STRING,
    TOK_KW_ERROR,
    TOK_KW_OPTIONAL,
    TOK_KW_FOREACH,
    TOK_KW_APPLY,
    TOK_KW_PARALLEL,
    TOK_KW_REDUCE,
    TOK_KW_DEFER,
    TOK_KW_SPAWN,
    TOK_KW_ALLOC,

    /* intrínsecas */
    TOK_KW_LEN,
    TOK_KW_CAP,
    TOK_KW_WIDTH,
    TOK_KW_HEIGHT,
    TOK_KW_STRIDE,
    TOK_KW_C_UNPACK,
    TOK_KW_C_STR,
    TOK_KW_CONCAT,
    TOK_KW_FMT,
    TOK_KW_PRINT,
    TOK_KW_CLEAR,
    TOK_KW_RESIZE,
    TOK_KW_RESERVE,
    TOK_KW_PUSH,
    TOK_KW_PUSH_STR,
    TOK_KW_POP,
    TOK_KW_SWAP_REMOVE,

    /* pontuação / operadores */
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_COMMA,
    TOK_COLON,
    TOK_SEMICOLON,
    TOK_DOT,
    TOK_ARROW, /* -> */
    TOK_QUESTION,
    TOK_ASSIGN,
    TOK_STAR,
    TOK_AMP,
    TOK_PLUS,
    TOK_MINUS,
    TOK_SLASH,
    TOK_PERCENT,
    TOK_PIPE,
    TOK_CARET,
    TOK_LT,
    TOK_GT,
    TOK_EQ,  /* == */
    TOK_NE,  /* != */
    TOK_LE,  /* <= */
    TOK_GE,  /* >= */
    TOK_HASH, /* # - diretivas de pre-processador em ilhas C (#include, #line...) */
} TokenKind;

typedef struct {
    TokenKind kind;
    Str text; /* lexema, view sobre o buffer-fonte */
    int line;
    int col;
} Token;

const char *token_kind_name(TokenKind kind);

#endif /* CDOD_TOKEN_H */
