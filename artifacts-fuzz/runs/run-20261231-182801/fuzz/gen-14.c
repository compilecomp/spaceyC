typedef unsigned long ulong_t;
/* emi block *//* emi note */

int plain_counter;
ulong_t wide_counter;/* emi note */
const int *readonly_view;
volatile int flags;

double samples[64];/* emi note */
char name[32];
/* emi block */
/* emi block *//* emi note */
extern long shared_total;
static unsigned module_local;
int (*step)(int, double);
void log_message(const char *text);
static_assert(1,						"stable");
