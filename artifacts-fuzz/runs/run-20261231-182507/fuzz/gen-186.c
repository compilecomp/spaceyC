struct node;

union value;/* emi note *//* emi note */
struct node	*head;/* emi note */
union value *current;/* emi note */
typedef int length_t;/* emi note */
length_t total;/* emi note */
static_assert(7, "lucky");

extern struct					node *tail;
int (*pipeline[8])(int);
static int pair_a, pair_b, *pair_c;
