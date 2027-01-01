#define LIMIT 64

/* emi block */
#define WIDE(x) x

#define JOIN(a,  \
   b) a ## b
/* emi block */
#define TEXT(x) # x
int joined[LIMIT];
int pasted[JOIN(3, 2)];
/* emi block */
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
int too_small;
#endif
#undef		WIDE
#define WIDE(x) W x
int after_redefine;
/* emi block */
