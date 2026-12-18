#ifndef LAYOUT_H
#define LAYOUT_H
#include "type.h"

typedef struct {
    int offset, size;
    uint64_t first, count;
} Niche;

typedef struct {
    Type *type;
    int offset;
} Member;

typedef struct {
    int size, align;
    int len;
    Member *fields;
    Niche niche;
    uint64_t discriminant;
    bool unsized;
} Record;

struct Layout {
    int size, align;
    bool unsized, building;
    int drop;
    Record fields;
    Niche niche;
    // For an enum, either read the explicit discriminant or test a niche
    // of the data variant. A single-variant enum needs no tag.
    Record *variants;
    int tag_size, tag_offset;
    bool tag_signed;
    int data_variant;
    uint64_t niche_value;
};

Layout *layout(Type *t);
void layout_generator(Type *t, Layout *l);
int size_of(Type *t);
int align_of(Type *t);
int align_up(int n, int align);
Record *record(Type *t, Item *variant);

#endif
