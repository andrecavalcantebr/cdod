/*
    FILE: main.c
    DESC: entry point of the system
    AUTHOR: Andre Cavalcante
    DATE: Jun, 2026
    LICENSE: MIT

    Implementa a interface de linha de comando de docs/architecture.md
    ("cdod [opções] arquivo.cdod"): faz só o parsing de argv (CliOptions)
    e chama driver.c, que decide onde o pipeline para e chama o backend
    quando necessário. --core-selftest/--ast-selftest continuam como
    atalhos de desenvolvimento à parte (não fazem parte da CLI
    documentada).
*/

#include "ast.h"
#include "core.h"
#include "driver.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ======================================================================= *
 * CLI: opções e parsing de argv (docs/architecture.md, "Interface de
 * linha de comando")
 * ======================================================================= */

static const char *stage_name(CompileStage s) {
    switch (s) {
        case STAGE_TOKENS: return "tokens (-T)";
        case STAGE_AST: return "ast (-A)";
        case STAGE_CODEGEN: return "codegen (-S)";
        case STAGE_OBJECT: return "object (-c)";
        case STAGE_FULL: return "build completo";
    }
    return "?";
}

static void print_usage(const char *prog) {
    fprintf(stderr, "uso: %s [opcoes] arquivo.cdod\n\n", prog);
    fprintf(stderr, "Estagios (mutuamente exclusivos, ultima ocorrencia vence):\n");
    fprintf(stderr, "  -T              lexer: lista de tokens\n");
    fprintf(stderr, "  -A              parser: dump da AST\n");
    fprintf(stderr, "  -S              codegen: C23 gerado\n");
    fprintf(stderr, "  -c              backend: gera .o sem linkar\n");
    fprintf(stderr, "  (nenhuma)       pipeline completo -> executavel\n\n");
    fprintf(stderr, "Opcoes:\n");
    fprintf(stderr, "  -o <arquivo>    saida do estagio escolhido (default: stdout p/ -T/-A/-S,\n");
    fprintf(stderr, "                  nome derivado do input p/ -c/build completo)\n");
    fprintf(stderr, "  -I <dir>        path de headers p/ import_c/extern (repetivel)\n");
    fprintf(stderr, "  -v              verbose: mostra cada estagio rodando\n");
    fprintf(stderr, "  --cc=<clang|gcc>  compilador backend (default: cc)\n");
    fprintf(stderr, "  -D... -O...     repassados ao backend na etapa final\n\n");
    fprintf(stderr, "Exemplos:\n");
    fprintf(stderr, "  %s -o tokens.txt -T main.cdod     # so lexer\n", prog);
    fprintf(stderr, "  %s -o main.ast.txt -A main.cdod   # lexer + parser, dump da AST\n", prog);
    fprintf(stderr, "  %s -o main.c -S main.cdod         # transpila, nao compila\n", prog);
    fprintf(stderr, "  %s -o main main.cdod              # pipeline completo -> binario\n", prog);
}

static char *derive_default_output(const char *input_path, CompileStage stage) {
    size_t len = strlen(input_path);
    static const char suffix[] = ".cdod";
    size_t suffix_len = sizeof(suffix) - 1;
    size_t base_len = len;
    if (len > suffix_len && strcmp(input_path + len - suffix_len, suffix) == 0) {
        base_len = len - suffix_len;
    }
    const char *ext = (stage == STAGE_OBJECT) ? ".o" : "";
    size_t ext_len = strlen(ext);

    char *out = xmalloc(base_len + ext_len + 1);
    memcpy(out, input_path, base_len);
    memcpy(out + base_len, ext, ext_len);
    out[base_len + ext_len] = '\0';
    return out;
}

static bool parse_cli_args(int argc, char **argv, CliOptions *out) {
    /* buffers de tamanho argc: nunca pode haver mais flags -I/-D/-O do que
     * argc-1 argumentos totais - cota trivialmente segura sem depender de
     * malloc/Arena antes de sabermos que o parsing foi bem-sucedido */
    const char *include_dirs[argc > 1 ? argc : 1];
    const char *backend_flags[argc > 1 ? argc : 1];
    size_t n_include = 0, n_backend = 0;

    out->stage = STAGE_FULL;
    out->input_path = NULL;
    out->output_path = NULL;
    out->verbose = false;
    out->cc = "cc";

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (strcmp(a, "-T") == 0) { out->stage = STAGE_TOKENS; continue; }
        if (strcmp(a, "-A") == 0) { out->stage = STAGE_AST; continue; }
        if (strcmp(a, "-S") == 0) { out->stage = STAGE_CODEGEN; continue; }
        if (strcmp(a, "-c") == 0) { out->stage = STAGE_OBJECT; continue; }
        if (strcmp(a, "-v") == 0) { out->verbose = true; continue; }

        if (strcmp(a, "-o") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "cdod: -o exige um argumento\n");
                print_usage(argv[0]);
                return false;
            }
            out->output_path = argv[++i];
            continue;
        }
        if (strcmp(a, "-I") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "cdod: -I exige um argumento\n");
                print_usage(argv[0]);
                return false;
            }
            include_dirs[n_include++] = argv[++i];
            continue;
        }
        if (strncmp(a, "--cc=", 5) == 0) {
            out->cc = a + 5;
            continue;
        }
        if (strncmp(a, "-D", 2) == 0 || strncmp(a, "-O", 2) == 0) {
            backend_flags[n_backend++] = a;
            continue;
        }
        if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "cdod: opcao desconhecida '%s'\n", a);
            print_usage(argv[0]);
            return false;
        }

        if (out->input_path) {
            fprintf(stderr, "cdod: apenas um arquivo de entrada e suportado por vez ('%s' e '%s')\n",
                    out->input_path, a);
            print_usage(argv[0]);
            return false;
        }
        out->input_path = a;
    }

    if (!out->input_path) {
        fprintf(stderr, "cdod: nenhum arquivo de entrada informado\n");
        print_usage(argv[0]);
        return false;
    }

    /* copia dos VLAs (locais, morrem no retorno) pra memoria estavel */
    out->include_dirs = NULL;
    out->include_dir_count = n_include;
    if (n_include > 0) {
        const char **copy = xmalloc(n_include * sizeof(char *));
        memcpy(copy, include_dirs, n_include * sizeof(char *));
        out->include_dirs = copy;
    }
    out->backend_flags = NULL;
    out->backend_flag_count = n_backend;
    if (n_backend > 0) {
        const char **copy = xmalloc(n_backend * sizeof(char *));
        memcpy(copy, backend_flags, n_backend * sizeof(char *));
        out->backend_flags = copy;
    }

    /* "Sem -o, cai em stdout (estagios de debug) ou em nome derivado do
     * input (build completo), igual ao gcc" */
    if (!out->output_path && (out->stage == STAGE_OBJECT || out->stage == STAGE_FULL)) {
        out->output_path = derive_default_output(out->input_path, out->stage);
    }

    return true;
}

/* ======================================================================= *
 * Self-tests de desenvolvimento (fora da CLI documentada)
 * ======================================================================= */

static void run_core_selftest(void) {
    Arena a;
    arena_init(&a, 0);

    /* arena: alinhamento */
    char *p1 = ARENA_NEW(&a, char);
    int *p2 = ARENA_NEW(&a, int);
    (void)p1;
    assert(((uintptr_t)p2 % _Alignof(int)) == 0);

    /* arena: transbordo de bloco força um bloco novo, encadeado */
    Arena small;
    arena_init(&small, 64);
    void *first = arena_alloc(&small, 32, 1);
    void *second = arena_alloc(&small, 64, 1); /* não cabe no resto do bloco de 64 */
    assert(first != NULL && second != NULL);
    assert(small.first != small.current);

    /* arena: reset zera a memória já entregue */
    memset(first, 0xAB, 32);
    arena_reset(&small);
    unsigned char *bytes = (unsigned char *)first;
    for (int i = 0; i < 32; i++) assert(bytes[i] == 0);
    arena_destroy(&small);

    /* str: eq / slice */
    Str s1 = STR_LIT("hello world");
    Str hello = str_slice(s1, 0, 5);
    assert(str_eq_cstr(hello, "hello"));
    assert(!str_eq_cstr(hello, "hellox"));

    /* buffer: dobra sobre a arena; um snapshot tirado antes de crescer
     * continua válido (bloco antigo não é reciclado até arena_destroy) */
    Buffer buf;
    buffer_init(&buf, &a, 4);
    buffer_append_cstr(&buf, "ab");
    Str snapshot = buffer_as_str(&buf);
    assert(str_eq_cstr(snapshot, "ab"));
    for (int i = 0; i < 20; i++) buffer_append_char(&buf, 'x');
    assert(str_eq_cstr(snapshot, "ab"));
    assert(buf.len == 22);

    arena_destroy(&a);
    printf("core selftest: OK\n");
}

static void run_ast_selftest(void) {
    Arena a;
    arena_init(&a, 0);

    TopLevelItem *imp = ast_new_import_decl(&a, STR_LIT("matlab"), STR_LIT("mat"), 1);
    assert(imp->kind == TL_IMPORT);
    assert(str_eq(imp->as.import_decl.module_lit, STR_LIT("matlab")));
    assert(str_eq(imp->as.import_decl.alias, STR_LIT("mat")));

    TypeNode *buf_soa_particle = ast_new_type_ident(&a, TMOD_BUFFER | TMOD_SOA, 0, STR_LIT("Particle"), 5);
    assert(buf_soa_particle->modifiers == (TMOD_BUFFER | TMOD_SOA));
    assert(buf_soa_particle->elem_kind == ELEM_IDENT);
    assert(str_eq(buf_soa_particle->as.ident, STR_LIT("Particle")));

    ForeachBinding binding = {0};
    binding.kind = FE_SIMPLE;
    binding.as.simple.type = ast_new_type_ident(&a, 0, 0, STR_LIT("Particle"), 5);
    binding.as.simple.is_ptr = true;
    binding.as.simple.name = STR_LIT("p");

    Stmt *foreach = ast_new_foreach(&a, NULL, binding, NULL, ast_new_block(&a, NULL, 0, 5), 5);
    assert(foreach->kind == STMT_FOREACH);
    assert(foreach->as.foreach_stmt.binding.kind == FE_SIMPLE);
    assert(foreach->as.foreach_stmt.binding.as.simple.is_ptr);
    assert(str_eq(foreach->as.foreach_stmt.binding.as.simple.name, STR_LIT("p")));
    assert(foreach->line == 5);

    arena_destroy(&a);
    printf("ast selftest: OK\n");
}

/* ======================================================================= *
 * main
 * ======================================================================= */

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--core-selftest") == 0) {
            run_core_selftest();
            return EXIT_SUCCESS;
        }
        if (strcmp(argv[i], "--ast-selftest") == 0) {
            run_ast_selftest();
            return EXIT_SUCCESS;
        }
    }

    CliOptions opts;
    if (!parse_cli_args(argc, argv, &opts)) return EXIT_FAILURE;

    if (opts.verbose) {
        fprintf(stderr, "cdod: entrada='%s' saida='%s' estagio=%s cc=%s\n", opts.input_path,
                opts.output_path ? opts.output_path : "(stdout)", stage_name(opts.stage), opts.cc);
        for (size_t i = 0; i < opts.include_dir_count; i++) {
            fprintf(stderr, "cdod: -I %s\n", opts.include_dirs[i]);
        }
        for (size_t i = 0; i < opts.backend_flag_count; i++) {
            fprintf(stderr, "cdod: flag de backend %s\n", opts.backend_flags[i]);
        }
    }

    Arena a;
    arena_init(&a, 0);
    int status = driver_run(&a, &opts, argv[0]);
    arena_destroy(&a);
    return status;
}
