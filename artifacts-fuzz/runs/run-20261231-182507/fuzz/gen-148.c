#define LIMIT						64

#define WIDE(x) x

#define JOIN(a, b) a ##   b
#define TEXT(x) # x/* emi note *//* emi note */
int joined[LIMIT];/* emi note */
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#else
/* emi block *//* emi note */
int too_small;
#endif
#undef WIDE
#define WIDE(x) W       x

int after_redefine;
