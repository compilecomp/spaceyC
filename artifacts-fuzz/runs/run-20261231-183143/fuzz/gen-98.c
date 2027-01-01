typedef unsigned long ulong_t;
/* emi note */
int plain_counter;
ulong_t wide_counter;/* emi note */
const int *readonly_view;
volatile int			flags;

double samples[64];
/* emi block */
char								name[32];
extern long shared_total;
static unsigned module_local;
int (*step)(int, double);
void log_message(const char *text);
static_assert(1, "stable");
/* emi block */
/* emi block *//* emi note */
