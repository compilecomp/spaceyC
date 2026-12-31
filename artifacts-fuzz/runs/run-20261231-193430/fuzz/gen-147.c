typedef unsigned long ulong_t;/* emi note */
/* emi note */
int plain_counter;/* emi note */
ulong_t	wide_counter;
const int *readonly_view;
volatile      int flags;
double        samples[64];
/* emi block */
char name[32];
extern long shared_total;
static unsigned module_local;
/* emi block */
int (*step)(int,								double);
void log_message(const char *text);
static_assert(1, "stable");
