#include "check.h"
#include "trait.h"

// The candidate receiver sequence is T, &T, &mut T at each autoderef
// level. A final array-to-slice unsizing step can expose slice methods.
static int receiver(Item *fn) {
    if (fn->kind != FN)
        return -1;
    Tok *p = fn->args;
    bool ref = take(&p, "&");
    if (ref)
        skip_lifetime(&p);
    bool mut = take(&p, "mut");
    if (!is(p, "self"))
        return -1;
    if (is(p+1, ":")) {
        p += 2;
        while (p->kind == FRAGMENT)
            p = p->inner;
        ref = take(&p, "&");
        if (ref)
            skip_lifetime(&p);
        mut = take(&p, "mut");
        if (!is(p, "Self"))
            return 3;
    }
    return ref ? (mut ? 2 : 1) : 0;
}

static Type *method_type(Env *env, Item *fn, Segment *seg, Types prefix) {
    Types args = instantiate(env, fn, seg, prefix, true);
    Signature *sig = signature(fn);
    while (args.len < sig->env.args.len)
        PUSH(args, var(ANY_TYPE));
    return named_type(T_ITEM, fn, args);
}

// A method can impose additional bounds on the receiver's parameters.
// If they fail, autoderef can expose a different method of the same name.
static bool applicable(Env *env, Type *method) {
    Env *sig = &signature(method->def)->env;
    for (int i = 0; i < sig->bounds.len; i++) {
        Bound b = sig->bounds.v[i];
        Type *ty = subst(b.subject, method->args);
        if (ty->kind != T_PARAM)
            continue;
        Type *tr = subst(b.trait, method->args);
        if (!select_impl(env, ty, tr).rank)
            return false;
    }
    return true;
}

Type *inherent_method(Env *env, Type *self, Segment *seg, int recv) {
    if (self->kind == T_VAR && self->restrict_to == ANY_TYPE)
        return NULL;
    Items *items = get(&inherent, seg->name->text);
    if (!items)
        return NULL;
    Type *best = NULL;
    for (int i = 0; i < items->len; i++) {
        Item *method = items->v[i];
        Item *impl = method->parent;
        if (!head_matches(impl, self))
            continue;
        if (recv >= 0 && receiver(method) != recv)
            continue;
        Env *owner = &signature(impl)->env;
        Types args = variables(owner->args.len);
        Type *pattern = owner->equalities.len ? normalize(owner, owner->self) : owner->self;
        if (!match_impl(env, pattern, self, &args))
            continue;
        Type *candidate = method_type(env, method, seg, args);
        if (recv >= 0 && !applicable(env, candidate))
            continue;
        if (best)
            error(seg->name, "ambiguous inherent method '%s' for '%s'", method->name, type_name(self));
        best = candidate;
    }
    return best;
}

static bool in_scope(Env *env, Item *trait) {
    if (lookup(env->scope, trait->name, NS_TYPE) == trait || trait_alias(env->scope, trait))
        return true;
    // A local type can shadow a name in the prelude without removing
    // that trait's methods from the set of candidates.
    Scope *prelude = env->scope->crate->prelude;
    if (prelude && lookup(prelude, trait->name, NS_TYPE) == trait)
        return true;
    if (env->trait && env->trait->def == trait)
        return true;
    for (int i = 0; i < env->bounds.len; i++)
        if (env->bounds.v[i].trait->def == trait)
            return true;
    return false;
}

static Type *trait_method(Env *env, Type *self, Segment *seg, int recv) {
    Items *items = get(&trait_methods, seg->name->text);
    if (!items)
        return NULL;
    Type *best = NULL;
    bool from_bound = false;
    for (int i = 0; i < items->len; i++) {
        Item *method = items->v[i];
        Item *trait = method->parent;
        if (recv >= 0 && receiver(method) != recv)
            continue;
        bool visible = in_scope(env, trait);
        if (!visible && self->kind != T_DYN && self->kind != T_PARAM && self->kind != T_PROJ)
            continue;
        Type *tr = named_type(T_TRAIT, trait, variables(trait->params.len));
        Proof proof = recv < 0 && self->kind == T_VAR && self->restrict_to == ANY_TYPE ?
                      (Proof){.trait = tr, .rank = 1} : select_impl(env, self, tr);
        if (!proof.rank || (!visible && proof.impl))
            continue;
        // On a type parameter, bounds on the parameter take precedence
        // over traits brought into scope with blanket implementations.
        bool bound = !proof.impl && (self->kind == T_PARAM || self->kind == T_PROJ);
        if (from_bound && !bound)
            continue;
        if (bound && !from_bound)
            best = NULL;
        from_bound = bound;
        if (!proof.ambiguous && (!proof.impl || !trait->params.len || method->kind != FN ||
            signature(method)->inputs.len <= 1))
            tr = proof.trait;
        if (best)
            error(seg->name, "ambiguous trait method '%s' for '%s' (%s, %s)",
                  method->name, type_name(self), best->def->parent->name, trait->name);
        best = method_type(env, method, seg, trait_args(self, tr));
    }
    return best;
}

static Type *find_method(Env *env, Type *actual, Segment *seg, int autoref) {
    Type *value = autoref ? pointer(T_REF, actual, autoref == 2) : actual;
    for (int pass = 0; pass < 2; pass++) {
        for (int kind = 0; kind <= 3; kind++) {
            Type *self = value;
            if (kind == 3) {
                if (value->kind != T_ADT || !value->args.len)
                    continue;
                self = prune(value->args.v[0]);
                if (lang(value->def, "pin")) {
                    if (self->kind == T_REF)
                        self = prune(self->base);
                    else if (self->kind == T_ADT && self->args.len)
                        self = prune(self->args.v[0]);
                }
            } else if (kind) {
                if (value->kind != T_REF || value->mut != (kind == 2))
                    continue;
                self = prune(value->base);
            }
            if (!kind && (self->kind == T_STR || self->kind == T_SLICE || self->kind == T_DYN))
                continue;
            Type *method = pass ? trait_method(env, self, seg, kind) :
                                  inherent_method(env, self, seg, kind);
            if (method)
                return method;
        }
    }
    return NULL;
}

Type *method(Check *cx, Expr *e) {
    Segment simple = {.name = e->name};
    Segment *seg = e->path ? &LAST(e->path->parts) : &simple;
    Expr *receiver_expr = e->a;
    Type *actual = check(cx, receiver_expr, NULL);
    Type *self = actual;
    bool unsize = false;
    for (int depth = 0; depth < 32; depth++) {
        for (int ref = 0; ref <= 2; ref++) {
            Type *fn = find_method(&cx->env, self, seg, ref);
            if (!fn)
                continue;
            Expr *arg = receiver_expr;
            if (ref) {
                arg = node(E_UNARY, e->name);
                arg->op = ref == 2 ? "&mut" : "&";
                arg->a = receiver_expr;
                arg->type = pointer(T_REF, receiver_expr->type, ref == 2);
                if (unsize) {
                    Expr *conv = node(E_COERCE, e->name);
                    conv->a = arg;
                    conv->type = pointer(T_REF, self, ref == 2);
                    arg = conv;
                }
            }
            Exprs args = {0};
            PUSH(args, arg);
            for (int i = 0; i < e->args.len; i++)
                PUSH(args, e->args.v[i]);
            e->args = args;
            e->kind = E_CALL;
            e->a = node(E_PATH, e->name);
            e->a->item = fn->def;
            e->a->type = fn;
            return fn;
        }
        if (self->kind == T_ARRAY) {
            self = new_type(T_SLICE, self->base);
            unsize = true;
        } else {
            receiver_expr = dereference(cx, receiver_expr, false);
            if (!receiver_expr || unsize)
                break;
            self = prune(receiver_expr->type);
        }
    }
    error(e->name, "no method '%s' for '%s'", e->name->text, type_name(actual));
}

Type *associated_value(Check *cx, Path *path) {
    Env *env = &cx->env;
    Segment *seg = &LAST(path->parts);
    Type *self = NULL, *trait = NULL;
    if (path->base && path->parts.len > 1) {
        Path prefix = *path;
        prefix.parts.len--;
        self = path_type(env, &prefix);
    } else if (path->base) {
        self = lower_type(env, path->base);
        if (path->trait) {
            Env bound = *env;
            bound.bound_subject = self;
            trait = lower_type(&bound, path->trait);
        }
    } else {
        Path prefix = *path;
        if (--prefix.parts.len == 0)
            return NULL;
        Tok *first = prefix.parts.v[0].name;
        if (prefix.parts.len > 1 && type_parameter(env, first->text))
            self = path_type(env, &prefix);
        if (prefix.parts.len == 1)
            self = type_parameter(env, first->text);
        if (self)
            self = normalize(env, self);
        if (!self && prefix.parts.len == 1)
            self = builtin_type(first->text);
        if (!self) {
            Item *owner = resolve(env->scope, &prefix, NS_TYPE, NULL);
            if (!owner || owner->kind == MOD)
                return NULL;
            Type *ty = item_type(env, owner, &LAST(prefix.parts), true);
            if (ty->kind == T_TRAIT) {
                trait = ty;
                self = var(ANY_TYPE);
            } else {
                self = normalize(env, ty);
            }
        }
    }
    if (trait) {
        Item *m = trait->def->members ? get(&trait->def->members->values, seg->name->text) : NULL;
        if (!m)
            error(seg->name, "unknown trait item '%s'", seg->name->text);
        return method_type(env, m, seg, trait_args(self, trait));
    }
    Type *fn = inherent_method(env, self, seg, -1);
    if (!fn)
        fn = trait_method(env, self, seg, -1);
    return fn;
}

Expr *dereference(Check *cx, Expr *source, bool mut) {
    Type *type = prune(source->type);
    Expr *out = node(E_UNARY, source->at);
    out->op = "*";
    out->a = source;
    if (type->kind == T_REF) {
        out->type = prune(type->base);
        return out;
    }
    if (type->kind == T_ADT && lang(type->def, "owned_box")) {
        out->op = "*box";
        out->type = prune(type->args.v[0]);
        return out;
    }
    if (type->kind != T_ADT && type->kind != T_PARAM && type->kind != T_PROJ &&
        type->kind != T_DYN)
        return NULL;

    const char *name = mut ? "deref_mut" : "deref";
    Item *trait = get(&lang_items, name);
    if (!trait)
        return NULL;
    Type *tr = named_type(T_TRAIT, trait, (Types){0});
    Proof proof = select_impl(&cx->env, type, tr);
    if (!proof.rank)
        return NULL;
    Item *method = get(&trait->members->values, name);
    Expr *call = node(E_CALL, source->at);
    call->a = node(E_PATH, source->at);
    call->a->item = method;
    call->a->type = named_type(T_ITEM, method, trait_args(type, tr));
    Expr *arg = node(E_UNARY, source->at);
    arg->op = mut ? "&mut" : "&";
    arg->a = source;
    arg->type = pointer(T_REF, type, mut);
    PUSH(call->args, arg);
    call->op = "projection";
    out->a = call;
    out->type = check(cx, call, NULL)->base;
    return out;
}

// Insert reborrows for &D -> &T where D: Deref<Target = T>. The
// resulting place is also used by method receiver adjustment.
Type *deref_coerce(Check *cx, Expr *e, Type *want) {
    Type *type = e->type;
    Type *target = prune(want->base);
    if (type->kind != T_REF || target->kind == T_DYN || compatible(type->base, target))
        return type;
    Expr *orig = NEW(Expr);
    *orig = *e;
    Expr *base = dereference(cx, orig, want->mut);
    for (int i = 0; base && i < 32; i++) {
        Type *t = prune(base->type);
        if (compatible(t, target) || (t->kind == T_ARRAY && target->kind == T_SLICE)) {
            *e = (Expr){.kind=E_UNARY, .at=orig->at, .a=base, .op=want->mut ? "&mut" : "&"};
            return e->type = pointer(T_REF, t, want->mut);
        }
        base = dereference(cx, base, want->mut);
    }
    return type;
}
