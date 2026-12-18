#ifndef PARSE_H
#define PARSE_H
#include "brc.h"

// Parsed type syntax is kept separate from instantiated types. Lifetimes
// are parsed but have no representation in the generated program.
typedef VEC(Syntax *) Syntaxes;
typedef VEC(Item *) Items;

typedef struct {
    Tok *name;
    Syntax *type;
    Syntaxes bounds;
} Binding;

typedef struct {
    Tok *name;
    Syntaxes args;
    VEC(Binding) bindings;       // Iterator<Item = T>, Fn(A) -> R
} Segment;

struct Path {
    Tok *at;
    bool absolute;
    Syntax *base, *trait;        // <T as Trait>::...
    VEC(Segment) parts;
};

typedef enum {
    S_PATH, S_REF, S_PTR, S_TUPLE, S_ARRAY, S_SLICE, S_FN, S_NEVER, S_INFER,
    S_IMPL, S_DYN, S_MACRO, S_CONST
} SyntaxKind;

struct Syntax {
    SyntaxKind kind;
    Tok *at;
    bool mut, optional, variadic;
    const char *abi;
    Path *path;
    Syntax *inner;
    Syntaxes args;
    Tok *tokens;                 // array length, const argument or macro input
};

typedef struct {
    Tok *name;
    Syntax *type;                // non-null for const parameters
    Syntax *fallback;
    Syntaxes bounds;
} Param;

typedef struct {
    Syntax *subject;
    Syntaxes bounds;
} Predicate;

typedef struct {
    Tok *name;                   // NULL for tuple fields
    Syntax *type;
    TokenRefs attrs;
    Item *fallback;             // default field value in the declaring scope
    bool is_pub, restricted;
} Field;

typedef enum {
    MOD, STRUCT, UNION, ENUM, VARIANT, TRAIT, IMPL, ALIAS, FN, CONST, STATIC,
    MACRO, EXTERN_TYPE, PRIMITIVE
} ItemKind;

typedef enum { PROC_BANG, PROC_ATTR, PROC_DERIVE } ProcKind;
typedef struct Client Client;

struct Item {
    ItemKind kind;
    Tok *at;
    const char *name;
    Scope *scope;
    Scope *members;              // inside a module, enum, trait or impl
    Item *parent;
    Item *target;                // resolved nominal type of an impl
    TokenRefs attrs;
    VEC(Param) params;
    VEC(Predicate) predicates;
    Syntaxes bounds;
    Syntax *type, *trait;        // result type, field type, impl target, ...
    VEC(Field) fields;
    Tok *args, *body;
    const char *abi;
    bool tuple, negative, is_auto, is_default, is_async, is_const, is_extern;
    bool is_pub, legacy_macro, coerce_unsized;
    int index;                   // variant number
    Signature *sig;
    Signature *macro_owner;
    const Client *client;
    int visible_at_definition;
    Map implementations;
    Map derived;
};

typedef struct {
    Tok *at;
    const char *name;            // local name or NULL for a glob
    TokenRefs path;
    bool absolute, busy, is_pub;
    unsigned revision, checked;
    Item *targets[3];             // module for a glob, named item otherwise
} Import;

typedef struct MacroLink {
    Item *item;
    struct MacroLink *next;
} MacroLink;

struct Scope {
    Crate *crate;
    Item *owner;
    Scope *parent;
    const char *dir, *path_dir;
    Map names, macros;
    Map values;
    MacroLink *lexical;
    Items items;
    VEC(Import *) imports;
};

struct Crate {
    const char *name;
    Item *root;
    Map deps, cfg, env, macro_use;
    const char *edition;
    Scope *prelude;
    bool no_std, no_core;
    unsigned revision;
};

extern Map crates;
extern Items impls, traits;
extern Map lang_items, internal_symbols;
extern bool verbose;
extern int nitems;
Scope *new_scope(Scope *outer, Item *owner);
Tok *parse_item(Scope *scope, Tok *t, const char *abi);
Tok *literal_arg(Scope *scope, Tok **p);
Tok *builtin_macro(Scope *scope, Tok *at, Tok *input);
void expand_pending(void);
void client_table(FILE *out);
void import_clients(Crate *crate, const char *name);
extern Map client_attrs;
bool attribute_client(Item *m);
bool derive_helper(Item *m, const char *name);
Tok *run_client(Item *m, ProcKind kind, Tok *at, Tok *input, Tok *item);
void set_cfg(Crate *c, const char *spec);
bool cfg(Crate *c, Tok *t);
bool attributes(Crate *c, Tok **p, TokenRefs *attrs, bool inner);
Tok *attribute(TokenRefs attrs, const char *name);
const char *attr_string(TokenRefs attrs, const char *name);
void check_end(Tok *t);
Tok *copy_range(Tok *start, Tok *end);
void visibility(Tok **p);
void skip_lifetime(Tok **p);
const char *parse_abi(Tok **p);
Syntax *parse_type(Tok **p);
Syntax *parse_cast_type(Tok **p);
Syntaxes parse_bounds(Tok **p);
Path *parse_path(Tok **p, bool type);
void generic_args(Tok **p, Segment *s);
void generics(Tok **p, Item *item);
void where_clause(Tok **p, Item *item);
void parse_crate(Crate *c, const char *path);
void parse_items(Scope *scope, Tok *t);
bool is_item(Tok *t);
bool item_macro(Tok *t);
Tok *item_end(Tok *t);
typedef enum { NS_TYPE, NS_MACRO, NS_VALUE } Namespace;
bool trait_alias(Scope *s, Item *trait);
Item *lookup(Scope *scope, const char *name, Namespace ns);
Item *resolve(Scope *scope, Path *path, Namespace ns, int *used);
Tok *expand_macro(Scope *s, Path *path, Tok *input);
Tok *expand_rules(Item *m, Tok *at, Tok *input, bool derive);
Tok *fragment_end(const char *kind, Tok *t);
#endif
