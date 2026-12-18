#include "ast.h"

// Parsing a nonterminal in a matcher can reject that rule. It must not
// install declarations, expand macros or change the state of other rules.
static Tok *parse_fragment(const char *kind, Tok *t) {
    if (eq(kind, "ty"))
        parse_type(&t);
    else if (eq(kind, "path"))
        parse_path(&t, true);
    else if (eq(kind, "expr") || eq(kind, "expr_2021"))
        parse_expr(NULL, &t);
    else if (eq(kind, "pat") || eq(kind, "pat_param"))
        parse_pattern(NULL, &t, eq(kind, "pat"));
    else if (eq(kind, "stmt"))
        parse_statement(NULL, &t);
    else if (eq(kind, "item"))
        t = item_end(t);
    else if (eq(kind, "meta")) {
        ident(&t);
        while (take(&t, "::"))
            ident(&t);
        if (!is(t, "=>") && take(&t, "="))
            parse_expr(NULL, &t);
        else if (t->kind == GROUP)
            t++;
    } else {
        fatal("unsupported macro fragment '%s'", kind);
    }
    return t;
}

static Tok *probe(const char *kind, Tok *t) {
    jmp_buf failure;
    parse_fail = &failure;
    if (setjmp(failure))
        return NULL;
    return parse_fragment(kind, t);
}

static int punct_len(Tok *t) {
    static const char *ops[] = {
        "...", "..=", "<<=", ">>=", "::", "->", "=>", "..", "&&", "||",
        "==", "!=", ">=", "<=", ">>", "<<", "+=", "-=", "*=", "/=", "%=",
        "&=", "|=", "^=", NULL
    };
    if (t->kind == PUNCT && t->joint)
        for (int i = 0; ops[i]; i++)
            if (is(t, ops[i]))
                return strlen(ops[i]);
    return 1;
}

Tok *fragment_end(const char *kind, Tok *t) {
    if (eq(kind, "vis")) {
        visibility(&t);
        return t;
    }
    if (!t->kind)
        return NULL;
    if (eq(kind, "tt"))
        return t + punct_len(t);
    if (t->kind == FRAGMENT && eq(t->text, kind) && strncmp(kind, "expr", 4))
        return t+1;
    if (eq(kind, "ident"))
        return name_token(t) && !is(t, "_") ? t+1 : NULL;
    if (eq(kind, "lifetime"))
        return t->kind == LIFETIME ? t+1 : NULL;
    if (eq(kind, "block"))
        return is(t, "{") ? t+1 : NULL;
    if (eq(kind, "literal")) {
        take(&t, "-");
        if (t->kind == NUMBER || t->kind == STRING || t->kind == CHARACTER ||
            is(t, "true") || is(t, "false"))
            return t+1;
        return NULL;
    }
    if (eq(kind, "expr_2021") && (is(t, "_") || is(t, "const")))
        return NULL;
    if (eq(kind, "item") && !is_item(t) && !is(t, "#") &&
        !item_macro(t))
        return NULL;
    Arena scratch = {0};
    Arena *saved = arena;
    arena = &scratch;
    Tok *end = probe(kind, t);
    parse_fail = NULL;
    arena = saved;
    release(&scratch);
    return end;
}

// A repetition owns one capture environment per iteration. Its variables
// in the parent point at the repetition, even when it matched zero times.
typedef struct Captures Captures;
typedef VEC(Captures *) Repetition;
typedef struct {
    const char *kind;
    Tok *start, *end;
    Repetition *rep;
} Capture;
struct Captures {
    Map vars;
    Captures *outer;
    int index, count;
};

static Capture *capture(Captures *c, const char *name) {
    Capture *v = get(&c->vars, name);
    if (v || !c->outer)
        return v;
    v = capture(c->outer, name);
    // One output repetition can zip several disjoint input repetitions.
    if (v && v->rep && c->count == v->rep->len)
        return get(&v->rep->v[c->index]->vars, name);
    return v;
}

static void register_rep(Captures *c, Repetition *rep, Tok *t) {
    for (; t->kind; t++) {
        if (t->kind == GROUP)
            register_rep(c, rep, t->inner);
        if (is(t, "$") && name_token(t+1) && is(t+2, ":")) {
            Capture *v = NEW(Capture);
            v->rep = rep;
            put(&c->vars, t[1].text, v);
        }
    }
}

static Tok *repeat_op(Tok **p, Tok **sep) {
    *sep = *p;
    if (!is(*p, "*") && !is(*p, "+") && !is(*p, "?")) {
        if (!(*p)->kind)
            error(*p, "expected macro repetition operator");
        *p += punct_len(*p);
    }
    Tok *op = *p;
    if (!take(p, "*") && !take(p, "+") && !take(p, "?"))
        error(op, "expected macro repetition operator");
    return op;
}

static Tok *match(Tok *pattern, Tok *input, Captures *c);

static Tok *match_rep(Tok **p, Tok *input, Captures *c) {
    Tok *body = (*p)++->inner;
    Tok *sep;
    Tok *op = repeat_op(p, &sep);
    Repetition *rep = NEW(Repetition);
    register_rep(c, rep, body);
    for (;;) {
        Tok *t = input;
        if (rep->len) {
            for (Tok *s = sep; s < op; s++, t++)
                if (!is(t, s->text))
                    goto done;
        }
        Captures *child = NEW(Captures);
        child->outer = c;
        child->index = rep->len;
        Tok *end = match(body, t, child);
        if (!end)
            break;
        if (end == t)
            error(body, "empty macro repetition");
        PUSH(*rep, child);
        input = end;
        if (is(op, "?"))
            break;
    }
done:
    for (int i = 0; i < rep->len; i++)
        rep->v[i]->count = rep->len;
    if (!rep->len && is(op, "+"))
        return NULL;
    return input;
}

static Tok *match(Tok *p, Tok *t, Captures *c) {
    while (p->kind) {
        if (is(p, "$") && p[1].kind && take(&p, "$")) {
            if (is(p, "(")) {
                t = match_rep(&p, t, c);
                if (!t)
                    return NULL;
                continue;
            }
            Tok *name = ident(&p);
            expect(&p, ":");
            const char *kind = ident(&p)->text;
            Tok *end = fragment_end(kind, t);
            if (!end)
                return NULL;
            Capture *v = NEW(Capture);
            v->kind = kind;
            v->start = t;
            v->end = end;
            put(&c->vars, name->text, v);
            t = end;
        } else {
            if (p->kind != t->kind || !eq(p->text, t->text))
                return NULL;
            if (p->kind == GROUP) {
                Tok *end = match(p->inner, t->inner, c);
                if (!end || end->kind)
                    return NULL;
            }
            p++;
            t++;
        }
    }
    return t;
}

static Repetition *repeated(Captures *c, Tok *t) {
    Repetition *rep = NULL;
    for (; t->kind; t++) {
        Repetition *other = NULL;
        if (t->kind == GROUP)
            other = repeated(c, t->inner);
        else if (is(t, "$") && name_token(t+1)) {
            Capture *v = capture(c, t[1].text);
            if (v)
                other = v->rep;
        }
        if (other) {
            if (rep && rep->len != other->len)
                error(t, "macro variables repeat a different number of times");
            rep = other;
        }
    }
    return rep;
}

static void emit_capture(Tokens *out, Tok *name, Capture *v) {
    if (v->rep)
        error(name, "macro variable '%s' is still repeating", name->text);
    if (eq(v->kind, "expr") || eq(v->kind, "expr_2021") ||
        eq(v->kind, "ty") || eq(v->kind, "path") ||
        eq(v->kind, "pat") || eq(v->kind, "pat_param")) {
        Tok group = *v->start;
        group.kind = FRAGMENT;
        group.text = v->kind;
        group.inner = copy_range(v->start, v->end);
        PUSH(*out, group);
    } else {
        for (Tok *t = v->start; t < v->end; t++)
            PUSH(*out, *t);
    }
}

static void metavariable(Tokens *out, Expansion *exp, Captures *c, Tok *t) {
    Tok token = *t;
    Tok *args = t[1].inner;
    if (!is(t+1, "("))
        error(t, "expected macro metavariable arguments");
    token.exp = exp;
    token.kind = NUMBER;
    if (is(t, "ignore"))
        return;
    if (is(t, "index") || is(t, "length") || is(t, "len")) {
        int depth = args->kind ? atoi(args->text) : 0;
        while (c && depth-- > 0)
            c = c->outer;
        if (!c || !c->outer)
            error(t, "invalid macro repetition depth");
        token.text = fmt("%d", is(t, "index") ? c->index : c->count);
    } else if (is(t, "count")) {
        expect(&args, "$");
        Capture *v = capture(c, ident(&args)->text);
        if (!v || !v->rep || args->kind)
            error(t, "unsupported macro count expression");
        token.text = fmt("%d", v->rep->len);
    } else if (is(t, "concat")) {
        Buffer b = {0};
        while (args->kind) {
            Tok *part;
            if (take(&args, "$")) {
                Capture *v = capture(c, ident(&args)->text);
                if (!v || v->rep || v->start+1 != v->end)
                    error(t, "expected single token in identifier concatenation");
                part = v->start;
            } else {
                part = args++;
            }
            const char *s = part->kind == STRING ? unquote(part, NULL) : part->text;
            append(&b, s, strlen(s));
            if (args->kind)
                expect(&args, ",");
        }
        token.text = str(finish(&b));
        token.kind = IDENT;
    } else {
        error(t, "unsupported macro metavariable expression '%s'", t->text);
    }
    PUSH(*out, token);
}

// A nested macro's body can contain identifiers from several different
// expansions. Preserve their original contexts under the new mark.
static Expansion *mark(Expansion *exp, Expansion *parent) {
    for (Expansion *p = exp; p; p = p->next)
        if (p->parent == parent)
            return p;
    Expansion *p = NEW(Expansion);
    *p = *exp;
    p->parent = parent;
    exp->next = p;
    return p;
}

static void transcribe(Tokens *out, Expansion *exp, Captures *c, Tok *t) {
    while (t->kind) {
        Tok token = *t++;
        token.exp = mark(exp, token.exp);
        if (is(&token, "$") && is(t, "(")) {
            Tok *body = t++->inner;
            Tok *sep;
            Tok *op = repeat_op(&t, &sep);
            Repetition *rep = repeated(c, body);
            if (!rep)
                error(body, "no macro variables repeating at this level");
            for (int i = 0; i < rep->len; i++) {
                if (i)
                    for (Tok *p = sep; p < op; p++)
                        PUSH(*out, *p);
                transcribe(out, exp, rep->v[i], body);
            }
            continue;
        }
        if (is(&token, "$") && is(t, "{")) {
            metavariable(out, exp, c, t++->inner);
            continue;
        }
        if (is(&token, "$") && name_token(t)) {
            Capture *v = capture(c, t->text);
            if (v) {
                emit_capture(out, t++, v);
                continue;
            }
            if (take(&t, "crate")) {
                token.kind = CRATE_ROOT;
                token.text = "$crate";
                Expansion *origin = t[-2].exp;
                token.crate = (origin ? origin : exp)->macro->scope->crate;
            }
        } else if (is(&token, "$") && is(t, "$")) {
            t++;
        } else if (token.kind == GROUP) {
            Tokens group = {0};
            transcribe(&group, exp, c, token.inner);
            token.inner = end_tokens(&group, end_of(token.inner));
        }
        PUSH(*out, token);
    }
}

static Tok *try_arm(Expansion *exp, Tok *input, Tok *pattern, Tok *body) {
    Arena scratch = {0};
    Arena *save = arena;
    arena = &scratch;
    Captures env = {0};
    Tok *end = match(pattern, input, &env);
    arena = save;
    Tok *result = NULL;
    if (end && !end->kind) {
        Tokens tokens = {0};
        transcribe(&tokens, exp, &env, body);
        result = end_tokens(&tokens, exp->call);
    }
    release(&scratch);
    return result;
}

Tok *expand_macro(Scope *s, Path *path, Tok *input) {
    Tok *at = LAST(path->parts).name;
    int depth = 0;
    for (Tok *t = at; t->exp; t = t->exp->call)
        if (++depth > 512)
            error(at, "macro recursion limit exceeded");
    Item *m = resolve(s, path, NS_MACRO, NULL);
    if (!m || attribute(m->attrs, "rustc_builtin_macro"))
        return builtin_macro(s, at, input);
    if (m->client)
        return run_client(m, PROC_BANG, at, input, NULL);
    return expand_rules(m, at, input, false);
}

Tok *expand_rules(Item *m, Tok *at, Tok *input, bool derive) {
    Expansion *exp = NEW(Expansion);
    exp->macro = m;
    exp->call = at;
    exp->parent = m->at->exp;
    if (m->args && !derive) {
        Tok *result = try_arm(exp, input, m->args, m->body);
        if (result)
            return result;
    } else {
        Tok *t = m->body;
        while (t->kind) {
            bool attr = take(&t, "derive");
            if (attr)
                check_end(expect(&t, "(")->inner);
            Tok *pattern = group(&t)->inner;
            expect(&t, "=>");
            Tok *body = group(&t)->inner;
            Tok *result = derive == attr ? try_arm(exp, input, pattern, body) : NULL;
            if (result)
                return result;
            if (t->kind && !take(&t, ";"))
                expect(&t, ",");
        }
    }
    note(m->at, "macro defined here");
    error(at, "no matching rule for '%s!(%.200s)'", m->name, token_string(input));
}
