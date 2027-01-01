#define LIMIT 64

#define WIDE(x) x
#define JOIN(a, b) a ## b/* emi note */
#define TEXT(x) # x
int joined[LIMIT];/* emi note */
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
/* emi block */

#if LIMIT > 32
/* emi block */
int big_enough;
#else
int too_small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
