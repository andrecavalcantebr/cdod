#ifndef CDOD_AST_DUMP_H
#define CDOD_AST_DUMP_H

#include "ast.h"
#include "core.h"

/* Serialização da AST em árvore indentada, pra debug/inspeção visual -
 * antecipa o futuro -A de architecture.md. Escreve em `out` (Buffer já
 * inicializado pelo chamador sobre uma Arena). */
void ast_dump_program(const Program *prog, Buffer *out);

#endif /* CDOD_AST_DUMP_H */
