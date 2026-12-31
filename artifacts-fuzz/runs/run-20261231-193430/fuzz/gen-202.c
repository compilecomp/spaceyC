struct node;

union value;
struct node *head;/* emi note */
union value *current;
/* emi block */
typedef int      length_t;/* emi note */
/* emi block */
length_t total;
static_assert(7, "lucky");

extern struct node *tail;
int (*pipeline[8])(int);
static						int pair_a, pair_b, \
  *pair_c;
