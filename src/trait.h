#ifndef TRAIT_H
#define TRAIT_H
#include "type.h"

typedef struct {
    Item *impl;
    Types args;
    Type *trait;
    int rank;
    bool ambiguous;
} Proof;

extern Map inherent, trait_methods;

void derive(Item *type, Item *trait);
Item *language_item(Tok *at, const char *name);
bool head_matches(Item *impl, Type *actual);
bool matches(Type *pattern, Type *actual, Types *bindings);
bool match_impl(Env *env, Type *pattern, Type *actual, Types *args);
Types variables(int n);
Types trait_args(Type *self, Type *trait);
Proof select_impl(Env *env, Type *self, Type *trait);
Type *resolve_method(Env *env, Type *self, Type *trait, const char *name);
#endif
