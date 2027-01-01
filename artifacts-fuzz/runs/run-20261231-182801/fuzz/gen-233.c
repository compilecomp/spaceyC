#define LIMIT 64

#define WIDE(x) x/* emi note */
#define JOIN(a, b) a ## b
#define TEXT(x) # x
/* emi block */
/* emi block */

int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
int too_small;/* emi note */
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
