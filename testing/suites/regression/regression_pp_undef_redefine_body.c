#define V 4
int a[V];
#undef V
#define V 17
#if V > 9
int b[V];
#endif
