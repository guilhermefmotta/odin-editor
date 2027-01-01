#include "list.h"
#include <stdlib.h>

static int step(struct node* n) { return n ? 1 : 0; }

int list_len(struct node* n) {
	int k = 0;
	while (n) { k += step(n); n = n->next; }
	return k;
}
