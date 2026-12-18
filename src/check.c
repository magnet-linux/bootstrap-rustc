#include "check.h"
#include "trait.h"

static Type *literal(Tok *at) {
    if (at->kind == STRING) {
        size_t n;
        const char *s = unquote(at, &n);
        if (at->text[0] == 'c') {
            if (memchr(s, 0, n))
                error(at, "interior NUL in C string");
            Type *cstr = named_type(T_ADT, language_item(at, "CStr"), (Types){0});
            return pointer(T_REF, cstr, false);
        }
        Type *base = at->text[0] == 'b' ? array_type(TY(U8), constant(n)) : TY(STR);
        return pointer(T_REF, base, false);
    }
    if (at->kind == CHARACTER) {
        char_literal(at);
        return at->text[0] == 'b' ? TY(U8) : TY(CHAR);
    }
    if (at->kind == NUMBER)
        return number_type(at);
    return TY(BOOL);
}

Item *constructor(Check *cx, Path *path, Type **type, bool braces) {
    Tok *at = path->at;
    Item *item = resolve(cx->env.scope, path, NS_TYPE, NULL);
    if (!braces) {
        Item *value = resolve(cx->env.scope, path, NS_VALUE, NULL);
        if (value && value->kind == VARIANT)
            item = value;
    }
    if (is(at, "Self") && cx->env.self) {
        *type = cx->env.self;
        if ((*type)->kind != T_ADT)
            error(at, "Self is not a concrete type");
        item = (*type)->def;
        if (path->parts.len > 1 && item->members)
            item = get(&item->members->names, LAST(path->parts).name->text);
    } else if (!item && path->parts.len > 1) {
        Path prefix = *path;
        prefix.parts.len--;
        Item *owner = resolve(cx->env.scope, &prefix, NS_TYPE, NULL);
        if (owner && owner->kind == ALIAS) {
            *type = normalize(&cx->env, item_type(&cx->env, owner, &LAST(prefix.parts), true));
            if ((*type)->kind == T_ADT && (*type)->def->kind == ENUM)
                item = get(&(*type)->def->members->names, LAST(path->parts).name->text);
        }
    } else if (item) {
        int n = path->parts.len;
        Segment *seg = &LAST(path->parts);
        Item *owner = item;
        if (item->kind == VARIANT) {
            owner = item->parent;
            if (n > 1 && path->parts.v[n-2].args.len)
                seg = &path->parts.v[n-2];
        }
        *type = item_type(&cx->env, owner, seg, true);
        if (item->kind == ALIAS) {
            *type = normalize(&cx->env, *type);
            item = (*type)->def;
        }
    }
    if (!item || (item->kind != STRUCT && item->kind != UNION && item->kind != VARIANT))
        error(at, "unknown constructor '%s'", LAST(path->parts).name->text);
    return item;
}

static void infer_receiver(Check *cx, Tok *at, Type *fn);

static Type *value_path(Check *cx, Expr *e) {
    Path *path = e->path;
    Tok *at = e->at;
    if (path->parts.len == 1 && !path->absolute && !path->base) {
        e->local = local(cx, path->parts.v[0].name);
        if (e->local)
            return e->local->type;
        Type *param = type_parameter(&cx->env, path->parts.v[0].name->text);
        if (param && param->kind == T_PARAM && param->base) {
            e->instance = param;
            return param->base;
        }
    }
    Item *item = resolve(cx->env.scope, path, NS_VALUE, NULL);
    if ((!item || (item->parent && item->parent->kind == TRAIT)) &&
        (path->parts.len > 1 || path->base)) {
        Type *assoc = associated_value(cx, path);
        if (assoc) {
            e->item = assoc->def;
            if (assoc->def->kind == FN)
                return assoc;
            e->instance = assoc;
            infer_receiver(cx, at, assoc);
            return subst(signature(assoc->def)->result, assoc->args);
        }
    }
    if (!item && !is(at, "Self") && path->parts.len == 1)
        error(at, "unresolved value '%s'", LAST(path->parts).name->text);
    if (item && (item->kind == FN || item->kind == CONST || item->kind == STATIC)) {
        e->item = item;
        Types args = instantiate(&cx->env, item, &LAST(path->parts), (Types){0}, true);
        Signature *sig = signature(item);
        while (args.len < sig->env.args.len)
            PUSH(args, var(ANY_TYPE));
        if (item->kind == FN)
            return named_type(T_ITEM, item, args);
        e->instance = named_type(T_ITEM, item, args);
        return subst(sig->result, args);
    }
    Type *type;
    item = e->item = constructor(cx, path, &type, false);
    if (item->tuple)
        return named_type(T_ITEM, item, type->args);
    if (item->fields.len)
        error(at, "missing fields of '%s'", item->name);
    return type;
}

static void infer_equalities(Check *cx, Tok *at, Env *env, Types args);

static Type *closure_hint(Check *cx, Signature *sig, int input, Types args, Type *want) {
    Type *hint = callable(&sig->env, sig->inputs.v[input]);
    if (hint)
        return normalize(&cx->env, subst(hint, args));
    return want ? callable(&cx->env, want) : NULL;
}

static void check_args(Check *cx, Expr *e, Type *fn, Types inputs) {
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < e->args.len; i++) {
            Expr *arg = e->args.v[i];
            Expr *tail = arg;
            while ((tail->kind == E_BLOCK && !tail->args.len && tail->a) ||
                   (tail->kind == E_UNARY && *tail->op == '&'))
                tail = tail->a;
            if ((tail->kind == E_CLOSURE) != pass)
                continue;
            Type *want = i < inputs.len ? normalize(&cx->env, inputs.v[i]) : NULL;
            if (tail->kind == E_CLOSURE && !tail->type && fn->kind == T_ITEM) {
                infer_receiver(cx, e->at, fn);
                Signature *sig = signature(fn->def);
                infer_equalities(cx, e->at, &sig->env, fn->args);
                Type *hint = closure_hint(cx, sig, i, fn->args, want);
                tail->type = closure_type(cx, tail, hint);
            }
            check(cx, arg, want);
            // In Trait::method(receiver, ...), the first argument can fix
            // the trait parameters needed for coercing the remaining inputs.
            if (!i && e->args.len > 1 && fn->kind == T_ITEM && fn->def->parent &&
                fn->def->parent->kind == TRAIT && fn->def->parent->params.len &&
                concrete(fn->args.v[0]))
                infer_receiver(cx, e->at, fn);
        }
    }
}

static bool has_projection(Type *t) {
    t = prune(t);
    if (t->kind == T_PROJ || (t->base && has_projection(t->base)))
        return true;
    for (int i = 0; i < t->args.len; i++)
        if (has_projection(t->args.v[i]))
            return true;
    return false;
}

static bool has_vars(Type *t) {
    t = prune(t);
    if (t->kind == T_VAR)
        return true;
    if (t->base && has_vars(t->base))
        return true;
    for (int i = 0; i < t->args.len; i++)
        if (has_vars(t->args.v[i]))
            return true;
    return false;
}

// A projection like <_ as FromStr>::Err can be constrained by a closure
// parameter before the closure's return value fixes the receiver.
void constrain(Check *cx, Tok *at, Type *a, Type *b) {
    a = prune(a);
    b = prune(b);
    if (is_ptr(a) && a->kind == b->kind && a->mut == b->mut) {
        constrain(cx, at, a->base, b->base);
        return;
    }
    // Matching Result<T, T::Error> can determine T before its projection.
    if (a->kind == b->kind && (a->kind == T_ADT || a->kind == T_TUPLE) &&
        a->def == b->def && a->args.len == b->args.len &&
        !compatible(a, b) && (has_projection(a) || has_projection(b))) {
        for (int i = 0; i < a->args.len; i++)
            constrain(cx, at, normalize(&cx->env, a->args.v[i]),
                      normalize(&cx->env, b->args.v[i]));
        return;
    }
    if (compatible(a, b) || !(has_projection(a) || has_projection(b)) ||
        !(has_vars(a) || has_vars(b))) {
        unify(at, a, b);
        return;
    }
    while (cx->outer)
        cx = cx->outer;
    if (!cx->sig)
        error(at, "cannot resolve associated type");
    PUSH(cx->sig->constraints, ((Constraint){at, a, b}));
}

static void infer_equalities(Check *cx, Tok *at, Env *env, Types args) {
    for (int i = 0; i < env->equalities.len; i++) {
        Equality eqn = env->equalities.v[i];
        Type *a = subst(eqn.lhs, args);
        if (lang(a->def, "fn_once_output")) {
            Type *fn = callable(&cx->env, a->base);
            if (fn)
                a = fn->base;
        }
        a = normalize(&cx->env, a);
        Type *b = normalize(&cx->env, subst(eqn.rhs, args));
        if (a->kind == T_PROJ && has_vars(a)) {
            Check *body = cx;
            while (body->outer)
                body = body->outer;
            if (has_vars(b))
                PUSH(body->projections, ((Constraint){at, a, b}));
            continue;
        }
        if (compatible(a, b))
            unify(at, a, b);
    }
}

static bool untyped_closure(Type *t) {
    t = prune(t);
    if (t->kind == T_REF)
        return untyped_closure(t->base);
    if (t->kind == T_CLOSURE) {
        Signature *sig = t->def->sig;
        for (int i = sig->closure; i < sig->inputs.len; i++)
            if (has_vars(sig->inputs.v[i]))
                return true;
        return has_vars(sig->result);
    }
    for (int i = 0; i < t->args.len; i++)
        if (untyped_closure(t->args.v[i]))
            return true;
    return false;
}

static void infer_bound(Check *cx, Tok *at, Type *self, Type *tr, int depth) {
    if (depth > 16)
        return;
    self = normalize(&cx->env, self);
    tr = normalize(&cx->env, tr);
    if (!has_vars(self) && !has_vars(tr) && !untyped_closure(self))
        return;
    Proof proof = select_impl(&cx->env, self, tr);
    if (!proof.rank || proof.ambiguous) {
        if (!depth) {
            while (cx->outer)
                cx = cx->outer;
            PUSH(cx->pending, ((Bound){self, tr, at}));
        }
        return;
    }
    if (proof.impl) {
        Type *resolved = subst(signature(proof.impl)->env.self, proof.args);
        if (compatible(self, resolved))
            unify(at, self, resolved);
        // An impl of a marker trait can constrain a function item's
        // otherwise unknown generic parameters through an Fn bound.
        Env *impl = &signature(proof.impl)->env;
        infer_equalities(cx, at, impl, proof.args);
        for (int i = 0; i < impl->bounds.len; i++) {
            Bound b = impl->bounds.v[i];
            Type *target = subst(b.subject, proof.args);
            if (!fn_trait(b.trait->def) || !b.trait->args.len) {
                Type *req = subst(b.trait, proof.args);
                if (!same(self, target) || !same(tr, req))
                    infer_bound(cx, at, target, req, depth+1);
                continue;
            }
            Type *fn = callable(&cx->env, target);
            if (!fn)
                continue;
            Type *tuple = subst(b.trait->args.v[0], proof.args);
            Type *actual = tuple_type(fn->args);
            if (compatible(tuple, actual))
                unify(at, tuple, actual);
        }
    }
    Type *resolved = normalize(&cx->env, proof.trait);
    if (compatible(tr, resolved))
        unify(at, tr, resolved);
    // A blanket impl can be known before its own obligations are.
    // For instance Result<V, E>: FromIterator<Result<T, E>> needs
    // V: FromIterator<T>, and V may only become known at the next use.
    if (!depth && proof.impl && (has_vars(self) || has_vars(tr))) {
        while (cx->outer)
            cx = cx->outer;
        PUSH(cx->pending, ((Bound){self, tr, at}));
    }
}

static void solve_bounds(Check *cx) {
    while (cx->outer)
        cx = cx->outer;
    // Work back from callers into their arguments. Solving an associated
    // type can make an impl selectable and vice versa. Only retry while
    // there are fewer unresolved obligations.
    int left = cx->pending.len + cx->projections.len;
    while (left) {
        int remaining = 0;
        for (int i = cx->pending.len - 1; i >= 0; i--) {
            Bound b = cx->pending.v[i];
            infer_bound(cx, b.at, b.subject, b.trait, 1);
            if (has_vars(b.subject) || has_vars(b.trait) || untyped_closure(b.subject))
                remaining++;
        }
        for (int i = 0; i < cx->projections.len; i++) {
            Constraint c = cx->projections.v[i];
            Type *a = normalize(&cx->env, c.lhs);
            Type *b = normalize(&cx->env, c.rhs);
            if (a->kind == T_PROJ && has_vars(a))
                remaining++;
            else if (compatible(a, b))
                unify(c.at, a, b);
        }
        if (remaining >= left)
            break;
        left = remaining;
    }
}

static void infer_unsize(Check *cx, Tok *at, Type *src, Type *dst) {
    while (dst->kind == T_ADT && src->def == dst->def && dst->def->kind == STRUCT &&
           dst->def->fields.len) {
        int last = dst->def->fields.len - 1;
        src = normalize(&cx->env, field_type(src, NULL, last));
        dst = normalize(&cx->env, field_type(dst, NULL, last));
    }
    if (src->kind == T_ARRAY && dst->kind == T_SLICE) {
        unify(at, src->base, dst->base);
        return;
    }
    if (dst->kind != T_DYN)
        return;
    if (src->kind == T_CLOSURE || src->kind == T_ITEM) {
        Type *expected = callable(&cx->env, dst);
        if (expected)
            constrain(cx, at, expected, normalize(&cx->env, callable(&cx->env, src)));
    }
    if (!has_vars(src))
        return;
    for (int i = 0; i < dst->args.len; i++) {
        Type *tr = dst->args.v[i];
        if (tr->kind == T_BINDING) {
            Type *proj = named_type(T_PROJ, tr->def, tr->args);
            proj->base = src;
            Type *actual = normalize(&cx->env, proj);
            if (compatible(actual, tr->base))
                unify(at, actual, tr->base);
            continue;
        }
        Env *env = &signature(tr->def)->env;
        Types params = trait_args(src, tr);
        for (int j = 0; j < env->equalities.len; j++) {
            Equality eqn = env->equalities.v[j];
            Type *a = normalize(&cx->env, subst(eqn.lhs, params));
            Type *b = normalize(&cx->env, subst(eqn.rhs, params));
            if (compatible(a, b))
                unify(at, a, b);
        }
    }
}

static void infer_receiver(Check *cx, Tok *at, Type *fn) {
    fn = prune(fn);
    if (fn->kind != T_ITEM || !fn->def->parent || fn->def->parent->kind != TRAIT)
        return;
    Env *callee = &signature(fn->def)->env;
    Type *tr = subst(callee->trait, fn->args);
    infer_bound(cx, at, fn->args.v[0], tr, 0);
}

// stdarch predates const generics. The attribute records which
// source arguments to move into the function's const parameters.
static void legacy_constants(Check *cx, Expr *e, Type *fn) {
    Tok *attr = attribute(fn->def->attrs, "rustc_legacy_const_generics");
    if (!attr || !is(attr+1, "("))
        return;
    Tok *p = attr[1].inner;
    Signature *sig = signature(fn->def);
    int n = 0;
    while (p->kind) {
        U128 index = int_literal(p++, NULL);
        if (index >= (unsigned)e->args.len || !e->args.v[index] ||
            n >= sig->env.args.len || !sig->env.args.v[n]->base)
            error(e->at, "invalid legacy const argument");
        Expr *arg = e->args.v[index];
        Type *param = sig->env.args.v[n];
        check(cx, arg, param->base);
        Type *value = arg->instance && arg->instance->kind == T_PARAM ?
                      arg->instance : constant(eval_scalar(&cx->env, arg, param->base));
        unify(arg->at, fn->args.v[n++], value);
        e->args.v[index] = NULL;
        if (p->kind)
            expect(&p, ",");
    }
    int len = 0;
    for (int i = 0; i < e->args.len; i++)
        if (e->args.v[i])
            e->args.v[len++] = e->args.v[i];
    e->args.len = len;
}

static Type *call(Check *cx, Expr *e, Type *want) {
    // For a directly invoked closure, its arguments can determine the
    // types needed to resolve methods and projections inside the body.
    if (e->kind == E_CALL && e->a->kind == E_CLOSURE && !e->a->type &&
        e->args.len == e->a->args.len) {
        Type *hint = new_type(T_FN, var(ANY_TYPE));
        for (int i = 0; i < e->args.len; i++) {
            Type *t = e->a->args.v[i]->annotation ? var(ANY_TYPE) :
                      check(cx, e->args.v[i], NULL);
            PUSH(hint->args, t);
        }
        e->a->type = closure_type(cx, e->a, hint);
    }
    Type *fn = e->kind == E_METHOD ? method(cx, e) : check(cx, e->a, NULL);
    Type *result;
    Types inputs;
    bool variadic;
    if (fn->kind == T_ITEM) {
        Signature *sig = signature(fn->def);
        if (e->args.len > sig->inputs.len && fn->args.len)
            legacy_constants(cx, e, fn);
        result = subst(sig->result, fn->args);
        if (!has_vars(result))
            result = normalize(&cx->env, result);
        inputs = subst_list(sig->inputs, fn->args);
        variadic = sig->variadic;
    } else {
        Type *sig = callable(&cx->env, fn);
        for (int depth = 0; !sig && depth < 32; depth++) {
            Expr *deref = dereference(cx, e->a, false);
            if (!deref)
                break;
            e->a = deref;
            fn = prune(deref->type);
            sig = callable(&cx->env, fn);
        }
        if (!sig)
            error(e->at, "cannot call value of type '%s'", type_name(fn));
        if (fn->kind == T_DYN && e->a->kind == E_UNARY && eq(e->a->op, "*"))
            e->a = e->a->a;
        for (int i = 0; i < cx->env.bounds.len; i++) {
            Bound b = cx->env.bounds.v[i];
            if (same(b.subject, fn) && fn_trait(b.trait->def)) {
                if (lang(b.trait->def, "fn_once"))
                    e->op = "once";
                break;
            }
        }
        result = sig->base;
        inputs = sig->args;
        variadic = sig->variadic;
    }
    if (!want && e->hint)
        want = prune(e->hint);
    if (e->expected_pointee && prune(e->expected_pointee)->kind != T_VAR && is_ptr(result) && compatible(result->base, e->expected_pointee))
        unify(e->at, e->expected_pointee, result->base);
    Type *target = pointee(want);
    Type *source = pointee(result);
    if (target && source && source->kind == T_VAR && result->kind == T_ADT &&
        wide(target)) {
        for (int i = 0; i < inputs.len && i < e->args.len; i++) {
            Expr *arg = e->args.v[i];
            if (prune(inputs.v[i]) == source && arg->kind == E_CLOSURE && !arg->type)
                arg->type = closure_type(cx, arg, callable(&cx->env, target));
        }
    } else if (want && want->kind != T_VAR && !has_projection(result) && compatible(want, result))
        unify(e->at, want, result);
    if (inputs.len > e->args.len || (!variadic && inputs.len != e->args.len))
        error(e->at, "expected %d arguments, got %d", inputs.len, e->args.len);
    // A bound on an already known receiver can fix an input type. Apply
    // it before arguments so e.g. join(&string) can coerce to join(&str).
    if (fn->kind == T_ITEM && has_vars(fn)) {
        Env *callee = &signature(fn->def)->env;
        for (int i = 0; i < callee->bounds.len; i++) {
            Bound b = callee->bounds.v[i];
            if (!b.trait->args.len)
                continue;
            Type *subject = subst(b.subject, fn->args);
            if (!has_vars(subject))
                infer_bound(cx, e->at, subject, subst(b.trait, fn->args), 1);
        }
    }
    check_args(cx, e, fn, inputs);
    if (fn->kind == T_ITEM) {
        Env *callee = &signature(fn->def)->env;
        for (int i = 0; i < callee->bounds.len; i++) {
            Bound b = callee->bounds.v[i];
            Type *subject = subst(b.subject, fn->args);
            if (!fn_trait(b.trait->def) || !b.trait->args.len) {
                infer_bound(cx, e->at, subject, subst(b.trait, fn->args), 0);
                continue;
            }
            Type *sig = callable(&cx->env, subject);
            if (sig) {
                Type *tuple = normalize(&cx->env, subst(b.trait->args.v[0], fn->args));
                Type *actual = normalize(&cx->env, tuple_type(sig->args));
                if (compatible(tuple, actual) || (prune(subject)->kind == T_ITEM &&
                    has_vars(actual) && has_projection(actual)))
                    constrain(cx, e->at, tuple, actual);
                infer_receiver(cx, e->at, subject);
            }
        }
        infer_equalities(cx, e->at, callee, fn->args);
        // Extend<A> can infer A from the method bound IntoIterator<Item=A>.
        infer_receiver(cx, e->at, fn);
    }
    if (getenv("BRC_TRACE"))
        fprintf(stderr, "call %s -> %s\n", type_name(fn), type_name(normalize(&cx->env, result)));
    return normalize(&cx->env, result);
}

static Type *structure(Check *cx, Expr *e, Type *want) {
    Type *type;
    Item *def = e->item = constructor(cx, e->path, &type, true);
    if (want && compatible(type, want))
        unify(e->at, want, type);
    bool *seen = ARRAY(bool, def->fields.len);
    for (int i = 0; i < e->args.len; i++) {
        Expr *field = e->args.v[i];
        int idx = field_index(type, def, field->name);
        if (seen[idx])
            error(field->name, "duplicate field '%s'", field->name->text);
        seen[idx] = true;
        field->index = idx;
        Type *input = field_type(type, def, idx);
        if (field->a->kind == E_CLOSURE) {
            Type *hint = closure_hint(cx, signature(def), idx, type->args, input);
            field->a->type = closure_type(cx, field->a, hint);
        }
        field->type = check(cx, field->a, input);
    }
    if (e->a)
        check(cx, e->a, type);
    if (e->op && eq(e->op, "..")) {
        for (int i = 0; i < def->fields.len; i++) {
            if (seen[i])
                continue;
            Field f = def->fields.v[i];
            if (!f.fallback)
                error(e->at, "missing field '%s' without a default", f.name->text);
            Expr *field = node(E_FIELD, e->at);
            field->index = i;
            field->name = f.name;
            field->a = node(E_PATH, f.fallback->at);
            field->a->item = f.fallback;
            field->a->instance = named_type(T_ITEM, f.fallback, type->args);
            field->a->type = field->type = field_type(type, def, i);
            PUSH(e->args, field);
        }
    }
    if (!e->a && e->args.len != (def->kind == UNION ? 1 : def->fields.len))
        error(e->at, "wrong number of fields for '%s'", def->name);
    return type;
}

static Type *deref(Expr *e, Type *type) {
    type = prune(type);
    while (type->kind == T_REF) {
        Expr *base = NEW(Expr);
        *base = *e;
        *e = (Expr){.kind = E_UNARY, .op = "*", .at = base->at,
                    .a = base, .type = type->base};
        type = prune(type->base);
    }
    return type;
}

static bool assignment(const char *op) {
    return eq(op, "=") || eq(op, "+=") || eq(op, "-=") || eq(op, "*=") ||
           eq(op, "/=") || eq(op, "%=") || eq(op, "&=") || eq(op, "|=") ||
           eq(op, "^=") || eq(op, "<<=") || eq(op, ">>=");
}

static Expr *borrow(Expr *e, bool mut) {
    Expr *ref = node(E_UNARY, e->at);
    ref->op = mut ? "&mut" : "&";
    ref->a = e;
    ref->type = pointer(T_REF, e->type, mut);
    return ref;
}

static Type *overloaded(Check *cx, Expr *e, bool cmp) {
    static const struct { const char *op, *trait, *method; } operators[] = {
        {"==","eq","eq"}, {"!=","eq","ne"}, {"<","partial_ord","lt"},
        {">","partial_ord","gt"}, {"<=","partial_ord","le"}, {">=","partial_ord","ge"},
        {"+","add","add"}, {"-","sub","sub"}, {"*","mul","mul"}, {"/","div","div"},
        {"%","rem","rem"}, {"&","bitand","bitand"}, {"|","bitor","bitor"},
        {"^","bitxor","bitxor"}, {"<<","shl","shl"}, {">>","shr","shr"},
        {NULL,NULL,NULL}
    };
    const char *op = e->op;
    bool assign = assignment(op);
    if (assign)
        op = intern(op, strlen(op)-1);
    int i = 0;
    while (operators[i].op && !eq(operators[i].op, op))
        i++;
    if (!operators[i].op)
        error(e->at, "unsupported operator '%s'", op);
    const char *method = operators[i].method;
    if (assign)
        method = fmt("%s_assign", method);
    Item *trait = language_item(e->at, assign ? method : operators[i].trait);
    Item *fn = get(&trait->members->values, method);
    Type *lhs = e->a->type;
    Type *expected = NULL;
    if (!cmp || (lhs->kind == T_ADT && e->b->kind == E_CALL)) {
        Type *tr = named_type(T_TRAIT, trait, variables(1));
        Proof p = select_impl(&cx->env, lhs, tr);
        if (p.rank && !p.ambiguous)
            expected = p.trait->args.v[0];
    }
    Type *rhs = check(cx, e->b, expected);
    // A comparison on &T may take &&T by deref coercion. Prefer an
    // implementation for the actual pair of types if there is one.
    if (cmp && lhs->kind == T_REF && rhs->kind == T_REF && !compatible(lhs, rhs)) {
        Type *tr = named_type(T_TRAIT, trait, variables(1));
        tr->args.v[0] = rhs;
        if (!select_impl(&cx->env, lhs, tr).rank) {
            tr->args.v[0] = lhs;
            if (select_impl(&cx->env, lhs, tr).rank)
                rhs = check(cx, e->b, lhs);
        }
    }
    if (compatible(lhs, rhs))
        unify(e->at, lhs, rhs);
    Types args = {0};
    PUSH(args, lhs);
    PUSH(args, rhs);
    Expr *callee = node(E_PATH, e->at);
    callee->type = named_type(T_ITEM, fn, args);
    callee->item = fn;
    e->kind = E_CALL;
    PUSH(e->args, cmp || assign ? borrow(e->a, assign) : e->a);
    PUSH(e->args, cmp ? borrow(e->b, false) : e->b);
    e->a = callee;
    e->b = NULL;
    return call(cx, e, NULL);
}

static void assignee(Check *cx, Expr *e, Type *rhs) {
    rhs = normalize(&cx->env, rhs);
    if (e->kind == E_CALL)
        error(e->at, "unsupported tuple constructor in assignment");
    if (e->kind == E_PATH && is(e->at, "_"))
        return;
    if (e->kind == E_STRUCT) {
        Type *t = e->type;
        if (!t)
            e->item = constructor(cx, e->path, &t, true);
        if (e->item->kind != STRUCT || e->a)
            error(e->at, "expected struct in destructuring assignment");
        unify(e->at, t, rhs);
        e->type = t;
        bool *seen = ARRAY(bool, e->item->fields.len);
        for (int i = 0; i < e->args.len; i++) {
            Expr *field = e->args.v[i];
            int idx = field->index = field_index(t, NULL, field->name);
            if (seen[idx])
                error(field->at, "duplicate field in destructuring assignment");
            seen[idx] = true;
            assignee(cx, field->a, field_type(t, NULL, idx));
        }
        if (!e->op && e->args.len != e->item->fields.len)
            error(e->at, "missing field in destructuring assignment");
        return;
    }
    if (e->kind != E_TUPLE && e->kind != E_ARRAY) {
        e->mutable_place = true;
        constrain(cx, e->at, check(cx, e, NULL), rhs);
        return;
    }
    bool array = e->kind == E_ARRAY;
    if (rhs->kind != (array ? T_ARRAY : T_TUPLE))
        error(e->at, "expected %s in destructuring assignment", array ? "array" : "tuple");
    if (array && (rhs->args.v[0]->kind != T_CONST || rhs->args.v[0]->value > INT_MAX))
        error(e->at, "expected a fixed array length in destructuring assignment");
    int count = array ? (int)rhs->args.v[0]->value : rhs->args.len;
    e->type = rhs;
    int index = 0;
    bool rest = false;
    for (int i = 0; i < e->args.len; i++) {
        Expr *place = e->args.v[i];
        if (place->kind == E_RANGE && !place->a && !place->b && !rest) {
            rest = true;
            index = count - (e->args.len - i - 1);
            if (index < i)
                error(place->at, "too many fields in assignment");
            continue;
        }
        if (index >= count)
            error(place->at, "too many fields in assignment");
        assignee(cx, place, array ? rhs->base : rhs->args.v[index]);
        index++;
    }
    if (index != count)
        error(e->at, "missing fields in assignment");
}

static Type *binary(Check *cx, Expr *e) {
    const char *op = e->op;
    if (eq(op, "&&") || eq(op, "||")) {
        check(cx, e->a, TY(BOOL));
        check(cx, e->b, TY(BOOL));
        return TY(BOOL);
    }
    if (eq(op, "=") && (e->a->kind == E_TUPLE || e->a->kind == E_ARRAY ||
                        e->a->kind == E_STRUCT || e->a->kind == E_CALL)) {
        Expr *lhs = e->a;
        if (lhs->kind == E_STRUCT)
            lhs->item = constructor(cx, lhs->path, &lhs->type, true);
        assignee(cx, lhs, check(cx, e->b, lhs->type));
        return UNIT;
    }
    if (eq(op, "=") && e->a->kind == E_PATH && is(e->a->at, "_")) {
        check(cx, e->b, NULL);
        e->a = NULL;
        return UNIT;
    }
    e->a->mutable_place = assignment(op);
    Type *lhs = check(cx, e->a, NULL);
    if (eq(op, "=")) {
        check(cx, e->b, lhs);
        return UNIT;
    }
    if (lhs->kind == T_PTR && !lhs->mut)
        check(cx, e->b, lhs);
    bool shift = !strncmp(op, "<<", 2) || !strncmp(op, ">>", 2);
    bool cmp = eq(op, "==") || eq(op, "!=") || eq(op, "<") || eq(op, "<=") ||
               eq(op, ">") || eq(op, ">=");
    if (!number(lhs) && lhs != TY(BOOL) && lhs != TY(CHAR) &&
        lhs->kind != T_PTR && (lhs->kind != T_VAR || (cmp && get(&lang_items, "eq"))))
        return overloaded(cx, e, cmp);
    if (!shift)
        e->b->hint = lhs;
    Type *rhs = check(cx, e->b, NULL);
    if (shift && lhs->kind == T_VAR)
        unify(e->at, lhs, var(INTEGER));
    if (shift && rhs->kind == T_VAR)
        unify(e->at, rhs, var(INTEGER));
    if (!shift && rhs != TY(NEVER)) {
        if (!compatible(lhs, rhs) && get(&lang_items, "add"))
            return overloaded(cx, e, cmp);
        constrain(cx, e->at, lhs, rhs);
    } else if (shift && !integer(rhs) && get(&lang_items, "shl")) {
        return overloaded(cx, e, false);
    }
    lhs = prune(lhs);
    if (cmp && (number(lhs) || lhs == TY(BOOL) || lhs == TY(CHAR) || lhs->kind == T_PTR))
        return TY(BOOL);
    bool bit = op[0] == '&' || op[0] == '|' || op[0] == '^';
    if (!number(lhs) && !(bit && lhs == TY(BOOL)) && get(&lang_items, "add"))
        return overloaded(cx, e, cmp);
    if ((floating(lhs) && (bit || shift)) || (!number(lhs) && !(bit && lhs == TY(BOOL))) || (shift && !integer(rhs)))
        error(e->at, "unsupported operator '%s' for '%s'", op, type_name(lhs));
    return assignment(op) ? UNIT : lhs;
}

// Recognize literal aggregates that can be placed in static storage.
// After monomorphization also check for Drop and interior mutability.
static bool promotable(Expr *e) {
    switch (e->kind) {
    case E_LITERAL: return true;
    case E_PATH:
        return !e->local && e->item && (e->item->kind == CONST || e->item->kind == FN ||
               e->item->kind == VARIANT || e->item->kind == STRUCT);
    case E_CAST:
        return prune(e->type)->kind == T_FN && promotable(e->a);
    case E_UNARY:
        return (eq(e->op, "-") || eq(e->op, "!") || eq(e->op, "&")) && promotable(e->a);
    case E_COERCE: case E_REPEAT:
        return promotable(e->a);
    case E_CALL: {
        Type *fn = prune(e->a->type);
        if (fn->kind != T_ITEM || (fn->def->kind != VARIANT && fn->def->kind != STRUCT))
            return false;
        for (int i = 0; i < e->args.len; i++)
            if (!promotable(e->args.v[i]))
                return false;
        return true;
    }
    case E_STRUCT: case E_TUPLE: case E_ARRAY:
        if (e->a)
            return false;
        for (int i = 0; i < e->args.len; i++) {
            Expr *arg = e->args.v[i];
            if (!promotable(e->kind == E_STRUCT ? arg->a : arg))
                return false;
        }
        return true;
    default: return false;
    }
}

static Type *unary(Check *cx, Expr *e, Type *want) {
    const char *op = e->op;
    if (op[0] == '&') {
        bool raw = !strncmp(op, "&raw", 4);
        Type *inner = want && is_ptr(want) ? prune(want)->base : NULL;
        if (inner && prune(inner)->kind == T_DYN && e->a->kind == E_CLOSURE && !e->a->type)
            e->a->type = closure_type(cx, e->a, callable(&cx->env, inner));
        if (inner && (prune(inner)->kind == T_SLICE || prune(inner)->kind == T_DYN))
            inner = NULL;
        e->a->mutable_place = strstr(op, "mut") != NULL;
        if (e->a->kind == E_UNARY && eq(e->a->op, "*"))
            e->a->a->expected_pointee = inner;
        e->a->hint = inner;
        if (want && is_ptr(want) && (e->a->kind == E_ARRAY || e->a->kind == E_REPEAT)) {
            Type *target = prune(want->base);
            if (target->kind == T_ARRAY || target->kind == T_SLICE)
                e->a->hint = target;
        }
        Type *base = check(cx, e->a, NULL);
        if (eq(op, "&") && promotable(e->a) &&
            !(e->a->kind == E_PATH && e->a->item->kind == CONST)) {
            Item *def = NEW(Item);
            def->name = "<promoted>";
            def->kind = CONST;
            def->scope = cx->env.scope;
            def->at = e->at;
            def->sig = NEW(Signature);
            def->sig->result = base;
            def->sig->body = e->a;
            e->instance = named_type(T_ITEM, def, cx->env.args);
        }
        return pointer(raw ? T_PTR : T_REF, base, strstr(op, "mut") != NULL);
    }
    if (eq(op, "*") && want)
        e->a->expected_pointee = want;
    Type *t = check(cx, e->a, NULL);
    if (eq(op, "*")) {
        if (is_ptr(t))
            return t->base;
        Expr *deref = dereference(cx, e->a, e->mutable_place);
        if (deref) {
            *e = *deref;
            return e->type;
        }
    }
    if (eq(op, "!") && (integer(t) || t == TY(BOOL)))
        return t;
    if (eq(op, "-") && number(t))
        return t;
    if (eq(op, "!") || eq(op, "-")) {
        const char *name = eq(op, "!") ? "not" : "neg";
        Item *trait = language_item(e->at, name);
        Item *fn = get(&trait->members->values, name);
        Types args = {0};
        PUSH(args, t);
        PUSH(e->args, e->a);
        e->kind = E_CALL;
        e->a = node(E_PATH, e->at);
        e->a->item = fn;
        e->a->type = named_type(T_ITEM, fn, args);
        return call(cx, e, want);
    }
    error(e->at, "unsupported unary '%s' on '%s'", op, type_name(t));
}

static Type *macro(Check *cx, Expr *e, Type *want) {
    Tok *at = LAST(e->path->parts).name;
    Tok *input = e->tokens;
    Tok *out = expand_macro(cx->env.scope, e->path, input);
    if (out) {
        if (!out->kind || is_item(out) || is(out, "let")) {
            *e = *parse_block(cx->env.scope, at, out);
            return check(cx, e, want);
        }
        Expr *expanded = parse_expr(cx->env.scope, &out);
        take(&out, ";");
        check_end(out);
        *e = *expanded;
        return check(cx, e, want);
    }
    if (is(at, "format_args") || is(at, "const_format_args") || is(at, "format_args_nl")) {
        *e = *format_args(cx, at, input);
        return check(cx, e, want);
    }
    if (is(at, "asm"))
        return check_asm(cx, e);
    if (is(at, "iter")) {
        Expr *factory = parse_one(cx->env.scope, input);
        if (factory->kind != E_CLOSURE || factory->args.len || factory->annotation)
            error(at, "expected a zero-argument closure in iter!");
        Expr *gen = node(E_GEN, at);
        gen->a = factory->a;
        gen->op = factory->op;
        factory->a = gen;
        *e = *factory;
        return check(cx, e, want);
    }
    if (is(at, "assert")) {
        e->kind = E_ASSERT;
        e->a = parse_expr(cx->env.scope, &input);
        check(cx, e->a, TY(BOOL));
        if (input->kind)
            expect(&input, ",");
        if (input->kind) {
            e->b = format_args(cx, at, input);
            check(cx, e->b, NULL);
        }
        return UNIT;
    }
    if (is(at, "panic") || is(at, "unreachable")) {
        e->kind = E_ABORT;
        if (input->kind && get(&lang_items, "format_arguments")) {
            e->a = format_args(cx, at, input);
            check(cx, e->a, NULL);
        } else if (input->kind && (input->kind != STRING || input[1].kind)) {
            error(at, "formatted panic requires core");
        }
        return TY(NEVER);
    }
    error(at, "unsupported expression macro '%s!'", at->text);
}

// In statement position a macro can introduce several bindings whose
// scope extends to the rest of the containing block.
static void statements(Check *cx, Expr *block, Exprs *out, Scope *outer) {
    for (int i = 0; i < block->args.len; i++) {
        Expr *stmt = block->args.v[i];
        if (stmt->kind == E_ITEM) {
            if (cx->env.scope == outer)
                cx->env.scope = new_scope(outer, NULL);
            int count = cx->env.scope->items.len;
            parse_items(cx->env.scope, stmt->tokens);
            if (cx->env.scope->items.len == count+1 && LAST(cx->env.scope->items)->kind == MACRO)
                stmt->item = LAST(cx->env.scope->items);
            index_impls();
            stmt->type = UNIT;
        }
    }
    for (int i = 0; i < block->args.len; i++) {
        Expr *stmt = block->args.v[i];
        if (stmt->kind == E_MACRO) {
            Tok *tokens = expand_macro(cx->env.scope, stmt->path, stmt->tokens);
            if (tokens) {
                Expr *expanded = parse_block(cx->env.scope, stmt->at, tokens);
                if (expanded->a) {
                    expanded->a->has_semi = stmt->has_semi;
                    PUSH(expanded->args, expanded->a);
                }
                statements(cx, expanded, out, outer);
                continue;
            }
        }
        PUSH(*out, stmt);
    }
}

static Type *check_block(Check *cx, Expr *e, Type *want) {
    Scope *outer = cx->env.scope;
    int begin = cx->visible.len;
    bool diverges = false;
    Exprs stmts = {0};
    statements(cx, e, &stmts, outer);
    while (e->a && e->a->kind == E_MACRO && e->a->with_block) {
        Expr *tail = e->a;
        Tok *tokens = expand_macro(cx->env.scope, tail->path, tail->tokens);
        if (!tokens)
            break;
        Expr *expanded = parse_block(cx->env.scope, tail->at, tokens);
        statements(cx, expanded, &stmts, outer);
        e->a = expanded->a;
    }
    // In statement position a trailing macro may expand to nothing.
    // The preceding expansion then supplies the block's value.
    if (!e->a && stmts.len && !LAST(stmts)->has_semi && LAST(stmts)->kind != E_ITEM)
        e->a = stmts.v[--stmts.len];
    e->args = stmts;
    for (int i = 0; i < e->args.len; i++) {
        Expr *stmt = e->args.v[i];
        if (stmt->kind == E_ITEM && stmt->item) {
            stmt->item->macro_owner = cx->sig;
            stmt->item->visible_at_definition = cx->visible.len;
        }
        if (stmt->kind != E_ITEM && check(cx, stmt, NULL) == TY(NEVER))
            diverges = true;
    }
    Type *result = e->a ? check(cx, e->a, want) : diverges ? TY(NEVER) : UNIT;
    cx->env.scope = outer;
    cx->visible.len = begin;
    return result;
}

static Expr *trait_call(Tok *at, const char *name, Type *self, Expr *arg);

// A borrow of a projected place extends the lifetime of its base. Index
// and Deref calls introduced while checking a place borrow their receiver.
static Expr *extend_place(Expr *e) {
    while (e->kind == E_FIELD || e->kind == E_INDEX ||
           (e->kind == E_UNARY && *e->op == '*')) {
        e = e->a;
        if (e->kind == E_CALL && e->op && eq(e->op, "projection"))
            e = e->args.v[0]->a;
    }
    e->extend = true;
    return e;
}

// Follow only the subexpressions that propagate a let initializer's
// borrow. Ordinary function calls end this search.
static void extend_borrowed_temporary(Expr *e) {
    if (!e)
        return;
    switch (e->kind) {
    case E_UNARY:
        if (*e->op == '&')
            extend_borrowed_temporary(extend_place(e->a));
        break;
    case E_IF:
        extend_borrowed_temporary(e->b);
        extend_borrowed_temporary(e->c);
        break;
    case E_MATCH:
        for (int i = 0; i < e->args.len; i++)
            extend_borrowed_temporary(e->args.v[i]->b);
        break;
    case E_FORMAT:
        e->extend = true;
        break;
    case E_BLOCK: case E_CAST: case E_COERCE:
        extend_borrowed_temporary(e->a);
        break;
    case E_CALL:
        if (!e->a || !e->a->item ||
            (e->a->item->kind != STRUCT && e->a->item->kind != VARIANT))
            break;
        // fall through
    case E_STRUCT: case E_TUPLE: case E_ARRAY:
        for (int i = 0; i < e->args.len; i++) {
            Expr *arg = e->args.v[i];
            extend_borrowed_temporary(e->kind == E_STRUCT ? arg->a : arg);
        }
        break;
    default: break;
    }
}

static bool function_value(Type *t) {
    return t->kind == T_ITEM || t->kind == T_CLOSURE;
}

// If a later expression needs a wider type, coerce the previous
// expressions to it as well. This is shared by branches and array literals.
static Type *common_type(Check *cx, Tok *at, Type *first, Type *next) {
    if (next == TY(NEVER) || same(first, next))
        return first;
    if (function_value(first) && (function_value(next) || next->kind == T_FN))
        return callable(&cx->env, first);
    if (first->kind == T_ADT && first->def == next->def && pointee(first) && wide(pointee(next)))
        return next;
    if (first->kind == T_REF && next->kind == T_REF && !first->mut &&
        !compatible(first, next) && !wide(next->base)) {
        Expr arg = {.type=next, .at=at};
        if (compatible(deref_coerce(cx, &arg, first), first))
            return first;
    }
    if (is_ptr(next) && !next->mut && (!is_ptr(first) || !wide(first->base) || wide(next->base)) &&
        !compatible(first, next->base))
        return next;
    return first;
}

static Type *control(Check *cx, Expr *e, Type *want) {
    int begin = cx->visible.len;
    Type *result = want ? want : var(ANY_TYPE);
    if (e->kind == E_IF) {
        if (!e->c)
            result = UNIT;
        check(cx, e->a, TY(BOOL));
        bool infer_result = result->kind == T_VAR;
        Type *yes = check(cx, e->b, infer_result ? NULL : result);
        cx->visible.len = begin;
        if (infer_result && (pointee(yes) || function_value(yes))) {
            Type *no = check(cx, e->c, NULL);
            result = common_type(cx, e->at, yes, no);
            check(cx, e->b, result);
            check(cx, e->c, result);
            return result;
        }
        if (infer_result && yes != TY(NEVER))
            unify(e->b->at, result, yes);
        Type *no = e->c ? check(cx, e->c, result) : UNIT;
        return yes == TY(NEVER) && no == TY(NEVER) ? TY(NEVER) : result;
    }
    if (e->kind == E_MATCH) {
        Type *scrutinee = check(cx, e->a, NULL);
        bool infer = result->kind == T_VAR;
        Type *common = infer ? NULL : result;
        bool diverges = true;
        for (int i = 0; i < e->args.len; i++) {
            Expr *arm = e->args.v[i];
            bind_pattern(cx, arm->pat, scrutinee);
            if (arm->a)
                check(cx, arm->a, TY(BOOL));
            if (infer && common && (pointee(common) || function_value(common))) {
                Type *next = common_type(cx, e->at, common, check(cx, arm->b, NULL));
                if (next != common) {
                    common = next;
                    for (int j = 0; j < i; j++) {
                        Expr *prev = e->args.v[j];
                        prev->type = check(cx, prev->b, common);
                    }
                }
            }
            arm->type = check(cx, arm->b, common);
            if (!common && arm->type != TY(NEVER))
                common = arm->type;
            if (arm->type != TY(NEVER))
                diverges = false;
            cx->visible.len = begin;
        }
        return diverges ? TY(NEVER) : common;
    }
    if (e->kind == E_FOR) {
        Type *source = check(cx, e->a, NULL);
        e->a = trait_call(e->at, "into_iter", source, e->a);
        Type *iter = check(cx, e->a, NULL);
        Types args = {0};
        PUSH(args, iter);
        Item *next = language_item(e->at, "next");
        e->instance = named_type(T_ITEM, next, args);
        Type *option = normalize(&cx->env, subst(signature(next)->result, args));
        bind_pattern(cx, e->pat, option->args.v[0]);
        result = UNIT;
    }
    if (e->kind == E_WHILE) {
        check(cx, e->a, TY(BOOL));
        result = UNIT;
    }
    Loop loop = {.outer = cx->loops, .expr = e, .result = result};
    cx->loops = &loop;
    check(cx, e->b, UNIT);
    cx->loops = loop.outer;
    cx->visible.len = begin;
    return e->kind == E_LOOP && !loop.breaks ? TY(NEVER) : result;
}

static Expr *trait_call(Tok *at, const char *name, Type *self, Expr *arg) {
    Item *method = language_item(at, name);
    Expr *call = node(E_CALL, at);
    call->a = node(E_PATH, at);
    call->a->item = method;
    Types args = {0};
    PUSH(args, self);
    call->a->type = named_type(T_ITEM, method, args);
    PUSH(call->args, arg);
    return call;
}

static Type *try_expr(Check *cx, Expr *e) {
    Type *operand = check(cx, e->a, NULL);
    e->a = trait_call(e->at, "branch", operand, e->a);
    Type *flow = check(cx, e->a, NULL);
    if (flow->kind != T_ADT || flow->args.len != 2)
        error(e->at, "expected ControlFlow from Try::branch");
    e->target = cx->try_block;
    Type *ret = e->target ? e->target->type : cx->returns;
    Types params = {0};
    if (e->target) {
        Item *into = language_item(e->at, "into_try_type");
        PUSH(params, flow->args.v[0]);
        PUSH(params, e->target->hint);
        Type *output = subst(signature(into)->result, params);
        constrain(cx, e->at, ret, normalize(&cx->env, output));
        e->instance = named_type(T_ITEM, into, params);
        return flow->args.v[1];
    }
    PUSH(params, ret);
    PUSH(params, flow->args.v[0]);
    e->instance = named_type(T_ITEM, language_item(e->at, "from_residual"), params);
    Env *method = &signature(e->instance->def)->env;
    infer_bound(cx, e->at, ret, subst(method->trait, params), 0);
    return flow->args.v[1];
}

static bool visible_field(Scope *scope, Type *t, int idx) {
    if (t->kind == T_TUPLE)
        return true;
    Field field = t->def->fields.v[idx];
    if (field.is_pub)
        return !field.restricted || scope->crate == t->def->scope->crate;
    Scope *owner = t->def->scope;
    while (owner->parent && (!owner->owner || owner->owner->kind != MOD))
        owner = owner->parent;
    for (; scope; scope = scope->parent)
        if (scope == owner)
            return true;
    return false;
}

static Type *infer(Check *cx, Expr *e, Type *want) {
    Tok *at = e->at;
    switch (e->kind) {
    case E_OFFSET:
        e->instance = lower_type(&cx->env, e->annotation);
        return TY(USIZE);
    case E_ASCRIBE:
        check(cx, e->a, lower_type(&cx->env, e->annotation));
        *e = *e->a;
        return e->type;
    case E_PATH: return value_path(cx, e);
    case E_LITERAL: return literal(at);
    case E_BLOCK: case E_FORMAT: return check_block(cx, e, want);
    case E_BINARY: return binary(cx, e);
    case E_UNARY: return unary(cx, e, want);
    case E_MACRO: return macro(cx, e, want);
    case E_TRY: return try_expr(cx, e);
    case E_CONST: {
        Item *def = e->item = NEW(Item);
        def->name = "<inline const>";
        def->kind = CONST;
        def->at = at;
        def->scope = cx->env.scope;
        Signature *sig = def->sig = NEW(Signature);
        sig->env = cx->env;
        sig->body = e->a;
        Check inner = {.sig = sig, .env = cx->env};
        sig->result = check(&inner, e->a, want);
        e->instance = named_type(T_ITEM, def, cx->env.args);
        e->kind = E_PATH;
        return sig->result;
    }
    case E_LABEL: {
        Type *result = want ? want : var(ANY_TYPE);
        Loop l = {.outer=cx->loops, .expr=e, .result=result};
        cx->loops = &l;
        Type *end = check(cx, e->a, result);
        cx->loops = l.outer;
        return end == TY(NEVER) && !l.breaks ? TY(NEVER) : result;
    }
    case E_TRY_BLOCK: {
        if (!want)
            want = var(ANY_TYPE);
        Expr *outer = cx->try_block;
        cx->try_block = e;
        e->type = want;
        e->hint = var(ANY_TYPE);
        check(cx, e->a, e->hint);
        e->a = trait_call(at, "from_output", want, e->a);
        check(cx, e->a, want);
        cx->try_block = outer;
        return want;
    }
    case E_GEN: {
        // The standard FromFn adapter supplies the Iterator implementation.
        Expr *gen = NEW(Expr);
        *gen = *e;
        gen->type = closure_type(cx, gen, NULL);
        gen->kind = E_CLOSURE;
        Crate *core = get(&crates, "core");
        Item *iter = core ? lookup(core->root->members, "iter", NS_TYPE) : NULL;
        Item *from = iter ? lookup(iter->members, "from_fn", NS_VALUE) : NULL;
        if (!from)
            error(at, "gen blocks require core::iter::from_fn");
        Types args = {0};
        PUSH(args, gen->item->sig->result->args.v[0]);
        PUSH(args, gen->type);
        *e = (Expr){.kind=E_CALL, .at=at, .a=node(E_PATH, at)};
        e->a->item = from;
        e->a->type = named_type(T_ITEM, from, args);
        PUSH(e->args, gen);
        return call(cx, e, want);
    }
    case E_YEET: {
        e->target = cx->try_block;
        Type *ret = e->target ? e->target->type : cx->returns;
        e->kind = e->target ? E_BREAK : E_RETURN;
        Expr *arg = e->a ? e->a : node(E_TUPLE, at);
        e->a = trait_call(at, "from_yeet", ret, arg);
        PUSH(e->a->a->type->args, var(ANY_TYPE));
        check(cx, e->a, ret);
        return TY(NEVER);
    }
    case E_YIELD: {
        if (!cx->sig->generator)
            error(at, "yield outside a gen block");
        Type *item = cx->sig->result->args.v[0];
        if (e->a)
            check(cx, e->a, item);
        else
            unify(at, item, UNIT);
        return UNIT;
    }
    case E_CLOSURE: {
        Type *hint = cx->sig->hidden.len && want == cx->sig->hidden.v[0] && cx->sig->result->kind == T_OPAQUE ? cx->sig->result : want;
        return closure_type(cx, e, hint ? callable(&cx->env, hint) : NULL);
    }
    case E_METHOD: case E_CALL: return call(cx, e, want);
    case E_STRUCT: return structure(cx, e, want);
    case E_CAST: {
        Type *from = check(cx, e->a, NULL);
        Type *to = lower_type(&cx->env, e->annotation);
        if (to->kind == T_VAR && (want || e->hint))
            to = prune(want ? want : e->hint);
        if (to->kind == T_REF) {
            check(cx, e->a, to);
            *e = *e->a;
            return to;
        }
        if (to->kind == T_FN && from->kind == T_FN)
            unify(at, to, from);
        if (to->kind == T_FN && function_value(from)) {
            if (from->kind == T_CLOSURE && from->def->sig->captures.len)
                error(at, "capturing closure cannot be a function pointer");
            unify(at, to, normalize(&cx->env, callable(&cx->env, from)));
        }
        if (want && compatible(want, to))
            unify(at, want, to);
        if (e->expected_pointee && to->kind == T_PTR && prune(to->base)->kind == T_VAR)
            unify(at, to->base, e->expected_pointee);
        if (want && is_ptr(want) && to->kind == T_PTR && prune(to->base)->kind == T_VAR)
            unify(at, to->base, prune(want)->base);
        if (from->kind == T_REF && to->kind == T_PTR && has_vars(to->base) &&
            compatible(to->base, from->base))
            unify(at, to->base, from->base);
        if (from->kind == T_PTR && to->kind == T_PTR && has_vars(to->base)) {
            Check *root = cx;
            while (root->outer)
                root = root->outer;
            PUSH(root->casts, ((Constraint){at, to->base, from->base}));
        }
        return to;
    }
    case E_LET: {
        Type *type = e->annotation ? lower_type(&cx->env, e->annotation) : var(ANY_TYPE);
        if (e->a) {
            Check *root = cx;
            while (root->outer)
                root = root->outer;
            int first = root->pending.len;
            check(cx, e->a, type);
            extend_borrowed_temporary(e->a);
            if (prune(type)->kind == T_VAR && e->pat->kind == P_SLICE) {
                bool rest = false;
                for (int i = 0; i < e->pat->parts.len; i++)
                    rest |= rest_pattern(e->pat->parts.v[i]);
                if (!rest)
                    unify(at, type, array_type(var(ANY_TYPE), constant(e->pat->parts.len)));
            }
            // Branches may constrain each other after a call has been
            // checked. Propagate those bounds before subsequent uses.
            for (int i = first; i < root->pending.len && has_vars(type); i++) {
                Bound b = root->pending.v[i];
                infer_bound(cx, b.at, b.subject, b.trait, 1);
            }
        }
        if (e->b)
            check(cx, e->b, TY(NEVER));
        bind_pattern(cx, e->pat, type);
        return want == TY(BOOL) ? TY(BOOL) : UNIT;
    }
    case E_TUPLE: {
        Types fields = {0};
        for (int i = 0; i < e->args.len; i++) {
            Type *t = want && want->kind == T_TUPLE && i < want->args.len ? want->args.v[i] : NULL;
            PUSH(fields, check(cx, e->args.v[i], t));
        }
        return tuple_type(fields);
    }
    case E_ARRAY: case E_REPEAT: {
        Type *context = want ? want : e->hint;
        Type *elem = context && (context->kind == T_ARRAY || context->kind == T_SLICE) ? context->base : var(ANY_TYPE);
        if (e->kind == E_REPEAT) {
            check(cx, e->a, elem);
            if (e->b->kind == E_PATH && e->b->path->parts.len == 1) {
                Type *param = type_parameter(&cx->env, e->b->path->parts.v[0].name->text);
                if (param && param->kind == T_PARAM && param->base == TY(USIZE))
                    return array_type(elem, param);
            }
            U128 n = eval_scalar(&cx->env, e->b, TY(USIZE));
            return array_type(elem, constant(n));
        }
        bool infer = prune(elem)->kind == T_VAR;
        Type *common = elem;
        for (int i = 0; i < e->args.len; i++) {
            Expr *arg = e->args.v[i];
            if (infer && (is_ptr(common) || function_value(common))) {
                Type *next = common_type(cx, e->at, common, check(cx, arg, NULL));
                if (next != common) {
                    common = next;
                    for (int j = 0; j < i; j++)
                        check(cx, e->args.v[j], common);
                }
            }
            if (infer && common == elem) {
                Type *actual = check(cx, arg, NULL);
                if (actual != TY(NEVER))
                    common = actual;
            } else {
                check(cx, arg, common);
            }
        }
        unify(at, elem, common);
        return array_type(elem, constant(e->args.len));
    }
    case E_FIELD: {
        e->a->mutable_place = e->mutable_place;
        Type *t = check(cx, e->a, NULL);
        for (int n = 0; n < 32; n++) {
            if (t->kind == T_VAR) {
                solve_bounds(cx);
                t = prune(t);
            }
            int idx = find_field(t, NULL, e->name);
            if (idx >= 0 && visible_field(cx->env.scope, t, idx)) {
                e->index = idx;
                return field_type(t, NULL, idx);
            }
            Expr *next = dereference(cx, e->a, e->mutable_place);
            if (!next)
                break;
            e->a = next;
            t = prune(next->type);
        }
        error(e->name, "no field '%s' on '%s'", e->name->text, type_name(t));
    }
    case E_RANGE: return range_expr(cx, e, want);
    case E_INDEX: {
        e->a->mutable_place = e->mutable_place;
        Type *t = deref(e->a, check(cx, e->a, NULL));
        return index_expr(cx, e, t);
    }
    case E_IF: case E_MATCH: case E_LOOP: case E_WHILE: case E_FOR:
        return control(cx, e, want);
    case E_BREAK: case E_CONTINUE: {
        Loop *l = cx->loops;
        if (e->name)
            while (l && (!l->expr->name || !eq(l->expr->name->text, e->name->text)))
                l = l->outer;
        if (!l || (l->expr->kind == E_LABEL && (!e->name || e->kind == E_CONTINUE)))
            error(at, "unresolved loop target");
        e->target = l->expr;
        if (e->kind == E_BREAK) {
            l->breaks = true;
            if (e->a)
                check(cx, e->a, l->result);
            else
                unify(at, l->result, UNIT);
        }
        return TY(NEVER);
    }
    case E_RETURN:
        if (e->a)
            check(cx, e->a, cx->returns);
        else
            unify(at, normalize(&cx->env, cx->returns), UNIT);
        return TY(NEVER);
    default:
        error(at, "unsupported expression '%s'", at->text);
    }
}

Type *check(Check *cx, Expr *e, Type *want) {
    want = normalize(&cx->env, want);
    Type *t = e->type = normalize(&cx->env, e->type ? e->type : infer(cx, e, want));
    if (want && t != TY(NEVER)) {
        want = normalize(&cx->env, want);
        if (want->kind == T_FN && function_value(t)) {
            if (t->kind == T_CLOSURE && t->def->sig->captures.len)
                error(e->at, "capturing closure cannot be a function pointer");
            unify(e->at, want, normalize(&cx->env, callable(&cx->env, t)));
            Expr *inner = NEW(Expr);
            *inner = *e;
            *e = (Expr){.kind = E_COERCE, .a = inner, .at = inner->at, .type = want};
        } else if (t->kind == T_ADT && want->def == t->def && pointee(t) &&
                   wide(pointee(want)) &&
                   !compatible(t, want)) {
            infer_unsize(cx, e->at, pointee(t), pointee(want));
            for (int i = 1; i < t->args.len; i++)
                unify(e->at, t->args.v[i], want->args.v[i]);
            Expr *inner = NEW(Expr);
            *inner = *e;
            *e = (Expr){.kind = E_COERCE, .a = inner, .at = inner->at, .type = want};
        } else if (is_ptr(t) && is_ptr(want) && (t->mut || !want->mut) &&
            (t->kind == want->kind || want->kind == T_PTR)) {
            t = deref_coerce(cx, e, want);
            Type *a = prune(t->base), *b = prune(want->base);
            if (!compatible(a, b) && wide(b))
                infer_unsize(cx, e->at, a, b);
            else
                constrain(cx, e->at, b, a);
            if (!same(t, want)) {
                Expr *inner = NEW(Expr);
                *inner = *e;
                *e = (Expr){.kind = E_COERCE, .a = inner, .at = inner->at, .type = want};
            }
        } else {
            constrain(cx, e->at, want, t);
        }
    }
    return prune(e->type);
}

Expr *check_body(Item *item) {
    Signature *sig = signature(item);
    if (sig->body)
        return sig->body;
    if (!item->body)
        error(item->at, "missing body for '%s'", item->name);
    Arena *saved = arena;
    arena = &permanent;
    sig->checking = true;
    Type *result = sig->result;
    if (sig->hidden.len)
        result = normalize(&sig->env, result);
    Check cx = {.env = sig->env, .sig = sig, .returns = result};
    for (int i = 0; i < sig->patterns.len; i++)
        bind_pattern(&cx, sig->patterns.v[i], sig->inputs.v[i]);
    Expr *body = item->kind == FN ? parse_block(cx.env.scope, item->at, item->body)
                                  : parse_one(cx.env.scope, item->body);
    check(&cx, body, result);
    // The bounds of a return-position impl Trait can determine type
    // arguments of its hidden type, e.g. None as impl IntoIterator<Item=T>.
    for (int i = 0; sig->hidden.len && i < sig->env.bounds.len; i++) {
        Bound b = sig->env.bounds.v[i];
        if (b.subject->kind == T_OPAQUE && b.subject->def == item)
            infer_bound(&cx, b.at, sig->hidden.v[b.subject->value], b.trait, 0);
    }
    for (int i = 0; sig->hidden.len && i < sig->env.equalities.len; i++) {
        Equality eqn = sig->env.equalities.v[i];
        Type *subject = eqn.lhs->base;
        if (subject->kind != T_OPAQUE || subject->def != item)
            continue;
        Type *actual = named_type(T_PROJ, eqn.lhs->def, eqn.lhs->args);
        actual->base = sig->hidden.v[subject->value];
        Type *a = normalize(&cx.env, actual);
        Type *b = normalize(&cx.env, eqn.rhs);
        if (compatible(a, b))
            unify(item->at, a, b);
    }
    solve_bounds(&cx);
    // A raw pointer cast can change the pointee. Default an inferred
    // pointee to the original type only after checking uses of the cast.
    for (int i = 0; i < cx.casts.len; i++) {
        Constraint c = cx.casts.v[i];
        if (has_vars(c.lhs) && compatible(c.lhs, c.rhs))
            unify(c.at, c.lhs, c.rhs);
    }
    for (int i = 0; i < sig->constraints.len; i++) {
        Constraint c = sig->constraints.v[i];
        unify(c.at, normalize(&cx.env, c.lhs), normalize(&cx.env, c.rhs));
    }
    sig->body = body;
    sig->checking = false;
    arena = saved;
    return body;
}
