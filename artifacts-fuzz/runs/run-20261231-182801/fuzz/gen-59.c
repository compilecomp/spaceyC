#define LIMIT 64

#define WIDE(x) x
/* emi block */
#define JOIN(a, b)							a ## b
#define			TEXT(x) # x
/* emi block *//* emi note */
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
/* emi block */
int too_small;
#endif
/* emi block */
/* emi block */
#undef WIDE
#define WIDE(x) W x
int after_redefine;
