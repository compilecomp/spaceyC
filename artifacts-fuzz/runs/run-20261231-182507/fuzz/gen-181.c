typedef unsigned long ulong_t;
/* emi block */

int plain_counter;
ulong_t wide_counter;/* emi note */
/* emi block */
const int *readonly_view;/* emi note */
volatile int flags;
double samples[64];
char name[32];
extern long shared_total;
static unsigned module_local;
int (*step)(int, double);/* emi note */
void log_message(const char *text);
/* emi block */
static_assert(1, "stable");
