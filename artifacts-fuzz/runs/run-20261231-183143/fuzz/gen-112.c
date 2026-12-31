typedef unsigned long ulong_t;

int plain_counter;
ulong_t wide_counter;/* emi note *//* emi note */
const int *readonly_view;/* emi note */
volatile int flags;
double samples[64];/* emi note */
char name[32];
extern long shared_total;/* emi note */
static	unsigned module_local;
int (*step)(int, double);
void log_message(const char *text);/* emi note */
static_assert(1,				\
				"stable");
