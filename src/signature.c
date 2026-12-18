#include "type.h"
#include "trait.h"

// Substitutions are flat. A method starts with its impl's parameters (or
// Self followed by its trait's parameters), then its own type parameters.
static Type *parameter(Env *env, const char *name) {
    Type *t = new_type(T_PARAM, NULL);
    t->def = env->item;
    t->value = env->args.len;
    PUSH(env->names, name);
    PUSH(env->args, t);
    return t;
}

Type *type_parameter(Env *env, const char *name) {
    if (eq(name, "Self"))
        return env->self;
    for (int i = env->names.len-1; i >= 0; i--)
        if (env->names.v[i] && eq(name, env->names.v[i]))
            return env->args.v[i];
    return NULL;
}

Type *const_type(Env *env, Tok *t) {
    if (!t->kind)
        error(t, "expected constant");
    if (!t[1].kind) {
        if (is(t, "_"))
            return var(ANY_TYPE);
        if (t->kind == FRAGMENT || is(t, "(") || is(t, "{"))
            return const_type(env, t->inner);
        if (t->kind == NUMBER)
            return constant(int_literal(t, NULL));
        if (is(t, "true") || is(t, "false"))
            return constant(is(t, "true"));
        if (name_token(t)) {
            Type *param = type_parameter(env, t->text);
            if (param)
                return param;
            Item *item = lookup(env->scope, t->text, NS_VALUE);
            if (item && item->kind == CONST)
                return constant(eval_scalar(&signature(item)->env,
                        parse_one(item->scope, item->body), signature(item)->result));
        }
    }
    return constant(eval_scalar(env, parse_one(env->scope, t), TY(USIZE)));
}

static Types lower_list(Env *env, Syntaxes list) {
    Types types = {0};
    for (int i = 0; i < list.len; i++)
        PUSH(types, lower_type(env, list.v[i]));
    return types;
}

Types instantiate(Env *env, Item *item, Segment *seg, Types prefix, bool infer) {
    Types args = {0};
    for (int i = 0; i < prefix.len; i++)
        PUSH(args, prefix.v[i]);
    int n = seg ? seg->args.len : 0;
    if (n > item->params.len)
        error(seg->name, "too many generic arguments to '%s'", item->name);
    for (int i = 0; i < item->params.len; i++) {
        Param param = item->params.v[i];
        Type *arg;
        if (i < n) {
            Syntax *syn = seg->args.v[i];
            if (param.type && syn->kind == S_CONST) {
                Env def = {.scope = item->scope, .item = item};
                Type *expected = lower_type(&def, param.type);
                Expr *value = parse_one(env->scope, syn->tokens);
                arg = constant(eval_scalar(env, value, expected));
            } else if (param.type && syn->kind == S_PATH && syn->path->parts.len == 1) {
                Tok *name = syn->path->at;
                arg = const_type(env, copy_range(name, name+1));
            } else {
                arg = lower_type(env, syn);
            }
        } else if (param.fallback && (!infer || n)) {
            Env sub = {.item = item, .scope = item->scope, .self = env->bound_subject ? env->bound_subject : env->self};
            for (int j = 0; j < i; j++) {
                PUSH(sub.names, item->params.v[j].name->text);
                PUSH(sub.args, args.v[j+prefix.len]);
            }
            arg = lower_type(&sub, param.fallback);
        } else {
            arg = var(ANY_TYPE);
        }
        PUSH(args, arg);
    }
    return args;
}

Type *item_type(Env *env, Item *item, Segment *seg, bool infer) {
    Types args = instantiate(env, item, seg, (Types){0}, infer);
    switch (item->kind) {
    case PRIMITIVE:
        return builtin_type(item->name);
    case STRUCT: case UNION: case ENUM: case EXTERN_TYPE:
        return named_type(T_ADT, item, args);
    case TRAIT:
        return named_type(T_TRAIT, item, args);
    case ALIAS: {
        Signature *sig = signature(item);
        if (!sig->result)
            error(item->at, "unresolved type alias '%s'", item->name);
        return subst(sig->result, args);
    }
    default:
        error(seg ? seg->name : item->at, "'%s' is not a type", item->name);
    }
}

static Type *find_assoc(Type *base, Type *trait, const char *name, int depth) {
    if (depth > 12 || trait->kind != T_TRAIT)
        return NULL;
    Item *def = trait->def;
    if (def->members && get(&def->members->names, name))
        return trait;
    if ((!def->bounds.len && !def->predicates.len) || (def->sig && def->sig->building))
        return NULL;
    Env *env = &signature(def)->env;
    for (int i = 0; i < env->bounds.len; i++) {
        Bound b = env->bounds.v[i];
        if (!same(env->self, b.subject))
            continue;
        Type *sup = subst(b.trait, trait_args(base, trait));
        Type *owner = find_assoc(base, sup, name, depth+1);
        if (owner)
            return owner;
    }
    return NULL;
}

Type *projection(Tok *at, Type *base, Type *trait, const char *name) {
    if (trait->kind != T_TRAIT)
        error(at, "expected trait in associated type");
    Type *owner = find_assoc(base, trait, name, 0);
    Item *assoc = owner ? get(&owner->def->members->names, name) : NULL;
    if (!assoc)
        error(at, "trait '%s' has no associated type '%s'", trait->def->name, name);
    Type *t = named_type(T_PROJ, assoc, owner->args);
    t->base = base;
    return t;
}

static Type *associated(Env *env, Type *base, Type *trait, Segment *seg, bool self) {
    Tok *name = seg->name;
    if (!trait && self && env->trait)
        trait = find_assoc(base, env->trait, name->text, 0);
    for (int i = 0; !trait && i < env->bounds.len; i++) {
        Bound b = env->bounds.v[i];
        if (same(base, b.subject))
            trait = find_assoc(base, b.trait, name->text, 0);
    }
    if (!trait)
        error(name, "cannot resolve associated type '%s::%s'", type_name(base), name->text);
    Type *proj = projection(name, base, trait, name->text);
    if (proj->def->params.len || seg->args.len)
        proj->args = instantiate(env, proj->def, seg, proj->args, false);
    return proj;
}

Type *path_type(Env *env, Path *path) {
    Tok *at = path->at;
    int n = path->parts.len;
    int used = 0;
    Type *base = NULL, *trait = NULL;
    if (path->base) {
        base = lower_type(env, path->base);
        if (path->trait) {
            Env bound = *env;
            bound.bound_subject = base;
            trait = lower_type(&bound, path->trait);
        }
    } else {
        Tok *first = path->parts.v[0].name;
        if (!path->absolute)
            base = type_parameter(env, first->text);
        if (!base && !path->absolute && n == 1)
            base = builtin_type(first->text);
        if (base) {
            used = 1;
        } else {
            Item *item = resolve(env->scope, path, NS_TYPE, &used);
            if (!item)
                error(at, "unresolved type '%s'", LAST(path->parts).name->text);
            base = item_type(env, item, &path->parts.v[used-1], false);
        }
    }
    for (int i = used; i < n; i++) {
        base = associated(env, base, trait, &path->parts.v[i], i == 1 && is(at, "Self"));
        trait = NULL;
    }
    return base;
}

typedef struct { Type *subject, *trait; Segment *seg; } Bindings;
typedef VEC(Bindings) PendingBounds;

static void declare_bounds(Env *env, Type *subject, Syntaxes bounds, PendingBounds *pending) {
    for (int i = 0; i < bounds.len; i++) {
        Syntax *syn = bounds.v[i];
        if (syn->optional)
            continue;
        Item *def = syn->kind == S_PATH ? resolve(env->scope, syn->path, NS_TYPE, NULL) : NULL;
        Type *trait;
        if (def && def->kind == TRAIT) {
            Segment *seg = &LAST(syn->path->parts);
            trait = named_type(T_TRAIT, def, variables(def->params.len));
            if (def->params.len || seg->args.len || seg->bindings.len)
                PUSH(*pending, ((Bindings){subject, trait, seg}));
        } else {
            Env sub = *env;
            sub.bound_subject = subject;
            trait = lower_type(&sub, syn);
            if (trait->kind != T_TRAIT)
                error(syn->at, "expected a trait bound");
        }
        Bound b = {subject, trait, syn->at};
        PUSH(env->bounds, b);
    }
}

// Both trait arguments and associated bindings can use projections
// from bounds declared later in the same where clause.
static void complete_bounds(Env *env, PendingBounds *pending) {
    for (int i = 0; i < pending->len; i++) {
        Bindings b = pending->v[i];
        Env sub = *env;
        sub.bound_subject = b.subject;
        Types args = instantiate(&sub, b.trait->def, b.seg, (Types){0}, false);
        for (int j = 0; j < args.len; j++)
            unify(b.seg->name, b.trait->args.v[j], args.v[j]);
        for (int j = 0; j < b.seg->bindings.len; j++) {
            Binding binding = b.seg->bindings.v[j];
            Type *proj = projection(binding.name, b.subject, b.trait, binding.name->text);
            if (binding.type) {
                Equality eqn = {proj, lower_type(env, binding.type)};
                PUSH(env->equalities, eqn);
            } else {
                declare_bounds(env, proj, binding.bounds, pending);
            }
        }
    }
}

static void add_bounds(Env *env, Type *subject, Syntaxes bounds) {
    PendingBounds pending = {0};
    declare_bounds(env, subject, bounds, &pending);
    complete_bounds(env, &pending);
}

static void check_abi(Tok *at, const char *abi) {
    if (!abi || eq(abi, "Rust") || eq(abi, "rust-call"))
        return;
    if (eq(abi, "C") || eq(abi, "system") || eq(abi, "sysv64"))
        return;
    error(at, "unsupported calling convention '%s'", abi);
}

Type *lower_type(Env *env, Syntax *s) {
    if (!s)
        return UNIT;
    switch (s->kind) {
    case S_NEVER: return TY(NEVER);
    case S_INFER: return var(ANY_TYPE);
    case S_REF: case S_PTR:
        return pointer(s->kind == S_REF ? T_REF : T_PTR, lower_type(env, s->inner), s->mut);
    case S_SLICE: return new_type(T_SLICE, lower_type(env, s->inner));
    case S_ARRAY: return array_type(lower_type(env, s->inner), const_type(env, s->tokens));
    case S_TUPLE: return tuple_type(lower_list(env, s->args));
    case S_FN: {
        check_abi(s->at, s->abi);
        Type *fn = new_type(T_FN, lower_type(env, s->inner));
        fn->abi = s->abi;
        fn->variadic = s->variadic;
        fn->args = lower_list(env, s->args);
        return fn;
    }
    case S_MACRO: {
        if (is(LAST(s->path->parts).name, "pattern_type"))
            return pattern_type(env, s->tokens);
        Tok *t = expand_macro(env->scope, s->path, s->tokens);
        if (!t)
            error(s->at, "unsupported type macro");
        Syntax *ty = parse_type(&t);
        check_end(t);
        return lower_type(env, ty);
    }
    case S_CONST: return const_type(env, s->tokens);
    case S_PATH: return path_type(env, s->path);
    case S_DYN: {
        Types bounds = lower_list(env, s->args);
        for (int i = 0; i < s->args.len; i++) {
            Syntax *syn = s->args.v[i];
            if (syn->kind != S_PATH)
                continue;
            Segment *seg = &LAST(syn->path->parts);
            for (int j = 0; j < seg->bindings.len; j++) {
                Binding b = seg->bindings.v[j];
                if (!b.type)
                    error(b.name, "unsupported trait object bound");
                Type *binding = projection(b.name, NULL, bounds.v[i], b.name->text);
                binding->kind = T_BINDING;
                binding->base = lower_type(env, b.type);
                PUSH(bounds, binding);
            }
        }
        // A trait object has one principal trait and an unordered set
        // of auto traits and associated type bindings.
        for (int i = 1; i < bounds.len; i++) {
            Type *x = bounds.v[i];
            int j = i;
            while (j && bounds.v[j-1]->kind == x->kind) {
                Type *y = bounds.v[j-1];
                if (y->def->is_auto != x->def->is_auto ? !y->def->is_auto :
                    strcmp(y->def->name, x->def->name) <= 0)
                    break;
                bounds.v[j] = y;
                j--;
            }
            bounds.v[j] = x;
        }
        return named_type(T_DYN, NULL, bounds);
    }
    case S_IMPL:
        if (env->in_parameter) {
            Type *param = parameter(env, NULL);
            add_bounds(env, param, s->args);
            return param;
        }
        if (env->item && (env->item->kind == FN || env->item->kind == ALIAS) &&
            env->item->sig->building) {
            Signature *sig = env->item->sig;
            Type *opaque = named_type(T_OPAQUE, env->item, env->args);
            opaque->value = sig->hidden.len;
            PUSH(sig->hidden, var(ANY_TYPE));
            add_bounds(env, opaque, s->args);
            return opaque;
        }
        error(s->at, "unsupported impl Trait in type position");
    }
    abort();
}

static void parameters(Signature *sig, Tok *t) {
    Env *env = &sig->env;
    while (t->kind) {
        bool enabled = attributes(env->scope->crate, &t, NULL, false);
        if (take(&t, "...")) {
            sig->variadic = true;
            check_end(t);
            break;
        }
        Pattern *pat;
        Type *type;
        Tok *start = t;
        bool ref = take(&t, "&");
        if (ref)
            skip_lifetime(&t);
        bool mut = take(&t, "mut");
        if (is(t, "self") && !is(t+1, "::")) {
            if (!env->self)
                error(t, "'self' outside of method");
            sig->has_receiver = true;
            pat = parse_pattern(env->scope, &t, false);
            pat->mut = mut && !ref;
            if (take(&t, ":"))
                type = lower_type(env, parse_type(&t));
            else
                type = ref ? pointer(T_REF, env->self, mut) : env->self;
        } else {
            t = start;
            pat = parse_pattern(env->scope, &t, false);
            expect(&t, ":");
            Syntax *syn = parse_type(&t);
            if (!enabled) {
                type = NULL;
            } else if (syn->kind == S_IMPL) {
                type = parameter(env, NULL);
                add_bounds(env, type, syn->args);
            } else {
                type = lower_type(env, syn);
            }
        }
        if (enabled) {
            PUSH(sig->patterns, pat);
            PUSH(sig->inputs, type);
        }
        if (t->kind)
            expect(&t, ",");
    }
}

static void where_bounds(Env *env, PendingBounds *pending, bool simple) {
    Item *item = env->item;
    for (int i = 0; i < item->predicates.len; i++) {
        Predicate p = item->predicates.v[i];
        Path *path = p.subject->kind == S_PATH ? p.subject->path : NULL;
        bool param = path && !path->base && path->parts.len == 1 &&
                     type_parameter(env, path->parts.v[0].name->text);
        if (param == simple)
            declare_bounds(env, lower_type(env, p.subject), p.bounds, pending);
    }
}

static void build_signature(Item *item, Signature *sig) {
    Env *env = &sig->env;
    env->item = item;
    env->scope = item->scope;
    Item *outer = item->parent;
    if (outer && (outer->kind == TRAIT || outer->kind == IMPL || outer->kind == ENUM ||
                  outer->kind == STRUCT || outer->kind == VARIANT)) {
        Env *parent = &signature(outer)->env;
        env->self = parent->self;
        env->trait = parent->trait;
        for (int i = 0; i < parent->args.len; i++) {
            PUSH(env->names, parent->names.v[i]);
            PUSH(env->args, parent->args.v[i]);
        }
        for (int i = 0; i < parent->bounds.len; i++)
            PUSH(env->bounds, parent->bounds.v[i]);
        for (int i = 0; i < parent->equalities.len; i++)
            PUSH(env->equalities, parent->equalities.v[i]);
    }
    if (item->kind == TRAIT)
        env->self = parameter(env, "Self");
    int offset = env->args.len;
    for (int i = 0; i < item->params.len; i++)
        parameter(env, item->params.v[i].name->text);
    for (int i = 0; i < item->params.len; i++)
        if (item->params.v[i].type)
            env->args.v[offset+i]->base = lower_type(env, item->params.v[i].type);
    if (item->kind == TRAIT) {
        Types args = {0};
        for (int i = 1; i < env->args.len; i++)
            PUSH(args, env->args.v[i]);
        env->trait = named_type(T_TRAIT, item, args);
    }
    if (item->kind == ENUM || item->kind == STRUCT || item->kind == UNION)
        env->self = named_type(T_ADT, item, env->args);
    if (item->kind == IMPL)
        env->self = var(ANY_TYPE);
    PendingBounds pending = {0};
    for (int i = 0; i < item->params.len; i++)
        declare_bounds(env, env->args.v[i+offset], item->params.v[i].bounds, &pending);
    if (item->kind == TRAIT)
        declare_bounds(env, env->self, item->bounds, &pending);
    // Both an impl head and a where predicate can project a bounded parameter.
    where_bounds(env, &pending, true);
    if (item->kind == IMPL) {
        Type *self = lower_type(env, item->type);
        unify(item->at, env->self, self);
        env->self = self;
        if (item->trait)
            env->trait = lower_type(env, item->trait);
    }
    where_bounds(env, &pending, false);
    complete_bounds(env, &pending);
    switch (item->kind) {
    case FN:
        if (item->is_async)
            error(item->at, "unsupported async function");
        if (attribute(item->attrs, "linkage"))
            error(item->at, "unsupported function linkage");
        if (attribute(item->attrs, "naked") || attribute(item->attrs, "link_section"))
            error(item->at, "unsupported function placement or prologue");
        sig->track_caller = attribute(item->attrs, "track_caller");
        if (outer && outer->kind == IMPL && env->trait) {
            Item *method = get(&env->trait->def->members->values, item->name);
            if (method && attribute(method->attrs, "track_caller"))
                sig->track_caller = true;
        }
        env->in_parameter = true;
        parameters(sig, item->args);
        env->in_parameter = false;
        sig->result = lower_type(env, item->type);
        break;
    case CONST: case STATIC: case ALIAS:
        if (item->kind == ALIAS && outer && outer->kind == TRAIT) {
            Types args = {.v=env->args.v+1, .len=env->args.len-1};
            Type *proj = named_type(T_PROJ, item, args);
            proj->base = env->self;
            add_bounds(env, proj, item->bounds);
        }
        if (item->type)
            sig->result = lower_type(env, item->type);
        break;
    case STRUCT: case VARIANT: case UNION:
        for (int i = 0; i < item->fields.len; i++)
            PUSH(sig->inputs, lower_type(env, item->fields.v[i].type));
        sig->result = env->self;
        break;
    default:
        break;
    }
}

Signature *signature(Item *item) {
    if (item->sig)
        return item->sig;
    if (item->is_extern && eq(item->abi, "llvm-intrinsic")) {
        const char *name = attr_string(item->attrs, "link_name");
        if (!name || strncmp(name, "llvm.", 5))
            error(item->at, "invalid LLVM intrinsic name");
    } else {
        check_abi(item->at, item->abi);
    }
    Arena *save = arena;
    arena = &permanent;
    Signature *sig = item->sig = NEW(Signature);
    sig->building = true;
    build_signature(item, sig);
    sig->building = false;
    arena = save;
    return sig;
}

Type *field_type(Type *adt, Item *variant, int i) {
    adt = prune(adt);
    if (adt->kind == T_TUPLE)
        return adt->args.v[i];
    Signature *sig = signature(variant ? variant : adt->def);
    return subst(sig->inputs.v[i], adt->args);
}

int find_field(Type *adt, Item *variant, Tok *name) {
    adt = prune(adt);
    Item *def = variant ? variant : adt->def;
    if (adt->kind == T_TUPLE || (def && def->tuple)) {
        int n = adt->kind == T_TUPLE ? adt->args.len : def->fields.len;
        char *end;
        long i = strtol(name->text, &end, 10);
        if (*name->text && !*end && i >= 0 && i < n)
            return i;
    } else if (adt->kind == T_ADT) {
        for (int i = 0; i < def->fields.len; i++)
            if (eq(def->fields.v[i].name->text, name->text))
                return i;
    }
    return -1;
}

static U128 endpoint(Env *env, Pattern *pat, Type *type) {
    Expr *e = pat->value;
    if (pat->kind == P_PATH) {
        e = node(E_PATH, pat->at);
        e->path = pat->path;
    }
    if (!e)
        error(pat->at, "expected constant pattern endpoint");
    return eval_scalar(env, e, type);
}

// For the integer pattern types used by core, the excluded values form
// one interval. Only its first value is needed to represent an Option.
Type *pattern_type(Env *env, Tok *p) {
    Type *base = lower_type(env, parse_type(&p));
    expect(&p, "is");
    Type *type = new_type(T_PATTERN, base);
    if (take(&p, "!")) {
        expect(&p, "null");
        check_end(p);
        return type;
    }
    Pattern *pat = parse_pattern(env->scope, &p, true);
    check_end(p);
    if (pat->kind == P_RANGE) {
        Pattern *lo = pat->parts.v[0], *hi = pat->parts.v[1];
        if (lo && endpoint(env, lo, base) > 0)
            return type;
        if (hi) {
            type->value = endpoint(env, hi, base) + pat->inclusive;
            return type;
        }
    }
    if (pat->kind == P_OR && pat->parts.len == 2) {
        Pattern *a = pat->parts.v[0], *b = pat->parts.v[1];
        if (a->kind == P_RANGE && b->kind == P_RANGE && !a->parts.v[0] &&
            !b->parts.v[1] && a->parts.v[1] && b->parts.v[0]) {
            U128 start = endpoint(env, a->parts.v[1], base) + a->inclusive;
            if (start + 1 == endpoint(env, b->parts.v[0], base)) {
                type->value = start;
                return type;
            }
        }
    }
    error(pat->at, "unsupported pattern type");
}

int field_index(Type *adt, Item *variant, Tok *name) {
    int idx = find_field(adt, variant, name);
    if (idx < 0)
        error(name, "no field '%s' on '%s'", name->text, type_name(adt));
    return idx;
}
