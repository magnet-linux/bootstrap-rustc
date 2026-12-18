#include "parse.h"

void check_end(Tok *t) {
    if (t->kind)
        error(t, "unexpected token '%s'", t->text);
}

Tok *copy_range(Tok *start, Tok *end) {
    assert(end >= start);
    size_t count = end - start;
    Tok *v = ARRAY(Tok, count + 1);
    memcpy(v, start, sizeof(Tok) * count);
    v[count] = *end;
    v[count].kind = END;
    v[count].text = "<end>";
    return v;
}

void visibility(Tok **p) {
    if (take(p, "pub") && is(*p, "(")) {
        Tok *inner = (*p)->inner;
        if (is(inner, "crate") || is(inner, "self") || is(inner, "super") || is(inner, "in"))
            (*p)++;
    }
}

void skip_lifetime(Tok **p) {
    if ((*p)->kind == LIFETIME)
        (*p)++;
}

const char *parse_abi(Tok **p) {
    if (!take(p, "extern"))
        return NULL;
    if ((*p)->kind == STRING)
        return unquote((*p)++, NULL);
    return "C";
}

static Syntax *syntax(SyntaxKind k, Tok *at) {
    Syntax *s = NEW(Syntax);
    s->kind = k;
    s->at = at;
    return s;
}

static Syntax *const_arg(Tok **p) {
    Tok *start = *p;
    Syntax *s = syntax(S_CONST, start);
    if (take(p, "{")) {
        s->tokens = start->inner;
    } else {
        take(p, "-");
        if (!(*p)->kind)
            error(*p, "expected constant argument");
        (*p)++;
        s->tokens = copy_range(start, *p);
    }
    return s;
}

static bool starts_const(Tok *t) {
    if (t->kind == FRAGMENT)
        return eq(t->text, "expr") || eq(t->text, "expr_2021") || eq(t->text, "literal");
    return t->kind == NUMBER || t->kind == CHARACTER || is(t, "{") ||
           is(t, "-") || is(t, "true") || is(t, "false");
}

void generic_args(Tok **p, Segment *seg) {
    expect(p, "<");
    while (!take(p, ">")) {
        Tok *t = *p;
        if (t->kind == LIFETIME) {
            (*p)++;
        } else if (name_token(t) && (is(t+1, "=") || (is(t+1, ":") && !is(t+1, "::")))) {
            Binding binding = {.name = t};
            (*p)++;
            if (take(p, "="))
                binding.type = starts_const(*p) ? const_arg(p) : parse_type(p);
            else {
                expect(p, ":");
                binding.bounds = parse_bounds(p);
            }
            PUSH(seg->bindings, binding);
        } else {
            Syntax *arg = starts_const(t) ? const_arg(p) : parse_type(p);
            if (arg->kind == S_PATH && arg->path->parts.len == 1 && take(p, ":")) {
                Segment assoc = arg->path->parts.v[0];
                if (assoc.args.len)
                    error(t, "unsupported associated type bound with type parameters");
                Binding binding = {.name = assoc.name, .bounds = parse_bounds(p)};
                PUSH(seg->bindings, binding);
            } else {
                PUSH(seg->args, arg);
            }
        }
        if (!is(*p, ">"))
            expect(p, ",");
    }
}

static void type_list(Syntax *s, Tok *t, bool fn) {
    while (t->kind) {
        if (fn && take(&t, "...")) {
            s->variadic = true;
            check_end(t);
            break;
        }
        if (fn && name_token(t) && is(t+1, ":") && !is(t+1, "::"))
            t += 2;
        Syntax *a = parse_type(&t);
        PUSH(s->args, a);
        if (t->kind)
            expect(&t, ",");
    }
}

static void fn_args(Tok **p, Segment *seg) {
    Tok *at = expect(p, "(");
    Syntax *tuple = syntax(S_TUPLE, at);
    type_list(tuple, at->inner, false);
    PUSH(seg->args, tuple);
    Tok *name = NEW(Tok);
    *name = *at;
    name->text = "Output";
    name->kind = IDENT;
    Binding b = {.name = name};
    b.type = take(p, "->") ? parse_cast_type(p) : syntax(S_TUPLE, at);
    PUSH(seg->bindings, b);
}

Path *parse_path(Tok **p, bool type) {
    Path *path = NEW(Path);
    path->at = *p;
    if (take(p, "<")) {
        path->base = parse_type(p);
        if (take(p, "as"))
            path->trait = parse_type(p);
        expect(p, ">");
        expect(p, "::");
    } else if ((*p)->kind == FRAGMENT &&
               (eq((*p)->text, "path") || eq((*p)->text, "ty"))) {
        Tok *tokens = (*p)++->inner;
        path = parse_path(&tokens, true);
        check_end(tokens);
        if (!take(p, "::"))
            return path;
    } else {
        path->absolute = take(p, "::");
    }
    for (;;) {
        Segment seg = {0};
        seg.name = (*p)->kind == CRATE_ROOT ? (*p)++ : ident(p);
        bool turbo = is(*p, "::") && is(*p+2, "<");
        if (turbo)
            *p += 2;
        if ((type || turbo) && is(*p, "<") && !is(*p, "<="))
            generic_args(p, &seg);
        else if (type && is(*p, "("))
            fn_args(p, &seg);
        PUSH(path->parts, seg);
        if (!take(p, "::"))
            return path;
    }
}

static void binder(Tok **p) {
    if (!take(p, "for"))
        return;
    expect(p, "<");
    while (!take(p, ">")) {
        if ((*p)->kind != LIFETIME)
            error(*p, "unsupported non-lifetime binder");
        (*p)++;
        if (take(p, ":"))
            parse_bounds(p);
        if (!is(*p, ">"))
            expect(p, ",");
    }
}

static bool bound_start(Tok *t) {
    return t->kind == LIFETIME || (name_token(t) && !is(t, "where") && !is(t, "as")) ||
           is(t, "?") || is(t, "(") || is(t, "::") || is(t, "[") || is(t, "~") ||
           t->kind == FRAGMENT || t->kind == CRATE_ROOT;
}

Syntaxes parse_bounds(Tok **p) {
    Syntaxes bounds = {0};
    while (bound_start(*p)) {
        Tok *at = *p;
        if (at->kind == LIFETIME) {
            (*p)++;
        } else if (take(p, "(")) {
            Tok *t = at->inner;
            Syntaxes parens = parse_bounds(&t);
            check_end(t);
            for (int i = 0; i < parens.len; i++)
                PUSH(bounds, parens.v[i]);
        } else if (take(p, "use")) {
            Segment seg = {0};
            generic_args(p, &seg);
        } else {
            binder(p);
            if (is(*p, "[") && is((*p)->inner, "const"))
                (*p)++;
            if (take(p, "~"))
                expect(p, "const");
            take(p, "const");
            bool optional = take(p, "?");
            binder(p);
            Syntax *s = parse_cast_type(p);
            s->optional = optional;
            PUSH(bounds, s);
        }
        if (!take(p, "+"))
            break;
    }
    return bounds;
}

static Syntax *type_atom(Tok **p) {
    Tok *at = *p;
    if (at->kind == FRAGMENT && eq(at->text, "ty")) {
        (*p)++;
        Tok *inner = at->inner;
        Syntax *s = parse_type(&inner);
        check_end(inner);
        if (!take(p, "::"))
            return s;
        Syntax *assoc = syntax(S_PATH, at);
        assoc->path = parse_path(p, true);
        assoc->path->base = s;
        return assoc;
    }
    if (take(p, "_"))
        return syntax(S_INFER, at);
    if (take(p, "!"))
        return syntax(S_NEVER, at);
    if (take(p, "&") || take(p, "*")) {
        Syntax *s = syntax(is(at, "&") ? S_REF : S_PTR, at);
        if (s->kind == S_REF)
            skip_lifetime(p);
        s->mut = take(p, "mut");
        if (s->kind == S_PTR && !s->mut)
            expect(p, "const");
        s->inner = parse_cast_type(p);
        return s;
    }
    if (take(p, "[")) {
        Tok *t = at->inner;
        Syntax *s = syntax(S_SLICE, at);
        s->inner = parse_type(&t);
        if (take(&t, ";")) {
            s->kind = S_ARRAY;
            s->tokens = t;
            if (!t->kind)
                error(t, "missing array length");
        } else {
            check_end(t);
        }
        return s;
    }
    if (take(p, "(")) {
        Syntax *s = syntax(S_TUPLE, at);
        type_list(s, at->inner, false);
        if (s->args.len == 1 && !is(end_of(at->inner)-1, ","))
            return s->args.v[0];
        return s;
    }
    if (take(p, "impl") || take(p, "dyn")) {
        Syntax *s = syntax(is(at, "impl") ? S_IMPL : S_DYN, at);
        s->args = parse_bounds(p);
        return s;
    }
    binder(p);
    take(p, "unsafe");
    const char *abi = parse_abi(p);
    if (take(p, "fn")) {
        Syntax *s = syntax(S_FN, at);
        s->abi = abi;
        type_list(s, expect(p, "(")->inner, true);
        s->inner = take(p, "->") ? parse_cast_type(p) : syntax(S_TUPLE, at);
        return s;
    }
    if (abi)
        error(at, "expected function type");
    Syntax *s = syntax(S_PATH, at);
    s->path = parse_path(p, true);
    if (is(*p, "!") && (*p)[1].kind == GROUP) {
        (*p)++;
        s->kind = S_MACRO;
        s->tokens = group(p)->inner;
    }
    return s;
}

Syntax *parse_cast_type(Tok **p) {
    return type_atom(p);
}

Syntax *parse_type(Tok **p) {
    Syntax *s = type_atom(p);
    if (s->kind == S_PATH && take(p, "+")) {
        Syntax *dyn = syntax(S_DYN, s->at);
        PUSH(dyn->args, s);
        Syntaxes more = parse_bounds(p);
        for (int i = 0; i < more.len; i++)
            PUSH(dyn->args, more.v[i]);
        return dyn;
    }
    return s;
}

void generics(Tok **p, Item *item) {
    if (!is(*p, "<"))
        return;
    // An impl target can itself be a qualified type.
    if (item->kind == IMPL && (*p)[1].kind != LIFETIME &&
        !is(*p+1, "const") && !is(*p+1, "#") && !is(*p+1, ">") &&
        !(name_token(*p+1) && (is(*p+2, ",") || is(*p+2, ">") ||
          (is(*p+2, ":") && !is(*p+2, "::")))))
        return;
    (*p)++;
    while (!take(p, ">")) {
        attributes(item->scope->crate, p, NULL, false);
        if ((*p)->kind == LIFETIME) {
            (*p)++;
            if (take(p, ":"))
                parse_bounds(p);
        } else {
            Param param = {0};
            bool constant = take(p, "const");
            param.name = ident(p);
            if (constant) {
                expect(p, ":");
                param.type = parse_type(p);
            } else if (take(p, ":")) {
                param.bounds = parse_bounds(p);
            }
            if (take(p, "="))
                param.fallback = constant ? const_arg(p) : parse_type(p);
            PUSH(item->params, param);
        }
        if (!is(*p, ">"))
            expect(p, ",");
    }
}

void where_clause(Tok **p, Item *item) {
    if (!take(p, "where"))
        return;
    while ((*p)->kind && !is(*p, "{") && !is(*p, ";") && !is(*p, "=")) {
        binder(p);
        Predicate pred = {0};
        if ((*p)->kind == LIFETIME)
            (*p)++;
        else
            pred.subject = parse_type(p);
        expect(p, ":");
        pred.bounds = parse_bounds(p);
        if (pred.subject)
            PUSH(item->predicates, pred);
        if (!take(p, ","))
            break;
    }
}
