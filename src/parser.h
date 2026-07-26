#ifndef CDOD_PARSER_H
#define CDOD_PARSER_H

#include "ast.h"
#include "core.h"
#include "token.h"

/* Token[] -> Ast*. Não sabe nada de codegen (architecture.md). Reporta o
 * PRIMEIRO erro de sintaxe encontrado e tenta se recuperar (modo pânico:
 * resincroniza no próximo ';'/'}' plausível) para produzir uma AST best-
 * effort mesmo após um erro - mesmo espírito do lexer (ver lexer.h). */
typedef struct {
    Ast *program;
    bool had_error;
    Str error_msg;
    int error_line;
    int error_col;
} ParseResult;

ParseResult parse(Arena *arena, Token *tokens, size_t token_count);

#endif /* CDOD_PARSER_H */
