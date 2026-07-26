/*
    FILE: driver.h
    DESC: orquestra as flags de estagio (lexer/parser/codegen/backend) e,
          quando necessario, chama o compilador C backend - ver
          docs/architecture.md ("Interface de linha de comando")
    AUTHOR: Andre Cavalcante
    DATE: July, 2026
    LICENSE: MIT
*/

#ifndef CDOD_DRIVER_H
#define CDOD_DRIVER_H

#include "core.h"

typedef enum {
    STAGE_TOKENS,  /* -T */
    STAGE_AST,     /* -A */
    STAGE_CODEGEN, /* -S */
    STAGE_OBJECT,  /* -c */
    STAGE_FULL,    /* nenhuma flag de estagio */
} CompileStage;

typedef struct {
    CompileStage stage;
    const char *input_path;
    const char *output_path; /* NULL => stdout (estagios de debug) */
    const char **include_dirs;
    size_t include_dir_count;
    bool verbose;
    const char *cc;
    const char **backend_flags;
    size_t backend_flag_count;
} CliOptions;

/* executa o pipeline ate o estagio pedido em opts->stage; devolve
   EXIT_SUCCESS/EXIT_FAILURE (ver <stdlib.h>). argv0 (argv[0] de main())
   e usado so pra resolver um prefixo relocavel (inc/lib) quando o
   estagio precisa chamar o backend - ver driver.c */
int driver_run(Arena *arena, const CliOptions *opts, const char *argv0);

#endif /* CDOD_DRIVER_H */
