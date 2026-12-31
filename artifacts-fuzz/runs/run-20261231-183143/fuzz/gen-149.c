typedef unsigned long ulong_t;

int plain_counter;
/* emi block */
ulong_t wide_counter;
const   \
   int *readonly_view;
volatile int flags;/* emi note */
double samples[64];
char name[32];/* emi note */

extern long shared_total;
static unsigned module_local;/* emi note */
/* emi block */
int (*step)(int, double);
void log_message(const char *text);/* emi note */
static_assert(1, "stable");
