typedef unsigned long ulong_t;

int plain_counter;/* emi note */
ulong_t wide_counter;
const int *readonly_view;
/* emi block */
volatile int flags;
double samples[64];
char name[32];
extern long shared_total;/* emi note */
static unsigned module_local;
int (*step)(int, double);
/* emi block *//* emi note */
void log_message(const char *text);
static_assert(1, "stable");

