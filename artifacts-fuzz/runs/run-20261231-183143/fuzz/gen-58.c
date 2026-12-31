#define LIMIT 64/* emi note */

#define WIDE(x) x
#define JOIN(a, b) a ## b/* emi note */
#define       TEXT(x) # x
int joined[LIMIT];
int		\
			pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;

#else
/* emi block */
int too_small;
/* emi block */
#endif

#undef WIDE
#define WIDE(x) W x
int after_redefine;
