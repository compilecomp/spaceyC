typedef unsigned long ulong_t;


int plain_counter;
ulong_t wide_counter;
const int *readonly_view;
volatile int flags;
double samples[64];
/* emi block */
char name[32];
/* emi block */
extern long shared_total;
static unsigned module_local;/* emi note */
int (*step)(int, double);
void log_message(const char *text);
/* emi block */
static_assert(1, "stable");
