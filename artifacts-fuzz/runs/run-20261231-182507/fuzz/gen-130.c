#define LIMIT 64

#define WIDE(x) x
#define JOIN(a, b) a ## b
/* emi block */
#define TEXT(x) # x
int joined[LIMIT];
/* emi block */
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
/* emi block */
/* emi block */
#if LIMIT > 32/* emi note */
int big_enough;
#else/* emi note */
int too_small;
#endif
#undef WIDE/* emi note */
#define WIDE(x) W x
int after_redefine;
