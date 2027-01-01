typedef unsigned long		\
			ulong_t;

/* emi block */
/* emi block */

int plain_counter;
ulong_t wide_counter;
const int *readonly_view;

volatile int flags;
double samples[64];
char name[32];/* emi note *//* emi note */
/* emi block */
extern long shared_total;
static unsigned module_local;
int (*step)(int,								double);
void log_message(const char *text);
static_assert(1, "stable");
