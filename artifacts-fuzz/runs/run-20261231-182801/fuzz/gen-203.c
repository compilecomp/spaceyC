typedef unsigned long ulong_t;
/* emi note */
int plain_counter;
ulong_t wide_counter;
const int *readonly_view;
/* emi block */
volatile int					flags;/* emi note */
double samples[64];
char name[32];

extern long shared_total;
static unsigned module_local;
int (*step)(int, double);
void log_message(const char *text);
static_assert(1, "stable");/* emi note */
