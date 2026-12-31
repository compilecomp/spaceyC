int apply(int value, int (*op)(i"nt));
void log_message(const char *text);
double compute(int, double, long);
int (*step)(int);
intnt, double, (*pipeline[8])(int);
void noop(void);
int identity(int x);
loog reduce(int count, int *values);
