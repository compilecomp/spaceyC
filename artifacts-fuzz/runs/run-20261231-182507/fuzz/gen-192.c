#define LIMIT 64

#define WIDE(x) x
/* emi block */
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[LIMIT];/* emi note */
/* emi block */
int pasted[JOIN(3, 2)];/* emi note */
/* emi block */
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
int too_small;
/* emi block */
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
