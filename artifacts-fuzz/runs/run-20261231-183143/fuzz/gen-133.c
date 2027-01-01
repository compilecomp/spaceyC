typedef unsigned long	ulong_t;

int plain_counter;
/* emi block */
ulong_t wide_counter;
const int        *readonly_view;
volatile int flags;
double samples[64];/* emi note */
char name[32];/* emi note */
extern long shared_total;
static unsigned module_local;
/* emi block */
int (*step)(int, double);
void	log_message(const char *text);
static_assert(1, "stable");
