#ifndef SPACEYC_SYMBOL_H
#define SPACEYC_SYMBOL_H

#include "scstd/base.h"

/*
 * Symbol and scope representation (design section 3.5).
 *
 * Open addressed hash table with compact entries and a separate
 * symbol array in translation unit lifetime arena storage. Names
 * are interned ids from src/interner.h; this table never touches
 * spelling bytes. The probing key is the (namespace, name_id) pair,
 * which is exact because the interner assigns one id per spelling.
 *
 * Namespaces (design section 3.5): ordinary identifiers, tags,
 * labels, and members are distinct key spaces. This table hosts the
 * ordinary and tag namespaces now. The label and member namespaces
 * use the same key space mechanism; their per function and per
 * aggregate containers arrive with milestones M6 and M8.
 *
 * Scope exit restores shadowed bindings through an undo log and an
 * insertion watermark (design section 3.5). Undo entries are keyed
 * by (namespace, name_id), never by bucket slot, so a growth rehash
 * never invalidates a pending rollback. Scope exit never frees
 * individual symbols: the symbol array is rewound to the watermark
 * and dead records are reused by later scopes.
 *
 * Module boundary (design section 3.2): this module owns identifier
 * bindings, scopes, and stable symbol ids. It emits no diagnostics;
 * insertion conflicts are reported through the status taxonomy and
 * the parser diagnoses. Storage: static singleton state in symbol.c,
 * arena owned, create and destroy only (codebase pattern documented
 * in src/interner.c).
 *
 * Lifetime: one table per translation unit. Stable records live
 * until sc_symbol_table_destroy. A symbol index is invalidated by a
 * scope pop that rewinds the array below it; users that must survive
 * a pop relookup by name.
 */

/* Symbol kinds (design section 3.5 namespace distinctions). */
typedef enum {
    SC_SYMBOL_OBJECT = 0,
    SC_SYMBOL_FUNCTION,
    SC_SYMBOL_TYPEDEF,
    SC_SYMBOL_ENUMERATOR,
    SC_SYMBOL_TAG,
    SC_SYMBOL_MEMBER, /* reserved: containers arrive with M8 */
    SC_SYMBOL_LABEL   /* reserved: containers arrive with M6 */
} SC_SymbolKind;

/* Key spaces (design section 3.5). */
typedef enum {
    SC_NS_ORDINARY = 0,
    SC_NS_TAG,
    SC_NS_LABEL, /* reserved: containers arrive with M6 */
    SC_NS_MEMBER /* reserved: containers arrive with M8 */
} SC_SymNamespace;

/*
 * Flag bits. Linkage and storage duration are recorded per binding;
 * the parser sets them from the declaration specifiers at M4.
 */
#define SC_SYMBOL_FLAG_NONE              ((uint16_t)0u)
#define SC_SYMBOL_FLAG_STATIC_STORAGE    ((uint16_t)1u << 0)
#define SC_SYMBOL_FLAG_EXTERNAL_LINKAGE  ((uint16_t)1u << 1)
#define SC_SYMBOL_FLAG_INTERNAL_LINKAGE  ((uint16_t)1u << 2)
#define SC_SYMBOL_FLAG_DEFINED           ((uint16_t)1u << 3)
#define SC_SYMBOL_FLAG_TENTATIVE         ((uint16_t)1u << 4)

/* Scope kinds (C23 6.2.1). */
typedef enum {
    SC_SCOPE_FILE = 0,
    SC_SCOPE_FUNCTION,
    SC_SCOPE_BLOCK,
    SC_SCOPE_PROTOTYPE
} SC_ScopeKind;

/*
 * Canonical record (design section 3.5). hash is the probing hash of
 * the (namespace, name_id) key, stored so lookups and growth rehash
 * without touching spellings. stack_offset is the frame slot of an
 * automatic object; it is written by the frame allocator at M6 and
 * stays 0 in this milestone.
 */
typedef struct {
    uint64_t hash;
    uint32_t name_id;
    uint32_t type_id;
    uint32_t scope_id;
    int32_t stack_offset;
    uint16_t kind;
    uint16_t flags;
} SC_Symbol;

/* Sentinel: no symbol. */
#define SC_SYMBOL_INDEX_NONE UINT32_MAX
/* Sentinel: the file scope has no parent. */
#define SC_SCOPE_NONE UINT32_MAX

typedef struct SC_SymbolTable SC_SymbolTable;

/*
 * Creates the singleton table with the file scope already pushed.
 * Returns NULL only when an internal arena cannot be initialized.
 * Only one table may be live at a time; a second create while the
 * singleton exists is rejected with NULL (caller error, tested).
 */
SC_SymbolTable *sc_symbol_table_create(void);

/*
 * Releases every arena of the live table and marks it dead, so a
 * destroy and create sequence reuses clean state. When no table is
 * live the call changes nothing. The handle follows the codebase
 * singleton pattern documented in src/interner.c: one table may be
 * live at a time, so the call releases the live table.
 */
void sc_symbol_table_destroy(SC_SymbolTable *table);

/*
 * Pushes a child scope of the current scope. The file scope cannot
 * be pushed again; the kind must be one of the four above. The new
 * scope becomes current until popped.
 */
SC_Status sc_symbol_scope_push(SC_SymbolTable *table,
                               SC_ScopeKind kind, uint32_t *scope_id);

/*
 * Pops the current scope, restoring every binding it shadowed and
 * rewinding the symbol array to the scope watermark. Dead records
 * stay in arena capacity and are reused by later scopes. Popping
 * the file scope is rejected with SC_INVALID_ARGUMENT; a scope with
 * a scope pushed on top of it cannot be popped (pop in stack order).
 */
SC_Status sc_symbol_scope_pop(SC_SymbolTable *table);

/* Current scope id. */
uint32_t sc_symbol_scope_current(const SC_SymbolTable *table);

/*
 * Parent scope id, or SC_SCOPE_NONE for the file scope. An out of
 * range id aborts the contract; test builds assert.
 */
uint32_t sc_symbol_scope_parent(const SC_SymbolTable *table,
                                uint32_t scope_id);

/*
 * Scope kind. An out of range id aborts the contract; test builds
 * assert.
 */
SC_ScopeKind sc_symbol_scope_kind(const SC_SymbolTable *table,
                                  uint32_t scope_id);

/*
 * Insertion outcomes. SC_SYMBOL_SAME_SCOPE_EXISTS is not a table
 * error: C23 permits redeclaring a typedef name in the same scope
 * when the type is the same, so the parser decides legality from
 * the returned existing record.
 */
typedef enum {
    SC_SYMBOL_INSERTED = 0, /* fresh binding in the current scope */
    SC_SYMBOL_SHADOWED,     /* fresh binding hiding an outer binding */
    SC_SYMBOL_SAME_SCOPE_EXISTS /* the key is bound in this scope */
} SC_SymbolInsertStatus;

/*
 * Binds (ns, name_id) in the current scope. On INSERTED or SHADOWED
 * the new record index is returned through index and the undo log
 * records the hidden binding, if any. On SAME_SCOPE_EXISTS the
 * existing record index is returned through index, the table is
 * unchanged, and the status is SC_OK. name_id 0 is reserved by the
 * interner for "not interned" and is rejected. kind MEMBER and
 * LABEL, and namespaces NS_LABEL and NS_MEMBER, are rejected with
 * SC_INVALID_ARGUMENT until their containers exist (diagnosed
 * honestly, never silently accepted).
 */
SC_Status sc_symbol_insert(SC_SymbolTable *table, SC_SymNamespace ns,
                           uint32_t name_id, SC_SymbolKind kind,
                           uint32_t type_id, uint16_t flags,
                           SC_SymbolInsertStatus *status,
                           uint32_t *index);

/*
 * Returns the innermost visible record index for the key, or
 * SC_SYMBOL_INDEX_NONE when the name is unbound in every enclosing
 * scope or no table is live.
 */
uint32_t sc_symbol_lookup(const SC_SymbolTable *table,
                          SC_SymNamespace ns, uint32_t name_id);

/*
 * Returns the record for an index, or NULL when the index is the
 * sentinel or out of range (caller error; test builds assert).
 */
const SC_Symbol *sc_symbol_get(const SC_SymbolTable *table,
                               uint32_t index);

/*
 * Updates the type id and flag bits of one live symbol record in
 * place. index must be a live record index. This is the parser's
 * redeclaration merge path (a compatible redeclaration adopts the
 * more complete type and accumulates the tentative bit); no other
 * field changes. Contract extension recorded for milestone M4.
 */
SC_Status sc_symbol_merge(SC_SymbolTable *table, uint32_t index,
                          uint32_t type_id, uint16_t flags);

/* Number of live records (watermark of the symbol array). */
size_t sc_symbol_count(const SC_SymbolTable *table);

/* Number of scopes, the file scope included. */
size_t sc_symbol_scope_count(const SC_SymbolTable *table);

#endif
