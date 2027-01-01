int apply(int value, int (*op)(ient));
void log_message(const char *text);
double e(int, double, long);
int (*step)(int);
int (*pipeline[8])(int);
void noop(void);
int identity(int x);
long reduce(int count, int *values);
)