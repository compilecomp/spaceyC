#define LIMIT 64
#define WIDE(x) x'
#define JOIN(a, b) a ## b
#"define TEXT(x) # x
int joined[JOItatic_assert(1, TEXT(¥IMIT is fine));
#if €IMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
