/*
    FILE: codegen.h
    DESC: geracao de codigo - Ast* -> C23 (ver docs/codegen_design.md)
    AUTHOR: Andre Cavalcante
    DATE: July, 2026
    LICENSE: MIT
*/

#ifndef CDOD_CODEGEN_H
#define CDOD_CODEGEN_H

#include "ast.h"
#include "core.h"

typedef struct {
    Buffer out;
    bool had_error;
} CodegenResult;

/* source_path alimenta as diretivas #line emitidas no C gerado. */
CodegenResult codegen(Arena *arena, const Program *program, const char *source_path);

#endif /* CDOD_CODEGEN_H */
