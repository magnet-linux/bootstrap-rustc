#include "type.h"
#include <ctype.h>

#define PRIM(k) [T_##k] = {.kind = T_##k}
Type primitive[] = {
    PRIM(BOOL), PRIM(CHAR), PRIM(U8), PRIM(U16), PRIM(U32), PRIM(U64),
    PRIM(U128), PRIM(USIZE), PRIM(I8), PRIM(I16), PRIM(I32), PRIM(I64),
    PRIM(I128), PRIM(ISIZE), PRIM(F16), PRIM(F32), PRIM(F64), PRIM(F128),
    PRIM(STR), PRIM(NEVER)
};
Type unit = {.kind = T_TUPLE};

static const char *const names[] = {
    "bool", "char", "u8", "u16", "u32", "u64", "u128", "usize",
    "i8", "i16", "i32", "i64", "i128", "isize", "f16", "f32", "f64",
    "f128", "str", "!"
};

Type *builtin_type(const char *name) {
    for (int i = 0; i <= T_NEVER; i++)
        if (*name == *names[i] && eq(name, names[i]))
            return primitive+i;
    return NULL;
}

Type *new_type(TypeKind k, Type *base) {
    Type *t = NEW(Type);
    t->kind = k;
    t->base = base;
    return t;
}

Type *named_type(TypeKind k, Item *def, Types args) {
    Type *t = new_type(k, NULL);
    t->def = def;
    t->args = args;
    return t;
}

Type *pointer(TypeKind k, Type *to, bool mut) {
    Type *t = new_type(k, to);
    t->mut = mut;
    return t;
}

Type *tuple_type(Types fields) {
    return fields.len ? named_type(T_TUPLE, NULL, fields) : UNIT;
}

Type *array_type(Type *elem, Type *length) {
    Type *t = new_type(T_ARRAY, elem);
    PUSH(t->args, length);
    return t;
}

Type *constant(U128 n) {
    Type *t = new_type(T_CONST, NULL);
    t->value = n;
    return t;
}

Type *var(Restriction r) {
    Type *t = new_type(T_VAR, NULL);
    t->restrict_to = r;
    return t;
}

Type *prune(Type *t) {
    while (t && t->kind == T_VAR && t->base)
        t = t->base;
    return t;
}

bool integer(Type *t) {
    t = prune(t);
    return (t->kind >= T_U8 && t->kind <= T_ISIZE) ||
           (t->kind == T_VAR && t->restrict_to == INTEGER);
}

bool floating(Type *t) {
    t = prune(t);
    return (t->kind >= T_F16 && t->kind <= T_F128) ||
           (t->kind == T_VAR && t->restrict_to == FLOAT);
}

bool signed_int(Type *t) {
    t = prune(t);
    return t->kind >= T_I8 && t->kind <= T_ISIZE;
}

bool number(Type *t) {
    return integer(t) || floating(t);
}

Type *pointee(Type *t) {
    if (!t)
        return NULL;
    t = prune(t);
    if (is_ptr(t))
        return prune(t->base);
    if (t->kind == T_ADT && t->args.len && t->def->coerce_unsized)
        return prune(t->args.v[0]);
    return NULL;
}

bool is_ptr(Type *t) {
    t = prune(t);
    return t->kind == T_REF || t->kind == T_PTR;
}

bool concrete(Type *t) {
    t = prune(t);
    if (t->id)
        return true;
    if (t->kind == T_PARAM || t->kind == T_VAR || t->kind == T_PROJ || t->kind == T_OPAQUE)
        return false;
    if (t->base && !concrete(t->base))
        return false;
    for (int i = 0; i < t->args.len; i++)
        if (!concrete(t->args.v[i]))
            return false;
    return true;
}

Types subst_list(Types list, Types args) {
    Types out = {0};
    for (int i = 0; i < list.len; i++)
        PUSH(out, subst(list.v[i], args));
    return out;
}

Type *subst(Type *type, Types args) {
    Type *t = prune(type);
    if (!t || !args.len || t->id)
        return t;
    if (t->kind == T_PARAM) {
        if (t->value >= (uint64_t)args.len)
            error(t->def->at, "missing generic argument for '%s'", t->def->name);
        return prune(args.v[t->value]);
    }
    if (!t->base && !t->args.len)
        return t;
    Type *out = NEW(Type);
    *out = *t;
    out->base = subst(t->base, args);
    out->args = subst_list(t->args, args);
    out->layout = NULL;
    return out;
}

static bool occurs(Type *needle, Type *t) {
    t = prune(t);
    if (t == needle)
        return true;
    if (t->base && occurs(needle, t->base))
        return true;
    for (int i = 0; i < t->args.len; i++)
        if (occurs(needle, t->args.v[i]))
            return true;
    return false;
}

static bool accepts(Type *v, Type *t) {
    if (v->restrict_to == ANY_TYPE)
        return true;
    if (t->kind == T_VAR && t->restrict_to == ANY_TYPE)
        return true;
    return v->restrict_to == INTEGER ? integer(t) : floating(t);
}

// Matching is also used to rule out candidates without committing to a
// choice. Only UNIFY may bind a variable.
typedef enum { EXACT, POSSIBLE, UNIFY } Mode;
static bool compare(Type *a, Type *b, Mode mode) {
    a = prune(a);
    b = prune(b);
    if (a == b)
        return true;
    if (!a || !b)
        return false;
    if (a->kind == T_VAR || b->kind == T_VAR) {
        if (mode == EXACT)
            return false;
        if (a->kind != T_VAR || (b->kind == T_VAR && b->restrict_to == ANY_TYPE)) {
            Type *tmp = a;
            a = b;
            b = tmp;
        }
        if (!accepts(a, b) || occurs(a, b))
            return false;
        if (mode == UNIFY)
            a->base = b;
        return true;
    }
    if (a->kind != b->kind || a->mut != b->mut || a->def != b->def ||
        a->value != b->value || a->args.len != b->args.len || a->variadic != b->variadic)
        return false;
    if (a->kind == T_FN && !eq(a->abi ? a->abi : "Rust", b->abi ? b->abi : "Rust"))
        return false;
    if (!compare(a->base, b->base, mode))
        return false;
    for (int i = 0; i < a->args.len; i++)
        if (!compare(a->args.v[i], b->args.v[i], mode))
            return false;
    return true;
}

bool same(Type *a, Type *b) {
    return compare(a, b, EXACT);
}

bool compatible(Type *a, Type *b) {
    return compare(a, b, POSSIBLE);
}

void unify(Tok *at, Type *a, Type *b) {
    if (!compare(a, b, UNIFY))
        error(at, "type mismatch: expected '%s', found '%s'", type_name(a), type_name(b));
}

Type *finish_type(Tok *at, Type *type) {
    Type *t = prune(type);
    if (t->kind == T_VAR) {
        if (t->restrict_to == ANY_TYPE)
            error(at, "cannot infer type");
        t->base = t->restrict_to == INTEGER ? TY(I32) : TY(F64);
        return t->base;
    }
    if (t->base)
        finish_type(at, t->base);
    for (int i = 0; i < t->args.len; i++)
        finish_type(at, t->args.v[i]);
    return t;
}

static const char *args_name(Types args) {
    Buffer b = {0};
    for (int i = 0; i < args.len; i++) {
        if (i)
            append(&b, ", ", 2);
        const char *name = type_name(args.v[i]);
        append(&b, name, strlen(name));
    }
    return finish(&b);
}

const char *int_text(U128 n) {
    char digits[40];
    int i = sizeof(digits);
    do {
        digits[--i] = '0' + n % 10;
        n /= 10;
    } while (n);
    return intern(digits+i, sizeof(digits)-i);
}

const char *type_name(Type *type) {
    Type *t = prune(type);
    if (!t)
        return "<missing>";
    if (t->kind <= T_NEVER)
        return names[t->kind];
    switch (t->kind) {
    case T_TUPLE: return fmt("(%s)", args_name(t->args));
    case T_PTR: return fmt("*%s %s", t->mut ? "mut" : "const", type_name(t->base));
    case T_REF: return fmt("&%s%s", t->mut ? "mut " : "", type_name(t->base));
    case T_SLICE: return fmt("[%s]", type_name(t->base));
    case T_ARRAY: return fmt("[%s; %s]", type_name(t->base), type_name(t->args.v[0]));
    case T_PATTERN: return fmt("%s is !%" PRIu64, type_name(t->base), (uint64_t)t->value);
    case T_CONST: return int_text(t->value);
    case T_FN: return fmt("fn(%s) -> %s", args_name(t->args), type_name(t->base));
    case T_PARAM: return fmt("%s#%" PRIu64, t->def->name, (uint64_t)t->value);
    case T_VAR: return integer(t) ? "{integer}" : floating(t) ? "{float}" : "_";
    case T_PROJ: return fmt("<%s as %s>::%s", type_name(t->base),
                            t->def->parent->name, t->def->name);
    case T_BINDING: return fmt("%s = %s", t->def->name, type_name(t->base));
    case T_DYN: return fmt("dyn %s", args_name(t->args));
    default:
        return t->args.len ? fmt("%s<%s>", t->def->name, args_name(t->args)) : t->def->name;
    }
}

U128 int_literal(Tok *at, Type **type) {
    const char *s = at->text;
    int base = 10;
    if (*s == '0') {
        if (s[1] == 'x') base = 16;
        if (s[1] == 'o') base = 8;
        if (s[1] == 'b') base = 2;
        if (base != 10)
            s += 2;
    }
    U128 value = 0;
    int digits = 0;
    for (; *s; s++) {
        if (*s == '_')
            continue;
        if (!isxdigit((unsigned char)*s))
            break;
        int d = *s <= '9' ? *s - '0' : tolower(*s) - 'a' + 10;
        if (d >= base)
            break;
        if (value > ((U128)-1 - d) / base)
            error(at, "integer literal exceeds 128 bits");
        value = value * base + d;
        digits++;
    }
    if (!digits)
        error(at, "invalid integer literal");
    Type *ty = *s ? builtin_type(s) : NULL;
    if (*s && (!ty || !integer(ty)))
        error(at, "unsupported numeric literal '%s'", at->text);
    if (type)
        *type = ty ? ty : var(INTEGER);
    return value;
}

uint32_t char_literal(Tok *at) {
    size_t len;
    const unsigned char *v = (const unsigned char *)unquote(at, &len);
    if (len == 1 && (*v < 128 || *at->text == 'b'))
        return *v;
    if (*at->text == 'b' || len < 2 || len > 4 || *v < 0xc0 ||
        len != (size_t)(*v < 0xe0 ? 2 : *v < 0xf0 ? 3 : 4))
        error(at, "invalid character literal");
    uint32_t cp = *v & (0x7f >> len);
    for (size_t i = 1; i < len; i++) {
        if ((v[i] & 0xc0) != 0x80)
            error(at, "invalid UTF-8 in character literal");
        cp = (cp << 6) | (v[i] & 63);
    }
    return cp;
}

// Only closed types are interned. This keeps inference variables private to
// the body being checked. The id is also the key for monomorphized functions.
static Type **table;
static unsigned capacity, count;

static unsigned type_hash(Type *t) {
    uintptr_t ptr = (uintptr_t)t->def;
    unsigned h = (unsigned)(ptr >> 4) * 31 + t->kind;
    if (t->base)
        h = h * 31 + t->base->id;
    for (int i = 0; i < t->args.len; i++)
        h = h * 31 + t->args.v[i]->id;
    h ^= t->value ^ (t->value >> 32) ^ (t->value >> 64) ^ (t->value >> 96);
    h ^= h >> 16;
    return h * 2654435761u;
}

static Type **type_slot(Type *t) {
    unsigned i = type_hash(t) & (capacity-1);
    while (table[i] && !same(table[i], t))
        i = (i+1) & (capacity-1);
    return table+i;
}

Type *intern_type(Type *type) {
    Type *t = prune(type);
    if (t->id)
        return t;
    if (t->kind == T_VAR || t->kind == T_PARAM || t->kind == T_PROJ)
        fatal("cannot intern unresolved type '%s'", type_name(t));
    Type key = *t;
    if (t->base)
        key.base = intern_type(t->base);
    Type *small[8];
    key.args.v = t->args.len <= 8 ? small : ARRAY(Type *, t->args.len);
    for (int i = 0; i < t->args.len; i++)
        key.args.v[i] = intern_type(t->args.v[i]);

    Arena *save = arena;
    arena = &permanent;
    if (count * 2 >= capacity) {
        Type **old = table;
        unsigned oldcap = capacity;
        capacity = capacity ? capacity * 2 : 1024;
        table = ARRAY(Type *, capacity);
        for (unsigned i = 0; i < oldcap; i++)
            if (old[i])
                *type_slot(old[i]) = old[i];
    }
    Type **slot = type_slot(&key);
    if (!*slot) {
        Type *out;
        if (t->kind <= T_NEVER || t == UNIT) {
            out = t;
        } else {
            out = NEW(Type);
            *out = key;
            if (key.args.len) {
                out->args.v = ARRAY(Type *, key.args.len);
                memcpy(out->args.v, key.args.v, sizeof(Type *) * key.args.len);
            } else {
                out->args.v = NULL;
            }
            out->args.cap = out->args.len;
        }
        out->id = ++count;
        *slot = out;
    }
    arena = save;
    return *slot;
}

Type *mono(Tok *at, Type *type, Types args) {
    Type *t = subst(finish_type(at, type), args);
    t = normalize(NULL, t);
    if (!concrete(t))
        error(at, "unresolved type '%s' after substitution", type_name(t));
    return intern_type(t);
}
