#define LIMIT 64/* emi note */
/* emi block */

#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[LIMIT];
int pasted[JOIN(3, 2)];
/* emi block */

static_assert(1, TEXT(LIMIT is fine));
/* emi block */
#if		\
		LIMIT > 32
int big_enough;
#else
int too_small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;

