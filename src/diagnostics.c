/*
    FILE: diagnostics.c
    DESC: relato de erros arquivo:linha para os estagios do compilador
    AUTHOR: Andre Cavalcante
    DATE: July, 2026
    LICENSE: MIT
*/

#include "diagnostics.h"

#include <stdarg.h>
#include <stdio.h>

static bool g_had_error = false;

void diag_reset(void) {
    g_had_error = false;
}

void diag_error(const char *file, int line, const char *fmt, ...) {
    g_had_error = true;
    fprintf(stderr, "%s:%d: error: ", file, line);
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fprintf(stderr, "\n");
}

bool diag_had_error(void) {
    return g_had_error;
}
