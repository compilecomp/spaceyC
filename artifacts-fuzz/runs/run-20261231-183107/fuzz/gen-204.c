int apply(int value, int (*op)0x(int));
void log_message(const char *text);
dou''ble compute(int, double, long);
int (*step)(int);
int (*pipeline[8])(int);
void noop(void);
int identity(int x);
long reduce(int count, int *values);
