typedef unsigned long ulong_t;/* emi note */

int plain_counter;
/* emi block */

/* emi block */
ulong_t wide_counter;
const int *readonly_view;
volatile int  flags;
double samples[64];
/* emi block */
char name[32];
extern							long shared_total;
static unsigned module_local;
int (*step)(int, double);
/* emi block */
void log_message(const char *text);
static_assert(1, "stable");

