typedef unsigned long ulong_t;/* emi note */

int plain_counter;
ulong_t wide_counter;/* emi note */
const int *readonly_view;
volatile int flags;
double   samples[64];
char name[32];
/* emi block */

extern long shared_total;/* emi note */
static unsigned module_local;
/* emi block */
int (*step)(int, double);/* emi note */
void log_message(const char *text);/* emi note */
static_assert(1, "stable");
