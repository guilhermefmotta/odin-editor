#ifndef LIST_H
#define LIST_H
struct node { int v; struct node* next; };
int list_len(struct node* n);
#endif
