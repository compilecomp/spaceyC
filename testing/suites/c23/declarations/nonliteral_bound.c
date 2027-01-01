/* M5: array bounds accept full C23 integer constant expressions
 * (the M4 basic literal restriction is resolved). Probed: gcc 14.2
 * -std=c23 -pedantic-errors accepts `int a[2 + 2];` and so does
 * spaceyc. The genuine rejection case (a non constant bound) is
 * pinned by nonconstant_bound.
 */
int a[2 + 2];
