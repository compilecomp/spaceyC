#define LIMIT 64

#define WIDE(x) x/* emi note */
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[LIMIT];

int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));

#if LIMIT > 32/* emi note */
int big_enough;
#else
/* emi block */
int too_small;

/* emi block */

#endif
#undef WIDE
/* emi block */
#define WIDE(x) W x
int after_redefine;
