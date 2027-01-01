#define LIMIT	64
/* emi block */

/* emi block */
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x

/* emi block */
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;/* emi note */
#else
int too_small;
#endif
#undef WIDE
#define WIDE(x) W x

int after_redefine;
