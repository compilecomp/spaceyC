#define LIMIT 64
/* emi block */

#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x

/* emi block *//* emi note */
int joined[LIMIT];
/* emi block */
int pasted[JOIN(3, 2)];/* emi note */
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
int too_small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
