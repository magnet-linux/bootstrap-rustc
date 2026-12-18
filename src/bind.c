#include "check.h"
#include "trait.h"

static Expansion *local_context(Expansion *exp) {
    while (exp) {
        Tok *a = attribute(exp->macro->attrs, "rustc_macro_transparency");
        if (!a || !is(a+1, "=") || !is(a+2, "\"transparent\""))
            break;
        exp = exp->call->exp;
    }
    return exp;
}

static Local *local_at(Check *cx, Tok *name, Expansion *exp) {
    exp = local_context(exp);
    for (int i = cx->visible.len-1; i >= 0; i--) {
        Local *v = cx->visible.v[i];
        if (eq(v->name->text, name->text) && local_context(v->name->exp) == exp)
            return v;
    }
    while (exp && exp->macro->macro_owner == cx->sig) {
        Item *def = exp->macro;
        exp = local_context(exp->parent);
        for (int i = def->visible_at_definition-1; i >= 0; i--) {
            Local *v = cx->visible.v[i];
            if (eq(v->name->text, name->text) && local_context(v->name->exp) == exp)
                return v;
        }
    }
    if (!cx->outer)
        return NULL;
    Local *source = local_at(cx->outer, name, exp);
    if (!source)
        return NULL;
    for (int i = 0; i < cx->sig->captures.len; i++)
        if (cx->sig->captures.v[i]->place->local == source)
            return cx->sig->captures.v[i];
    Local *v = NEW(Local);
    v->name = source->name;
    v->place = node(E_PATH, name);
    v->place->local = source;
    v->place->type = source->type;
    v->borrowed = !cx->move;
    v->type = source->type;
    v->index = cx->sig->locals.len;
    PUSH(cx->sig->locals, v);
    PUSH(cx->sig->captures, v);
    PUSH(cx->visible, v);
    return v;
}

Local *local(Check *cx, Tok *name) {
    return local_at(cx, name, name->exp);
}

static void bind(Check *cx, Pattern *p, Type *type, int ref, int alt) {
    Tok *name = LAST(p->path->parts).name;
    if (p->by_ref)
        ref = p->mut ? 2 : 1;
    else if (p->mut)
        ref = 0;
    Type *binding = ref ? pointer(T_REF, type, ref == 2) : type;
    p->kind = P_BIND;
    p->by_ref = ref;
    if (alt >= 0) {
        for (int i = alt; i < cx->visible.len; i++) {
            Local *v = cx->visible.v[i];
            if (eq(v->name->text, name->text)) {
                p->local = v;
                unify(name, v->type, binding);
                return;
            }
        }
        error(name, "inconsistent binding '%s' in alternatives", name->text);
    }
    Local *v = p->local = NEW(Local);
    v->name = name;
    v->type = binding;
    v->mut = p->mut && !ref;
    v->index = cx->sig->locals.len;
    PUSH(cx->sig->locals, v);
    PUSH(cx->visible, v);
}

static void pattern(Check *cx, Pattern *p, Type *type, int ref, int alt) {
    if (!p)
        return;
    Tok *at = p->at;
    type = normalize(&cx->env, type);
    p->type = type;
    if (p->kind == P_MACRO) {
        Tok *tokens = expand_macro(cx->env.scope, p->path, p->tokens);
        if (!tokens)
            error(at, "unsupported pattern macro");
        Pattern *expanded = parse_pattern(cx->env.scope, &tokens, true);
        check_end(tokens);
        *p = *expanded;
        pattern(cx, p, type, ref, alt);
        return;
    }
    if (p->kind == P_PATH && p->path->parts.len == 1 && !p->path->base) {
        Item *item = resolve(cx->env.scope, p->path, NS_VALUE, NULL);
        if (!item || (item->kind != VARIANT && item->kind != STRUCT && item->kind != CONST))
            p->kind = P_BIND;
    }
    switch (p->kind) {
    case P_WILD: case P_REST:
        return;
    case P_BIND:
        bind(cx, p, type, ref, alt);
        if (p->parts.len)
            pattern(cx, p->parts.v[0], type, ref, alt);
        return;
    case P_REF:
        if (type->kind == T_VAR)
            unify(at, type, pointer(T_REF, var(ANY_TYPE), p->mut));
        type = prune(type);
        if (type->kind != T_REF)
            error(at, "reference pattern on '%s'", type_name(type));
        pattern(cx, p->parts.v[0], type->base, 0, alt);
        return;
    case P_OR: {
        int begin = cx->visible.len;
        for (int i = 0; i < p->parts.len; i++)
            pattern(cx, p->parts.v[i], type, ref, i && alt < 0 ? begin : alt);
        return;
    }
    default: break;
    }

    if (p->kind == P_PATH) {
        Item *item = resolve(cx->env.scope, p->path, NS_VALUE, NULL);
        if (!item) {
            Type *assoc = associated_value(cx, p->path);
            if (assoc)
                item = assoc->def;
        }
        if (item && item->kind == CONST) {
            p->kind = P_LITERAL;
            p->value = node(E_PATH, at);
            p->value->path = p->path;
            Type *t = check(cx, p->value, NULL);
            if (t->kind == T_REF) {
                unify(at, type, t);
                return;
            }
        }
    }
    // Reference adjustments update the default binding mode. Peeling
    // an owning pointer for a deref pattern preserves the current mode.
    while (!(p->kind == P_LITERAL && at->kind == STRING)) {
        if (type->kind == T_REF) {
            if (ref != 1)
                ref = type->mut ? 2 : 1;
            type = prune(type->base);
        } else if (type->kind == T_ADT && lang(type->def, "owned_box") &&
                   (!p->path || resolve(cx->env.scope, p->path, NS_TYPE, NULL) != type->def)) {
            type = prune(type->args.v[0]);
        } else if (type->kind == T_ADT && (p->kind == P_SLICE || p->kind == P_TUPLE)) {
            Item *pure = get(&lang_items, "deref_pure");
            if (!pure || !select_impl(&cx->env, type, named_type(T_TRAIT, pure, (Types){0})).rank)
                break;
            Type *tr = named_type(T_TRAIT, language_item(at, "deref"), (Types){0});
            type = normalize(&cx->env, projection(at, type, tr, "Target"));
        } else {
            break;
        }
        if (++p->derefs > 64)
            error(at, "too many dereferences in pattern");
    }
    p->type = type;
    if (p->kind == P_LITERAL) {
        check(cx, p->value, type);
        return;
    }
    if (p->kind == P_RANGE) {
        for (int i = 0; i < 2; i++)
            pattern(cx, p->parts.v[i], type, ref, alt);
        return;
    }
    if (p->kind == P_PATH || p->kind == P_CTOR || p->kind == P_STRUCT) {
        Type *target;
        p->variant = constructor(cx, p->path, &target, p->kind == P_STRUCT);
        constrain(cx, at, type, target);
        type = p->type = type->kind == T_PROJ ? target : prune(type);
    }
    if (p->kind == P_SLICE) {
        if (type->kind != T_ARRAY && type->kind != T_SLICE)
            error(at, "slice pattern on '%s'", type_name(type));
        for (int i = 0; i < p->parts.len; i++) {
            Pattern *sub = p->parts.v[i];
            Type *field = type->base;
            if (rest_pattern(sub)) {
                if (p->rest)
                    error(sub->at, "multiple '..' in slice pattern");
                p->rest = i+1;
                field = type;
                if (type->kind == T_ARRAY && sub->kind == P_BIND) {
                    Type *size = prune(type->args.v[0]);
                    if (size->kind != T_CONST || size->value < (unsigned)p->parts.len-1)
                        error(sub->at, "unknown array rest length");
                    field = array_type(type->base, constant(size->value-p->parts.len+1));
                }
            }
            pattern(cx, sub, field, ref, alt);
        }
        if (type->kind == T_ARRAY && !p->rest)
            unify(at, type->args.v[0], constant(p->parts.len));
        return;
    }
    if (p->kind == P_TUPLE && (type->kind == T_VAR || type->kind == T_PROJ)) {
        Types fields = {0};
        for (int i = 0; i < p->parts.len; i++)
            PUSH(fields, var(ANY_TYPE));
        Type *tuple = tuple_type(fields);
        constrain(cx, at, type, tuple);
        type = p->type = tuple;
    }
    if (type->kind != T_TUPLE && (type->kind != T_ADT || !p->variant))
        error(at, "cannot destructure '%s'", type_name(type));
    int n = type->kind == T_TUPLE ? type->args.len : p->variant->fields.len;
    int index = 0;
    for (int i = 0; i < p->parts.len; i++) {
        Pattern *sub = p->parts.v[i];
        if (sub->kind == P_REST) {
            index = n - (p->parts.len-i-1);
            continue;
        }
        if (sub->field)
            index = field_index(type, p->variant, sub->field);
        if (index < 0 || index >= n)
            error(at, "wrong number of fields in pattern");
        sub->index = index;
        pattern(cx, sub, field_type(type, p->variant, index++), ref, alt);
    }
}

void bind_pattern(Check *cx, Pattern *pat, Type *type) {
    pattern(cx, pat, type, 0, -1);
}
