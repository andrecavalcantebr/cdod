/*
    FILE: driver.c
    DESC: orquestra as flags de estagio e chama o compilador C backend
    AUTHOR: Andre Cavalcante
    DATE: July, 2026
    LICENSE: MIT
*/

#define _DEFAULT_SOURCE /* realpath()/dirname() - std=c2x esconde extensoes POSIX por padrao */

#include "driver.h"

#include "ast_dump.h"
#include "codegen.h"
#include "lexer.h"
#include "parser.h"
#include "token.h"

#include <errno.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef CDOD_PREFIX
#define CDOD_PREFIX "." /* sobrescrito pelo Makefile (-DCDOD_PREFIX=...) - fallback final */
#endif

/* ---- resolucao de prefixo relocavel (inc/ + libcdod.a) ------------------
 *
 * CDOD_PREFIX e cravado em build-time (diretorio do repo de dev) - um
 * binario copiado pra outra maquina (ver "make dist") nao pode depender
 * disso. Ordem de resolucao, do mais pro menos especifico:
 *   1. variavel de ambiente CDOD_HOME, se setada (cobre invocar "cdod"
 *      so pelo nome via $PATH, onde argv[0] nao tem "/" e nao da pra
 *      localizar o binario sozinho);
 *   2. derivado de argv[0] via realpath() - testa se o prefixo fica dois
 *      niveis acima do binario (layout "dist/bin/cdod" -> prefixo
 *      "dist/") ou um nivel acima (layout de dev, binario direto na raiz
 *      do repo, "./cdod" -> prefixo e a propria raiz);
 *   3. fallback: CDOD_PREFIX de build-time (comportamento de dev atual).
 * ------------------------------------------------------------------------ */

/* aceita tanto o layout de dev (inc/cdod.h, na raiz do repo) quanto o
 * layout de "make dist" (include/cdod.h) - ver run_backend, que por sua
 * vez passa -I/-L pras duas formas sem se importar qual bateu (gcc
 * ignora silenciosamente um -I/-L que nao existe). */
static bool dir_has_cdod_header(const char *dir) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/inc/cdod.h", dir);
    struct stat st;
    if (stat(path, &st) == 0) return true;
    snprintf(path, sizeof(path), "%s/include/cdod.h", dir);
    return stat(path, &st) == 0;
}

static char *dup_cstr_arena(Arena *arena, const char *s) {
    size_t len = strlen(s);
    char *out = ARENA_NEW_ARRAY(arena, char, len + 1);
    memcpy(out, s, len + 1);
    return out;
}

static const char *resolve_cdod_prefix(Arena *arena, const char *argv0) {
    const char *env = getenv("CDOD_HOME");
    if (env && *env) return dup_cstr_arena(arena, env);

    if (argv0 && strchr(argv0, '/')) {
        char real[4096];
        if (realpath(argv0, real)) {
            char buf1[4096];
            strncpy(buf1, real, sizeof(buf1) - 1);
            buf1[sizeof(buf1) - 1] = '\0';
            char exe_dir[4096];
            strncpy(exe_dir, dirname(buf1), sizeof(exe_dir) - 1);
            exe_dir[sizeof(exe_dir) - 1] = '\0';

            char buf2[4096];
            strncpy(buf2, exe_dir, sizeof(buf2) - 1);
            buf2[sizeof(buf2) - 1] = '\0';
            const char *parent_dir = dirname(buf2);

            if (dir_has_cdod_header(parent_dir)) return dup_cstr_arena(arena, parent_dir);
            if (dir_has_cdod_header(exe_dir)) return dup_cstr_arena(arena, exe_dir);
        }
    }

    return CDOD_PREFIX;
}

static Str read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cdod: nao foi possivel abrir '%s'\n", path);
        exit(EXIT_FAILURE);
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    char *buf = xmalloc((size_t)size);
    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);

    return str_make(buf, got);
}

static void format_tokens(const LexResult *res, Buffer *out) {
    for (size_t i = 0; i < res->count; i++) {
        const Token *t = &res->tokens[i];
        buffer_appendf(out, "%4d:%-3d %-16s " STR_FMT "\n", t->line, t->col, token_kind_name(t->kind),
                        STR_ARG(t->text));
    }
}

static bool write_output(const char *output_path, const Buffer *out) {
    if (output_path) {
        FILE *f = fopen(output_path, "wb");
        if (!f) {
            fprintf(stderr, "cdod: nao foi possivel escrever em '%s'\n", output_path);
            return false;
        }
        fwrite(out->ptr, 1, out->len, f);
        fclose(f);
        return true;
    }
    fwrite(out->ptr, 1, out->len, stdout);
    return true;
}

/* deriva "build/<stem>.c" a partir do input (so o nome-base, sem os
 * diretorios do input) - cria build/ se nao existir. O C gerado fica
 * visivel na arvore do projeto de proposito (nao e um arquivo temporario
 * descartado), pra dar pra inspecionar o que o codegen produziu. */
static char *derive_build_c_path(Arena *arena, const char *input_path) {
    const char *base = strrchr(input_path, '/');
    base = base ? base + 1 : input_path;
    size_t len = strlen(base);

    static const char suffix[] = ".cdod";
    size_t suffix_len = sizeof(suffix) - 1;
    size_t base_len = len;
    if (len > suffix_len && strcmp(base + len - suffix_len, suffix) == 0) {
        base_len = len - suffix_len;
    }

    if (mkdir("build", 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "cdod: nao foi possivel criar o diretorio 'build/'\n");
    }

    size_t cap = strlen("build/") + base_len + strlen(".c") + 1;
    char *out = ARENA_NEW_ARRAY(arena, char, cap);
    snprintf(out, cap, "build/%.*s.c", (int)base_len, base);
    return out;
}

/* monta e roda o comando do backend via system() - aceitavel aqui: cdod e
 * uma ferramenta de desenvolvimento local, nao processa entrada de rede
 * nao confiavel, mesmo espirito educacional do resto do projeto. */
static int run_backend(const CliOptions *opts, const char *gen_c_path, const char *prefix) {
    Arena tmp;
    arena_init(&tmp, 0);
    Buffer cmd;
    buffer_init(&cmd, &tmp, 256);

    buffer_appendf(&cmd, "%s -std=c2x -I \"%s/include\" -I \"%s/inc\"", opts->cc, prefix, prefix);
    for (size_t i = 0; i < opts->include_dir_count; i++) {
        buffer_appendf(&cmd, " -I \"%s\"", opts->include_dirs[i]);
    }
    buffer_appendf(&cmd, " \"%s\"", gen_c_path);

    if (opts->stage == STAGE_OBJECT) {
        buffer_appendf(&cmd, " -c -o \"%s\"", opts->output_path);
    } else {
        buffer_appendf(&cmd, " -o \"%s\" -L \"%s/lib\" -L \"%s\" -lcdod -lm -fopenmp -lpthread", opts->output_path, prefix,
                        prefix);
    }
    for (size_t i = 0; i < opts->backend_flag_count; i++) {
        buffer_appendf(&cmd, " %s", opts->backend_flags[i]);
    }
    buffer_append_char(&cmd, '\0');

    if (opts->verbose) fprintf(stderr, "cdod: %s\n", cmd.ptr);

    int rc = system(cmd.ptr);
    arena_destroy(&tmp);

    if (rc != 0) {
        fprintf(stderr, "cdod: backend '%s' falhou (status %d)\n", opts->cc, rc);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

int driver_run(Arena *arena, const CliOptions *opts, const char *argv0) {
    Str source = read_file(opts->input_path);

    if (opts->verbose) fprintf(stderr, "cdod: rodando lexer...\n");
    LexResult lres = lex(arena, source);
    if (lres.had_error) {
        fprintf(stderr, "erro lexico em %d:%d: " STR_FMT "\n", lres.error_line, lres.error_col, STR_ARG(lres.error_msg));
    }

    int status = EXIT_SUCCESS;

    if (opts->stage == STAGE_TOKENS) {
        Buffer out;
        buffer_init(&out, arena, 4096);
        format_tokens(&lres, &out);
        if (!write_output(opts->output_path, &out)) status = EXIT_FAILURE;
        if (lres.had_error) status = EXIT_FAILURE;
        free((void *)source.ptr);
        return status;
    }

    if (opts->verbose) fprintf(stderr, "cdod: rodando parser...\n");
    ParseResult pres = parse(arena, lres.tokens, lres.count);
    if (pres.had_error) {
        fprintf(stderr, "erro de sintaxe em %d:%d: " STR_FMT "\n", pres.error_line, pres.error_col, STR_ARG(pres.error_msg));
    }

    if (opts->stage == STAGE_AST) {
        Buffer out;
        buffer_init(&out, arena, 4096);
        ast_dump_program(pres.program, &out);
        if (!write_output(opts->output_path, &out)) status = EXIT_FAILURE;
        if (lres.had_error || pres.had_error) status = EXIT_FAILURE;
        free((void *)source.ptr);
        return status;
    }

    if (opts->verbose) fprintf(stderr, "cdod: rodando codegen...\n");
    CodegenResult cres = codegen(arena, pres.program, opts->input_path);

    if (opts->stage == STAGE_CODEGEN) {
        if (!write_output(opts->output_path, &cres.out)) status = EXIT_FAILURE;
        if (lres.had_error || pres.had_error || cres.had_error) status = EXIT_FAILURE;
        free((void *)source.ptr);
        return status;
    }

    /* STAGE_OBJECT / STAGE_FULL: so chama o backend se tudo antes saiu limpo */
    if (lres.had_error || pres.had_error || cres.had_error) {
        fprintf(stderr, "cdod: erro no lexer/parser/codegen - backend nao foi chamado\n");
        free((void *)source.ptr);
        return EXIT_FAILURE;
    }

    char *gen_c_path = derive_build_c_path(arena, opts->input_path);
    if (!write_output(gen_c_path, &cres.out)) {
        free((void *)source.ptr);
        return EXIT_FAILURE;
    }
    if (opts->verbose) fprintf(stderr, "cdod: C gerado em '%s'\n", gen_c_path);

    const char *prefix = resolve_cdod_prefix(arena, argv0);
    if (opts->verbose) fprintf(stderr, "cdod: prefixo (inc/lib) = '%s'\n", prefix);

    status = run_backend(opts, gen_c_path, prefix);

    free((void *)source.ptr);
    return status;
}
