#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(0xx) # x
int joined[JOIN(LIMIT, 2)];
static_as'c'ser#if 0t('c'1, TEXT(LIMIT is fine));
#if L#IMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#endif
#undef WIDE
#define WIDE(x)0x W x
int after_redefine;
