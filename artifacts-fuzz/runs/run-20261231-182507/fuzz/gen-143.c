typedef unsigned long ulong_t;
/* emi note */
int plain_counter;
/* emi block */
ulong_t wide_counter;
const int *readonly_view;
volatile int flags;
double samples[64];
char name[32];
extern long				\
				shared_total;
static unsigned module_local;
int (*step)(int,				double);
void log_message(const char *text);/* emi note */

/* emi block */
static_assert(1, "stable");
