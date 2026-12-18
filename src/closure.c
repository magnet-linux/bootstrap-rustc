#include "check.h"
#include "trait.h"

bool fn_trait(Item *trait) {
    return lang(trait, "fn") || lang(trait, "fn_mut") || lang(trait, "fn_once");
}

// Recover a call signature from a function, a closure or a generic Fn
// bound. The hidden capture argument is not part of the source signature.
Type *callable(Env *env, Type *t) {
    t = prune(t);
    if (t->kind == T_FN)
        return t;
    if (t->kind == T_ITEM || t->kind == T_CLOSURE) {
        Signature *sig = signature(t->def);
        Type *fn = new_type(T_FN, subst(sig->result, t->args));
        fn->abi = t->def->abi;
        fn->variadic = sig->variadic;
        for (int i = sig->closure; i < sig->inputs.len; i++)
            PUSH(fn->args, subst(sig->inputs.v[i], t->args));
        return fn;
    }
    if (t->kind == T_REF)
        return callable(env, t->base);
    if (t->kind == T_ADT && lang(t->def, "owned_box"))
        return callable(env, t->args.v[0]);
    if (t->kind == T_DYN) {
        for (int i = 0; i < t->args.len; i++) {
            Type *trait = t->args.v[i];
            if (trait->kind == T_TRAIT && fn_trait(trait->def) && trait->args.len) {
                Type *output = projection(trait->def->at, t, trait, "Output");
                Type *fn = new_type(T_FN, normalize(env, output));
                fn->args = trait->args.v[0]->args;
                return fn;
            }
        }
    }
    if (!env)
        return NULL;
    for (int i = 0; i < env->bounds.len; i++) {
        Bound b = env->bounds.v[i];
        if (!fn_trait(b.trait->def) || !same(b.subject, t) || !b.trait->args.len)
            continue;
        Type *tuple = prune(b.trait->args.v[0]);
        if (tuple->kind != T_TUPLE)
            return NULL;
        Type *output = projection(b.at, t, b.trait, "Output");
        Type *fn = new_type(T_FN, normalize(env, output));
        fn->args = tuple->args;
        return fn;
    }
    return NULL;
}

// Collect field accesses only if there is no use of the whole place.
// Nested closures contribute the places they capture, not their bodies.
static bool field_uses(Expr *e, Local *v, Exprs *uses) {
    if (!e)
        return true;
    if (e->kind == E_PATH)
        return e->local != v;
    if (e->kind == E_FIELD && e->a->kind == E_PATH && e->a->local == v) {
        PUSH(*uses, e);
        return true;
    }
    if (e->kind == E_CLOSURE) {
        Locals captures = e->item->sig->captures;
        for (int i = 0; i < captures.len; i++)
            if (!field_uses(captures.v[i]->place, v, uses))
                return false;
        return true;
    }
    for (int i = 0; i < e->args.len; i++) {
        Expr *arg = e->args.v[i];
        if (!field_uses(e->kind == E_STRUCT ? arg->a : arg, v, uses))
            return false;
    }
    return field_uses(e->a, v, uses) && field_uses(e->b, v, uses) && field_uses(e->c, v, uses);
}

// Starting with Rust 2021, moving a field into a closure leaves the
// other fields with their original owner. Recurse for nested records.
static void capture_fields(Signature *sig, Local *v) {
    Type *t = prune(v->type);
    Exprs uses = {0};
    bool record = t->kind == T_ADT && t->def->kind == STRUCT;
    if ((t->kind != T_TUPLE && !record) || !field_uses(sig->body, v, &uses) || !uses.len) {
        PUSH(sig->captures, v);
        return;
    }
    if (record) {
        Item *drop = get(&lang_items, "drop");
        Tok *repr = attribute(t->def->attrs, "repr");
        if ((repr && is(repr+1, "(") && is(repr[1].inner, "packed")) ||
            (drop && select_impl(&sig->env, t, named_type(T_TRAIT, drop, (Types){0})).impl)) {
            PUSH(sig->captures, v);
            return;
        }
    }
    Locals fields = {0};
    for (int i = 0; i < uses.len; i++) {
        Expr *e = uses.v[i];
        if (e->kind == E_PATH)
            continue;
        Local *field = NULL;
        for (int j = 0; j < fields.len; j++)
            if (fields.v[j]->place->index == e->index)
                field = fields.v[j];
        if (!field) {
            field = NEW(Local);
            field->name = v->name;
            field->borrowed = v->borrowed;
            field->type = e->type;
            field->place = node(E_FIELD, e->at);
            field->place->a = v->place;
            field->place->index = e->index;
            field->place->type = e->type;
            field->index = sig->locals.len;
            PUSH(sig->locals, field);
            PUSH(fields, field);
        }
        *e = (Expr){.kind=E_PATH, .local=field, .type=e->type, .at=e->at,
                    .mutable_place=e->mutable_place};
    }
    for (int i = 0; i < fields.len; i++)
        capture_fields(sig, fields.v[i]);
}

static bool copied(Signature *sig, Type *type) {
    type = prune(type);
    if (integer(type) || floating(type) || type == TY(BOOL) || type == TY(CHAR) ||
        type->kind == T_PTR || type->kind == T_REF || type->kind == T_ITEM || type->kind == T_FN)
        return true;
    Item *copy = get(&lang_items, "copy");
    return copy && select_impl(&sig->env, type, named_type(T_TRAIT, copy, (Types){0})).rank;
}

// A non-move closure still owns a capture that it consumes. Classify
// uses after method resolution has made automatic borrows explicit.
static void move_capture(Signature *sig, Local *v) {
    if (!v || !v->place)
        return;
    Type *type = prune(v->type);
    if (type->kind == T_REF && type->mut) {
        // Passing an &mut through a captured local reborrows it
        // exclusively, even if the binding itself is immutable.
        v->mut = true;
        return;
    }
    if (copied(sig, type))
        return;
    v->borrowed = false;
    sig->once = true;
}

static bool by_value(Pattern *p) {
    if (!p)
        return false;
    if (p->kind == P_BIND && !p->by_ref)
        return true;
    for (int i = 0; i < p->parts.len; i++)
        if (by_value(p->parts.v[i]))
            return true;
    return false;
}

static void capture_uses(Signature *sig, Expr *e, bool consume) {
    if (!e)
        return;
    bool first = true;
    switch (e->kind) {
    case E_PATH:
        if (e->mutable_place && e->local && e->local->place)
            e->local->mut = true;
        if (consume)
            move_capture(sig, e->local);
        return;
    case E_CLOSURE: {
        Locals captures = e->item->sig->captures;
        for (int i = 0; i < captures.len; i++) {
            Local *cap = captures.v[i];
            if (cap->borrowed && cap->mut)
                cap->place->mutable_place = true;
            capture_uses(sig, cap->place, !cap->borrowed);
        }
        return;
    }
    case E_CALL: first = e->op && eq(e->op, "once"); break;
    case E_MATCH:
        first = false;
        for (int i = 0; i < e->args.len; i++)
            first |= by_value(e->args.v[i]->pat);
        break;
    case E_LET: first = by_value(e->pat); break;
    case E_UNARY: case E_BINARY: case E_INDEX: first = false; break;
    case E_FIELD:
        // Copying a field does not consume its enclosing value.
        first = consume && !copied(sig, e->type);
        break;
    case E_BLOCK: case E_FORMAT: first = consume; break;
    default: break;
    }
    if (e->a && ((e->kind == E_UNARY && eq(e->op, "&mut")) ||
                 (e->mutable_place && (e->kind == E_FIELD || e->kind == E_INDEX ||
                                       e->kind == E_UNARY))))
        e->a->mutable_place = true;
    capture_uses(sig, e->a, first);
    capture_uses(sig, e->b, true);
    capture_uses(sig, e->c, true);
    for (int i = 0; i < e->args.len; i++) {
        Expr *arg = e->args.v[i];
        capture_uses(sig, e->kind == E_STRUCT ? arg->a : arg, true);
    }
}

Type *closure_type(Check *cx, Expr *e, Type *expected) {
    Item *item = e->item = NEW(Item);
    item->kind = FN;
    item->name = "<closure>";
    item->scope = cx->env.scope;
    item->at = e->at;
    Signature *sig = item->sig = NEW(Signature);
    sig->closure = true;
    sig->generator = e->kind == E_GEN;
    sig->env = cx->env;
    Check inner = {.env = cx->env, .sig = sig, .outer = cx, .move = e->op != NULL};
    if (expected && e->args.len != expected->args.len)
        error(e->at, "expected %d closure arguments", expected->args.len);
    PUSH(sig->inputs, NULL);
    PUSH(sig->patterns, NULL);
    for (int i = 0; i < e->args.len; i++) {
        Expr *arg = e->args.v[i];
        Type *t = expected ? normalize(&cx->env, expected->args.v[i]) : var(ANY_TYPE);
        if (arg->annotation) {
            Type *declared = normalize(&cx->env, lower_type(&cx->env, arg->annotation));
            constrain(cx, arg->at, t, declared);
            t = declared;
        }
        PUSH(sig->inputs, t);
        PUSH(sig->patterns, arg->pat);
        bind_pattern(&inner, arg->pat, t);
    }
    Type *ret = expected ? expected->base : var(ANY_TYPE);
    if (sig->generator) {
        Types args = {0};
        PUSH(args, var(ANY_TYPE));
        sig->result = named_type(T_ADT, language_item(e->at, "Option"), args);
        ret = UNIT;
    }
    if (e->annotation)
        unify(e->at, ret, normalize(&cx->env, lower_type(&cx->env, e->annotation)));
    inner.returns = ret;
    Type *body = check(&inner, e->a, ret);
    if (body == TY(NEVER) && prune(ret)->kind == T_VAR)
        unify(e->at, ret, TY(NEVER));
    if (!sig->generator)
        sig->result = ret;
    sig->body = e->a;
    if (strcmp(cx->env.scope->crate->edition, "2021") >= 0) {
        Locals vars = sig->captures;
        sig->captures = (Locals){0};
        for (int i = 0; i < vars.len; i++)
            capture_fields(sig, vars.v[i]);
    }
    capture_uses(sig, sig->body, true);
    Types fields = {0};
    for (int i = 0; i < sig->captures.len; i++) {
        Local *v = sig->captures.v[i];
        // A closure can outlive the binding of a shared reference.
        // Capture the reference itself when reading through it.
        Type *type = prune(v->type);
        if (!v->mut && type->kind == T_REF && !type->mut)
            v->borrowed = false;
        Type *field = v->borrowed ? pointer(T_REF, v->type, v->mut) : v->type;
        PUSH(fields, field);
    }
    if (sig->generator) {
        sig->once = false;
        PUSH(fields, TY(U32));  // resume state
        PUSH(fields, TY(BOOL)); // dropping
    }
    if (fields.len) {
        sig->inputs.v[0] = pointer(T_PTR, tuple_type(fields), true);
    } else {
        // A capture-free closure can be called through a bare fn pointer.
        sig->closure = false;
        sig->inputs.v++;
        sig->inputs.len--;
        sig->inputs.cap--;
        sig->patterns.v++;
        sig->patterns.len--;
        sig->patterns.cap--;
    }
    return named_type(T_CLOSURE, item, cx->env.args);
}
