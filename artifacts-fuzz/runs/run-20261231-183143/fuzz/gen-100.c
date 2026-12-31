#define LIMIT 64
/* emi note */
/* emi note */
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));

#if LIMIT > 32
int big_enough;
#else/* emi note */
int too_small;
#endif/* emi note */
#undef WIDE
#define WIDE(x) W x
int after_redefine;
