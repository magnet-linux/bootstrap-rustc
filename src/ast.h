#ifndef AST_H
#define AST_H
#include "parse.h"

typedef enum {
    P_WILD, P_REST, P_BIND, P_PATH, P_REF, P_LITERAL, P_RANGE, P_TUPLE,
    P_SLICE, P_STRUCT, P_CTOR, P_OR, P_MACRO
} PatternKind;

typedef VEC(Pattern *) Patterns;
struct Pattern {
    PatternKind kind;
    Tok *at, *field;
    bool mut, by_ref, inclusive;
    Path *path;
    Patterns parts;
    Tok *tokens;
    Expr *value;
    Local *local;
    Item *variant;
    Type *type;
    int index, derefs, rest;
};

typedef enum {
    E_LITERAL, E_PATH, E_BLOCK, E_UNARY, E_BINARY, E_CAST, E_CALL, E_METHOD,
    E_FIELD, E_INDEX, E_TUPLE, E_ARRAY, E_REPEAT, E_STRUCT, E_RANGE, E_MACRO,
    E_RETURN, E_BREAK, E_CONTINUE, E_IF, E_WHILE, E_LOOP, E_LABEL, E_FOR, E_MATCH,
    E_ARM, E_LET, E_ITEM, E_CLOSURE, E_TRY, E_TRY_BLOCK, E_CONST, E_ASYNC,
    E_AWAIT, E_COERCE, E_ABORT, E_ASSERT, E_OFFSET, E_ASCRIBE, E_ASM,
    E_GEN, E_YIELD, E_YEET, E_FORMAT
} ExprKind;
typedef VEC(Expr *) Exprs;
struct Expr {
    ExprKind kind;
    Tok *at, *name;
    const char *op;
    Expr *a, *b, *c;
    Exprs args;
    Path *path;
    Syntax *annotation;
    Pattern *pat;
    Tok *tokens;
    bool with_block;             // may stand alone without a trailing ';'
    bool mutable_place;
    bool extend;                 // temporary lifetime extension for let borrows
    bool rescope;                // Rust 2024 if-let scrutinee scope
    bool has_semi;
    Type *type;
    Local *local;
    Item *item;
    int index;
    Expr *target;
    Type *instance;
    Type *expected_pointee;
    Type *hint;
};

bool rest_pattern(Pattern *p);
Pattern *parse_pattern(Scope *s, Tok **p, bool allow_or);
Expr *parse_expr(Scope *s, Tok **p);
Expr *parse_block(Scope *s, Tok *at, Tok *t);
Expr *parse_statement(Scope *s, Tok **p);
Expr *node(ExprKind kind, Tok *at);
Expr *parse_one(Scope *s, Tok *tokens);

#endif
