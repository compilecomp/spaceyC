typedef    unsigned long ulong_t;

int plain_counter;/* emi note *//* emi note */
ulong_t wide_counter;/* emi note */
const int *readonly_view;
volatile int flags;
/* emi block */
/* emi block */
double samples[64];
char name[32];
extern long shared_total;

static unsigned module_local;
int (*step)(int, double);
void log_message(const char *text);/* emi note */

static_assert(1, "stable");
