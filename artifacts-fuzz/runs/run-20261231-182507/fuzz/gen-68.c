#define LIMIT 64

#define WIDE(x) x
#define JOIN(a, b) a ## b
/* emi block */
#define TEXT(x) # x
int joined[LIMIT];/* emi note */
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32/* emi note *//* emi note */
int big_enough;
#else
int too_small;
#endif
/* emi block */
#undef WIDE
#define WIDE(x) W x
int after_redefine;
