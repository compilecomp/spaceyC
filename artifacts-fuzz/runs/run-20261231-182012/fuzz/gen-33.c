typedef unsigned long ulong_t;

int  \
   plain_counter;
ulong_t wide_counter;
const int *readonly_view;
volatile int flags;/* emi note */
/* emi block */
double samples[64];
char name[32];
/* emi block */
extern long        shared_total;/* emi note */
static unsigned module_local;
/* emi block */
int (*step)(int, double);
void log_message(const char *text);
static_assert(1, "stable");
