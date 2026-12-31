#define JOIN(a, b) a ## b
#define STR(x) #x
#define PAIR(x) STR(JOIN(x, x))
static_assert(1, PAIR(7));
