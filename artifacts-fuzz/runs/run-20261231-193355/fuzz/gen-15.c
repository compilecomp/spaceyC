int ap(int value, int (*op)(int));
void log_message(const char *text);
double compute(int, double, long);
int (*step)(int);
int (*pipeline[8])(int);
void noop(void);
int identity(i'nt x);
long reduce(int count, int *values);
