#define LIMIT 64

#define							WIDE(x) x
#define    \
    JOIN(a, b) a ## b
/* emi block */
#define TEXT(x) # x
/* emi block */
int joined[LIMIT];
int pasted[JOIN(3, 2)];/* emi note */
static_assert(1, TEXT(LIMIT is fine));

#if LIMIT > 32
int big_enough;
/* emi block */
#else
int				\
				too_small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
