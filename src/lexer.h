#ifndef CDOD_LEXER_H
#define CDOD_LEXER_H

#include "core.h"
#include "token.h"

/* Tokeniza `source` por inteiro (inclusive código C puro - nada de
 * "island parsing" aqui, isso é trabalho do parser). `tokens` é
 * arena-owned e termina sempre com TOK_EOF. Em erro léxico (caractere
 * inválido, string/char/comentário não terminado), `had_error` fica
 * true com a posição do PRIMEIRO erro em `error_line`/`error_col` -
 * a varredura continua até o fim do arquivo mesmo assim (recuperação
 * simples, reporta o máximo possível num único passe). */
typedef struct {
    Token *tokens;
    size_t count;

    bool had_error;
    Str error_msg;
    int error_line;
    int error_col;
} LexResult;

LexResult lex(Arena *arena, Str source);

#endif /* CDOD_LEXER_H */
