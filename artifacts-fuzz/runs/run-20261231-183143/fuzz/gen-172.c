typedef   \
    unsigned long ulong_t;

/* emi block */
int plain_counter;

ulong_t wide_counter;
const int *readonly_view;/* emi note *//* emi note */
/* emi block */
volatile int flags;
double samples[64];
char name[32];
extern long shared_total;
static unsigned module_local;
int (*step)(int, double);
void log_message(const char					*text);
static_assert(1, "stable");
/* emi block */
