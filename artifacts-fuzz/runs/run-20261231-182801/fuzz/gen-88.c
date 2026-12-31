typedef unsigned long ulong_t;

int plain_counter;
ulong_t wide_counter;
/* emi block */
const int *readonly_view;
/* emi block */
volatile int flags;
double samples[64];
char name[32];
extern long shared_total;
static unsigned module_local;
int (*step)(int, double);

/* emi block */

void log_message(const char *text);
static_assert(1, "stable");
/* emi block */
