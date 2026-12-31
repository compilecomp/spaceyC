#define LIMIT 64

/* emi block */
#define WIDE(x) x
#define JOIN(a, b) a  \
  ## b

#define TEXT(x) # x
int joined[LIMIT];/* emi note */
int pasted[JOIN(3, 2)];
static_assert(1, TEXT(LIMIT is fine));
/* emi block */
#if LIMIT > 32
int big_enough;
/* emi block *//* emi note */
#else
int too_small;
#endif
#undef WIDE
#define WIDE(x) W x/* emi note */
int after_redefine;/* emi note */
