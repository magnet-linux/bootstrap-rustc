#ifndef TYPE_H
#define TYPE_H
#include "ast.h"

typedef VEC(Type *) Types;
typedef enum {
    T_BOOL, T_CHAR, T_U8, T_U16, T_U32, T_U64, T_U128, T_USIZE,
    T_I8, T_I16, T_I32, T_I64, T_I128, T_ISIZE,
    T_F16, T_F32, T_F64, T_F128, T_STR, T_NEVER,
    T_TUPLE, T_REF, T_PTR, T_ARRAY, T_SLICE, T_ADT, T_FN, T_ITEM,
    T_DYN, T_BINDING, T_TRAIT, T_PROJ, T_CLOSURE, T_OPAQUE, T_PATTERN, T_CONST, T_PARAM, T_VAR
} TypeKind;

typedef enum { ANY_TYPE, INTEGER, FLOAT } Restriction;
typedef struct Layout Layout;

struct Type {
    unsigned id;
    TypeKind kind;
    bool mut, variadic;
    Restriction restrict_to;
    Item *def;
    Type *base;             // pointee, result, projection receiver or variable binding
    Types args;             // type arguments, tuple fields, function inputs or array length
    U128 value;             // constant value or parameter index
    const char *abi;
    Layout *layout;
    Function *function;
    Symbol *object;
};

typedef struct {
    Type *subject;
    Type *trait;
    Tok *at;
} Bound;
typedef VEC(Bound) Bounds;
typedef struct { Type *lhs, *rhs; } Equality;

struct Env {
    Scope *scope;
    Item *item;
    Type *self, *trait, *bound_subject;
    bool in_parameter;
    Types args;
    Bounds bounds;
    VEC(Equality) equalities;
    VEC(const char *) names;
};

struct Local {
    Tok *name;
    Type *type;
    bool mut;
    int index;
    Expr *place;                // captured place in the enclosing function
    bool borrowed;
};
typedef VEC(Local *) Locals;

typedef struct { Tok *at; Type *lhs, *rhs; } Constraint;

struct Signature {
    Env env;
    Type *result;
    Types inputs;
    Patterns patterns;
    bool variadic;
    bool has_receiver;
    bool track_caller;
    bool building;
    Expr *body;
    Locals locals;
    Locals captures;
    VEC(Constraint) constraints;
    Types hidden;             // one inference variable per return-position impl Trait
    Type *forward;             // concrete callable behind a vtable shim
    bool closure, checking, once, generator;
};

extern Type primitive[T_NEVER+1], unit;
#define TY(k) (&primitive[T_##k])
#define UNIT (&unit)

Type *new_type(TypeKind k, Type *base);
Type *named_type(TypeKind k, Item *def, Types args);
Type *pointer(TypeKind k, Type *to, bool mut);
Type *tuple_type(Types fields);
Type *array_type(Type *elem, Type *length);
Type *constant(U128 n);
Type *var(Restriction r);
Type *prune(Type *t);
Type *subst(Type *type, Types args);
Types subst_list(Types list, Types args);
bool same(Type *a, Type *b);
bool compatible(Type *a, Type *b);
void unify(Tok *at, Type *a, Type *b);
const char *type_name(Type *type);
bool integer(Type *t);
bool floating(Type *t);
bool signed_int(Type *t);
bool number(Type *t);
bool is_ptr(Type *t);
Type *pointee(Type *t);
Type *struct_tail(Type *t);
bool wide(Type *t);
Type *discriminant_type(Type *t);
bool concrete(Type *t);
Type *intern_type(Type *type);
Type *mono(Tok *at, Type *type, Types args);
Type *normalize(Env *env, Type *type);
Type *dispatch(Type *instance);
Type *callable(Env *env, Type *t);
bool fn_trait(Item *trait);
void index_impls(void);
bool lang(Item *def, const char *name);
Type *builtin_type(const char *name);
Type *finish_type(Tok *at, Type *t);
Type *number_type(Tok *at);
const char *int_text(U128 n);
const char *float_text(Tok *at);
uint64_t float_literal(Tok *at, Type *type);
U128 int_literal(Tok *at, Type **type);
uint32_t char_literal(Tok *at);

Signature *signature(Item *item);
Type *lower_type(Env *env, Syntax *s);
Type *type_parameter(Env *env, const char *name);
Type *path_type(Env *env, Path *path);
Type *item_type(Env *env, Item *item, Segment *seg, bool infer);
Type *const_type(Env *env, Tok *t);
U128 eval_scalar(Env *env, Expr *expr, Type *type);
Type *pattern_type(Env *env, Tok *input);
Type *projection(Tok *at, Type *base, Type *trait, const char *name);
Types instantiate(Env *env, Item *item, Segment *seg, Types prefix, bool infer);
Type *field_type(Type *adt, Item *variant, int i);
int find_field(Type *adt, Item *variant, Tok *name);
int field_index(Type *adt, Item *variant, Tok *name);
Expr *check_body(Item *item);
#endif
