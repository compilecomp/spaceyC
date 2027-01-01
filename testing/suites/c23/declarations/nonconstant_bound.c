/* M5 negative pin: an object reference is not an integer constant
 * expression, so the bound is rejected (probed: gcc 14.2
 * -std=c23 -pedantic-errors rejects `int n; int a[n];`; spaceyc
 * reports the non constant expression).
 */
extern int n;
int a[n];
