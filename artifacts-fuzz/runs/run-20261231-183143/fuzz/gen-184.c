typedef unsigned long			\
				ulong_t;

/* emi block */
int plain_counter;
/* emi block */
ulong_t wide_counter;
const int *readonly_view;/* emi note */
volatile int flags;
double samples[64];
/* emi block */
char name[32];
extern long shared_total;
static unsigned module_local;
int     (*step)(int, double);/* emi note */
void log_message(const char *text);
/* emi block *//* emi note */
static_assert(1, "stable");
