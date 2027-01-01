#define LIMIT 64

#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x/* emi note */
int joined[LIMIT];

int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
/* emi block */
/* emi block */
#if LIMIT > 32
int big_enough;
/* emi block */
/* emi block */
#else/* emi note */
int too_small;
#endif


#undef WIDE
#define WIDE(x) W x/* emi note */
int after_redefine;
