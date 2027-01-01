typedef unsigned long  \
  ulong_t;
/* emi note *//* emi note *//* emi note */
int plain_counter;
ulong_t wide_counter;
const int     *readonly_view;
volatile int flags;
double samples[64];
char name[32];
extern long shared_total;/* emi note */
static   \
   unsigned module_local;
int (*step)(int, double);
void log_message(const char *text);/* emi note */
static_assert(1, "stable");
