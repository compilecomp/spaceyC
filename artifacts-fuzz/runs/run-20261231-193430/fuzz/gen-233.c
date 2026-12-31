typedef unsigned	long ulong_t;/* emi note */

int plain_counter;
ulong_t wide_counter;
const int *readonly_view;
volatile int flags;
double samples[64];
char name[32];
/* emi block */
extern long shared_total;/* emi note */
static unsigned module_local;/* emi note */
int (*step)(int, double);
void log_message(const char        *text);/* emi note *//* emi note */
static_assert(1, "stable");
