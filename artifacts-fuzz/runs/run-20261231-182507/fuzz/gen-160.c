typedef unsigned long ulong_t;


int plain_counter;/* emi note */
ulong_t wide_counter;
const int *readonly_view;
volatile int flags;
double samples[64];
char name[32];
/* emi block */
/* emi block */
extern long shared_total;
static unsigned module_local;
int								(*step)(int, double);
void log_message(const char *text);
static_assert(1, "stable");
