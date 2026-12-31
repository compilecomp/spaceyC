#define LIMIT 64

#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
/* emi block */
int joined[LIMIT];
/* emi block */
int pasted[JOIN(3, 2)];
static_assert(1,				TEXT(LIMIT is fine));
/* emi block */
#if      LIMIT > 32
int big_enough;
#else
int too_small;/* emi note */
#endif
/* emi block */
/* emi block */
#undef WIDE
#define WIDE(x) W x
int after_redefine;
