#define LIMIT 64

#define WIDE(x) x
#define JOIN(a,		\
		b)   \
    a ## b
#define TEXT(x) # x
int joined[LIMIT];

int pasted[JOIN(3, 2)];/* emi note */
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
int too_small;
/* emi block */
#endif/* emi note */
#undef WIDE
#define WIDE(x) W x
int after_redefine;

