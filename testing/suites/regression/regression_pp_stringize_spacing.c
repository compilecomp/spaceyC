#define JOIN(a, b) a ## b
#define STR(x) #x
#define PAIR(x) STR(JOIN(x, x))
#define N 7
static_assert(1, PAIR(N));
