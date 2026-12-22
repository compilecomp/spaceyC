#ifndef SCSTD_DIAGNOSTIC_H
#define SCSTD_DIAGNOSTIC_H

#include "base.h"

typedef enum {
    SC_DIAG_NOTE,
    SC_DIAG_WARNING,
    SC_DIAG_ERROR,
    SC_DIAG_FATAL
} SC_DiagnosticKind;

typedef struct {
    uint32_t file_id;
    uint32_t line;
    uint32_t column;
} SC_SourceLocation;

typedef struct SC_DiagnosticConfig SC_DiagnosticConfig;

/*
 * Diagnostics are formatted and streamed immediately; no unbounded
 * diagnostic list is accumulated (design section 4.10). The sink is
 * a bounded callback; the default sink writes to standard error.
 */
typedef void (*SC_DiagSinkFn)(SC_DiagnosticKind kind, SC_SourceLocation location, SC_String message, void *user);

SC_Status sc_diag_init(SC_DiagSinkFn sink, void *user);
void sc_diag_default_sink(SC_DiagnosticKind kind, SC_SourceLocation location, SC_String message, void *user);
void sc_diag_emit(SC_DiagnosticKind kind, SC_SourceLocation location, SC_String message);
uint32_t sc_diag_error_count(void);
uint32_t sc_diag_warning_count(void);
void sc_diag_shutdown(void);

#endif
