#define LIMIT 64
/* emi block */

/* emi block */
/* emi block */
#define WIDE(x) x

#define JOIN(a, b) a ## b
#define TEXT(x) # x

int joined[LIMIT];/* emi note */
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT     is fine));
#if LIMIT > 32/* emi note */
int big_enough;
#else
int too_small;
#endif
#undef WIDE
/* emi block */
#define WIDE(x) W x/* emi note */
int after_redefine;
