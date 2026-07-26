/*
    FILE: diagnostics.h
    DESC: relato de erros arquivo:linha para os estagios do compilador
          (usado pelo codegen para casos como ambiguidade de overload)
    AUTHOR: Andre Cavalcante
    DATE: July, 2026
    LICENSE: MIT
*/

#ifndef CDOD_DIAGNOSTICS_H
#define CDOD_DIAGNOSTICS_H

#include <stdbool.h>

void diag_reset(void);
void diag_error(const char *file, int line, const char *fmt, ...);
bool diag_had_error(void);

#endif /* CDOD_DIAGNOSTICS_H */
