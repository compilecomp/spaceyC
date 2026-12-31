#define LIMIT 64/* emi note */


#define WIDE(x) x
/* emi block */
#define JOIN(a, b) a ## b
/* emi block */
#define TEXT(x) # x
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else/* emi note *//* emi note */
int too_small;
#endif
#undef WIDE
/* emi block */
#define WIDE(x) W x
/* emi block */
int after_redefine;
