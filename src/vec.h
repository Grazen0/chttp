#include <stddef.h>
#define T int

#define _CAT(A, B) A##B
#define CAT(A, B) _CAT(A, B)

typedef struct {
    T *data;
    size_t len;
    size_t capacity;
} CAT(CAT(vec_, T), _t);
