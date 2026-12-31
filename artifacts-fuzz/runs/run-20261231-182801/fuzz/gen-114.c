typedef unsigned long ulong_t;/* emi note */

/* emi block *//* emi note */
int plain_counter;
ulong_t wide_counter;
const int *readonly_view;
volatile int flags;/* emi note */
double samples[64];
char name[32];
extern long shared_total;
static			\
			unsigned module_local;

/* emi block */
int (*step)(int, double);/* emi note */
void log_message(const char *text);/* emi note */
static_assert(1, "stable");
