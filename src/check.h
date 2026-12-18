#ifndef CHECK_H
#define CHECK_H
#include "type.h"

typedef struct Loop {
    struct Loop *outer;
    Expr *expr;
    Type *result;
    bool breaks;
} Loop;

typedef struct Check {
    Env env;
    Signature *sig;
    Type *returns;
    Locals visible;
    Bounds pending;
    VEC(Constraint) projections;
    VEC(Constraint) casts;
    Loop *loops;
    Expr *try_block;
    struct Check *outer;
    bool move;
} Check;

Type *check(Check *cx, Expr *e, Type *want);
void constrain(Check *cx, Tok *at, Type *expected, Type *actual);
Local *local(Check *cx, Tok *name);
void bind_pattern(Check *cx, Pattern *pat, Type *type);
Item *constructor(Check *cx, Path *path, Type **type, bool braces);
Type *inherent_method(Env *env, Type *self, Segment *seg, int recv);
Type *check_asm(Check *cx, Expr *e);
Expr *format_args(Check *cx, Tok *at, Tok *input);
Type *range_expr(Check *cx, Expr *e, Type *want);
Type *index_expr(Check *cx, Expr *e, Type *base);
Expr *dereference(Check *cx, Expr *source, bool mut);
Type *deref_coerce(Check *cx, Expr *expr, Type *want);
Type *method(Check *cx, Expr *e);
Type *closure_type(Check *cx, Expr *e, Type *expected);
Type *associated_value(Check *cx, Path *path);
#endif
