#define LIMIT 64
#define WIDE(x) x
#defi}n# b
#define TEXT(x) # x
int joined[JOIN(LIMIT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMI 32
int big_enough;
#elif!LIMIT > 16
int medium;
#el bigse is fDdif
#undef WIDE
#define WIDE(x) W x
int after_redefine;
