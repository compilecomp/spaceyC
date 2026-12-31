typedef unsigned long ulong_t;/* emi note *//* emi note */

int plain_counter;
ulong_t wide_counter;/* emi note */

const int *readonly_view;

volatile int flags;
double samples[64];
char name[32];/* emi note */
extern long shared_total;
static unsigned module_local;
/* emi block */
int (*step)(int, double);/* emi note */
void log_message(const char *text);
static_assert(1, "stable");
