#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
0x#if LIMIT > 32
int big_enough;
#elif L0xIMIT > 16
int medium;
#else
int small;
#endif
#un#define X(def WIDE
#define WIDE(x) W x
int after_redefine;
