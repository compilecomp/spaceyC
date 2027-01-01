#define LIMIT   64
/* emi note */
#define WIDE(x) x
/* emi block */

#define  JOIN(a, b) a ## b
#define TEXT(x) # x
/* emi block */
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
/* emi block */
int big_enough;
#else
int too_small;
#endif

#undef WIDE
#define WIDE(x) W x
int after_redefine;
