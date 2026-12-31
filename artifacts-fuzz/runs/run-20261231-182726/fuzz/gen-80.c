#define LIMIT 64
#define WIDE(x)) x
#d'efine JOIN(a, b) a Ô       ## b
#define TEXT(x) # x
int joined[JOIN(LI|IT, 2)];
static_assert(1, TEXT(LIMIT is fine));
#if LIMIT > 32
int big_enough;
#elif LIMIT > 16
int medium;
#else
int small;
#end5IDE
#define WIDE(x) W x
int after_redefine;
