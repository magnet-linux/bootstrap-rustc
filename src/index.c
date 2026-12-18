#include "check.h"
#include "trait.h"

Type *range_expr(Check *cx, Expr *e, Type *want) {
    bool inclusive = eq(e->op, "..=");
    if (inclusive && !e->b)
        error(e->at, "inclusive range must have an end");
    const char *name = e->a
        ? (!e->b ? "RangeFrom" : inclusive ? "RangeInclusive" : "Range")
        : (!e->b ? "RangeFull" : inclusive ? "RangeToInclusive" : "RangeTo");
    Item *def = language_item(e->at, name);
    Type *type = item_type(&cx->env, def, NULL, true);
    if (want && compatible(want, type))
        unify(e->at, want, type);
    if (inclusive && e->a) {
        Expr *call = node(E_CALL, e->at);
        call->a = node(E_PATH, e->at);
        call->a->item = language_item(e->at, "range_inclusive_new");
        call->a->type = named_type(T_ITEM, call->a->item, type->args);
        PUSH(call->args, e->a);
        PUSH(call->args, e->b);
        *e = *call;
        return check(cx, e, type);
    }
    Expr *limits[] = {e->a, e->b};
    e->kind = E_STRUCT;
    e->item = def;
    e->a = e->b = NULL;
    for (int i = 0; i < 2; i++) {
        if (!limits[i])
            continue;
        Expr *field = node(E_FIELD, limits[i]->at);
        field->index = e->args.len;
        field->a = limits[i];
        field->type = check(cx, limits[i], type->args.v[0]);
        PUSH(e->args, field);
    }
    return type;
}

Type *index_expr(Check *cx, Expr *e, Type *base) {
    Type *idx = check(cx, e->b, NULL);
    bool mut = e->mutable_place;
    const char *name = mut ? "index_mut" : "index";
    Item *trait = NULL;
    for (int n = 0; n < 32; n++) {
        bool seq = base->kind == T_ARRAY || base->kind == T_SLICE;
        if (seq && compatible(idx, TY(USIZE))) {
            unify(e->b->at, TY(USIZE), idx);
            return base->base;
        }
        trait = language_item(e->at, name);
        Type *tr = named_type(T_TRAIT, trait, (Types){0});
        PUSH(tr->args, idx);
        if (seq || select_impl(&cx->env, base, tr).rank)
            break;
        // The argument to Index::index is a coercion site. Try a
        // reborrow through extra references before dereferencing base.
        Type *candidate = idx;
        bool found = false;
        while (candidate->kind == T_REF && prune(candidate->base)->kind == T_REF) {
            candidate = prune(candidate->base);
            tr->args.v[0] = candidate;
            if (select_impl(&cx->env, base, tr).rank) {
                idx = candidate;
                found = true;
                break;
            }
        }
        if (found)
            break;
        Expr *next = dereference(cx, e->a, mut);
        if (!next)
            error(e->at, "cannot index '%s' by '%s'", type_name(base), type_name(idx));
        e->a = next;
        base = prune(next->type);
    }
    Item *method = get(&trait->members->values, name);
    Types args = {0};
    PUSH(args, base);
    PUSH(args, idx);
    Expr *call = node(E_CALL, e->at);
    call->a = node(E_PATH, e->at);
    call->a->item = method;
    call->a->type = named_type(T_ITEM, method, args);
    Expr *arg = node(E_UNARY, e->at);
    arg->op = mut ? "&mut" : "&";
    arg->a = e->a;
    call->op = "projection";
    PUSH(call->args, arg);
    PUSH(call->args, e->b);
    *e = (Expr){.kind = E_UNARY, .op = "*", .a = call, .at = e->at};
    return check(cx, call, NULL)->base;
}
