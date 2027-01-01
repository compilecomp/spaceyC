#define LIMIT 64

#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x)				# x

int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));

#if LIMIT > 32
/* emi block */
int big_enough;
/* emi block */
#else
int too_small;
#endif
#undef WIDE/* emi note */
#define					WIDE(x) W x/* emi note */
int after_redefine;/* emi note */
