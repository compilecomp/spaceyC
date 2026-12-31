#define LIMIT 64

#define WIDE(x)		\
			x
#define JOIN(a, \
  b) a ## b
#define TEXT(x) # x
/* emi block */
int joined[LIMIT];
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
int too_small;/* emi note */
#endif
#undef WIDE/* emi note */
#define WIDE(x) W x
int after_redefine;
/* emi block */
