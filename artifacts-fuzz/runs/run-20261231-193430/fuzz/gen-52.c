#define LIMIT 64

#define WIDE(x) x/* emi note */
/* emi block */
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
/* emi block */
int too_small;
#endif
#undef WIDE
#define WIDE(x) W x
/* emi block */
int after_redefine;
