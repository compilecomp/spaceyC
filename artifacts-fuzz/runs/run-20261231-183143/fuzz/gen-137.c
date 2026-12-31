typedef unsigned long ulong_t;

int plain_counter;
ulong_t wide_counter;
const int *readonly_view;

volatile int flags;/* emi note */
/* emi block *//* emi note */

double samples[64];
/* emi block */
/* emi block */
char name[32];
extern long shared_total;
static unsigned module_local;
int (*step)(int, double);/* emi note */
void log_message(const char *text);
/* emi block */
static_assert(1, "stable");
