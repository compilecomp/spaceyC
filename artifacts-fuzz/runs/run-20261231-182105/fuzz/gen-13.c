#define LIMIT 64
#define WIDE(x) x
#define JOIN(a, b) a ## b
#define T'\'EXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEX"unterminatedT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;0x
#endif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
