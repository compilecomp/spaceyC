#ifndef SPACEYC_INTERNER_H
#define SPACEYC_INTERNER_H

#include "scstd/base.h"

/*
 * Identifier interner (design sections 2.2 macro ownership, 3.3).
 *
 * Macro replacement-list identifier spellings and CLI macro names
 * are interned once into translation-unit-lifetime storage so no
 * token produced by expansion dereferences a source mapping that
 * may be unmapped. The interner owns its arena; interned spellings
 * live until sc_interner_destroy.
 *
 * Implementation notes: open-addressed hash keyed by the full
 * spelling, bucket storage in two alternating arenas (scstd/hash
 * growth discipline), spellings copied once into the string arena.
 * ID 0 is reserved for "not interned"; the first interned ID is 1.
 */
typedef struct SC_Interner SC_Interner;

SC_Interner *sc_interner_create(void);
void sc_interner_destroy(SC_Interner *interner);

/* Interns (or returns the existing ID for) the exact spelling. A
 * NULL interner or NULL id out is rejected with SC_INVALID_ARGUMENT;
 * a {NULL, nonzero} spelling is rejected the same way. */
SC_Status sc_interner_intern(SC_Interner *interner, SC_String spelling,
                             uint32_t *id);

/* Looks up without interning. Returns 0 when absent (including a
 * NULL interner or a {NULL, nonzero} spelling). */
uint32_t sc_interner_lookup(const SC_Interner *interner, SC_String spelling);

/* Returns the interned spelling for an ID. Aborts the contract for
 * id 0 or an out-of-range id (caller error); test builds assert. */
SC_String sc_interner_spelling(const SC_Interner *interner, uint32_t id);

/* Diagnostics/statistics. */
size_t sc_interner_count(const SC_Interner *interner);

#endif
