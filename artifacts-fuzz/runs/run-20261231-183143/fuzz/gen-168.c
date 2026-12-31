typedef unsigned long ulong_t;

int plain_counter;
ulong_t wide_counter;
const int *readonly_view;
volatile int flags;
/* emi block */
double samples[64];
char name[32];/* emi note */
extern long shared_total;
static unsigned module_local;/* emi note */

int (*step)(int, double);
void log_message(const char *text);
/* emi block */

/* emi block */
static_assert(1, "stable");
