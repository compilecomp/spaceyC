#ifndef SPACEYC_ASSEMBLY_H
#define SPACEYC_ASSEMBLY_H

#include "scstd/base.h"
#include "instruction.h"
#include "target.h"
#include "symbol.h"

/*
 * Assembly text writer (design sections 4.9, 5.3; milestone M5).
 *
 * The writer streams the canonical spool to GNU assembler Intel
 * syntax text: it reads one record at a time through sc_spool_read
 * and formats it through a reusable output buffer. It never holds
 * a second copy of the instruction stream in RAM (design 5.3, 6.1:
 * no duplicated function code) and never uses stdio (design 4.9:
 * a small custom formatter through a reusable buffer, writes
 * through the scstd file layer).
 *
 * The writer renders: the syntax profile header (from the target
 * description, never hardcoded), function labels from the spool
 * header name, local labels as .Lsc_<function>_<label> (design
 * 3.7), register operands through sc_target_resource_spelling,
 * memory operands including RIP relative symbol forms, immediates,
 * and structural records (tombstones are skipped; the M5 writer
 * consumes finalized spools).
 *
 * Output is transactional (design 4.9): the writer writes to a
 * temporary path supplied by the caller and the caller publishes
 * with a same directory rename after the whole compilation
 * succeeds; the writer itself never touches the final path.
 */

typedef struct SC_AsmWriter SC_AsmWriter;

/*
 * Creates a writer over one FINALIZED spool (sc_spool_finalize
 * must have succeeded; label validation is the spool's, design
 * 3.7). An unfinalized spool is rejected with SC_INVALID_ARGUMENT
 * (checked through sc_spool_finalized). target is the description
 * bound to the spool; symbols is the live symbol table used to
 * render symbol operands (stable symbol ids to names; design
 * 3.3). scratch is borrowed for the formatting buffer. The spool
 * is read only for the writer's lifetime.
 */
SC_Status sc_asm_create(SC_AsmWriter **out, const SC_Spool *spool,
                        const SC_TargetDesc *target,
                        SC_SymbolTable *symbols,
                        SC_Arena *scratch);

void sc_asm_destroy(SC_AsmWriter *writer);

/*
 * Writes the whole function as text to fd (an open, writable
 * descriptor; the caller owns it). Emits the syntax header, the
 * function label and marker comments, every surviving record in
 * order, and the function end. Every write and flush result is
 * checked (design 4.9); a short write is retried, EINTR is
 * retried, and a hard failure returns SC_IO_ERROR with the
 * descriptor left open (the caller closes).
 */
SC_Status sc_asm_write_function(SC_AsmWriter *writer, int fd);

/*
 * Statistics for --stats (design 10.3): text bytes written,
 * records rendered, tombstones skipped.
 */
uint64_t sc_asm_stat_bytes(const SC_AsmWriter *writer);
uint64_t sc_asm_stat_records(const SC_AsmWriter *writer);
uint64_t sc_asm_stat_skipped(const SC_AsmWriter *writer);

#endif
