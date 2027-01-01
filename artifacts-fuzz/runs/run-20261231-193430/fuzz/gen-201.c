#define LIMIT 64

#define WIDE(x) x
#define \
 JOIN(a, b) a ## b/* emi note */
#define TEXT(x) # x
int    joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
/* emi block */
int big_enough;
#else/* emi note */
int   too_small;
#endif
/* emi block */
#undef WIDE
/* emi block */
#define WIDE(x) W x
int after_redefine;
