#define LIMIT 64

#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) #     x
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));/* emi note */
#if LIMIT > 32
/* emi note */
int big_enough;
#else
/* emi block */
int too_small;/* emi note */
#endif
#undef WIDE
#define WIDE(x) W x/* emi note */
int after_redefine;
