#include "type.h"

static Tok *single(Tok *at, TokenKind kind, const char *text) {
    Tok *v = ARRAY(Tok, 2);
    v[0] = v[1] = *at;
    v[0].kind = kind;
    v[0].text = text;
    v[1].kind = END;
    v[1].text = "<end>";
    return v;
}

static Tok *string(Tok *at, const char *s) {
    return single(at, STRING, quoted(s, strlen(s)));
}

Tok *literal_arg(Scope *s, Tok **p) {
    Tok *t = *p;
    if (t->kind == FRAGMENT) {
        Tok *inner = t->inner;
        (*p)++;
        Tok *value = literal_arg(s, &inner);
        check_end(inner);
        return value;
    }
    if (t->kind == CRATE_ROOT || is(t, "::") ||
        (name_token(t) && (is(t+1, "!") || is(t+1, "::")))) {
        Path *path = parse_path(p, false);
        expect(p, "!");
        Tok *result = expand_macro(s, path, group(p)->inner);
        if (!result)
            error(t, "unsupported macro in literal argument");
        Tok *value = literal_arg(s, &result);
        check_end(result);
        return value;
    }
    if (t->kind != STRING && t->kind != CHARACTER && t->kind != NUMBER &&
        !is(t, "true") && !is(t, "false"))
        error(t, "expected literal argument");
    (*p)++;
    return t;
}

static Tok *cfg_select(Scope *s, Tok *at, Tok *p) {
    while (p->kind) {
        Tok *start = p;
        while (p->kind && !is(p, "=>"))
            p++;
        bool enabled = is(start, "_") || cfg(s->crate, copy_range(start, p));
        expect(&p, "=>");
        if (is(p, "{")) {
            if (enabled)
                return p->inner;
            p++;
        } else {
            Tok *expr = p;
            parse_expr(s, &p);
            if (enabled)
                return copy_range(expr, p);
        }
        take(&p, ",");
    }
    error(at, "no matching cfg_select! branch");
}

Tok *builtin_macro(Scope *s, Tok *at, Tok *input) {
    Tok *call = at;
    while (call->exp)
        call = call->exp->call;
    if (is(at, "cfg"))
        return single(at, IDENT, cfg(s->crate, input) ? "true" : "false");
    if (is(at, "cfg_select"))
        return cfg_select(s, at, input);
    if (is(at, "stringify"))
        return string(at, token_string(input));
    if (is(at, "line") || is(at, "column")) {
        int col;
        int line = line_number(call, &col);
        return single(at, NUMBER, fmt("%du32", is(at, "line") ? line : col));
    }
    if (is(at, "file"))
        return string(at, call->file->path);
    if (is(at, "module_path")) {
        check_end(input);
        const char *path = "";
        for (Scope *p = s; p->parent; p = p->parent)
            if (p->owner && p->owner->kind == MOD)
                path = fmt("::%s%s", p->owner->name, path);
        const char *name = get(&s->crate->env, "CARGO_CRATE_NAME");
        return string(at, fmt("%s%s", name ? name : s->crate->name, path));
    }
    if (is(at, "concat")) {
        Buffer b = {0};
        while (input->kind) {
            Tok *arg = literal_arg(s, &input);
            const char *v = arg->text;
            if (arg->kind == NUMBER)
                v = floating(number_type(arg)) ? float_text(arg) : int_text(int_literal(arg, NULL));
            size_t n = strlen(v);
            if (arg->kind == STRING || arg->kind == CHARACTER) {
                if (*v == 'b' || *v == 'c')
                    error(arg, "unsupported literal in concat!");
                v = unquote(arg, &n);
            }
            append(&b, v, n);
            if (input->kind)
                expect(&input, ",");
        }
        return single(at, STRING, quoted(b.v, b.len));
    }
    if (is(at, "include") || is(at, "include_bytes") || is(at, "include_str")) {
        const char *path = unquote(literal_arg(s, &input), NULL);
        take(&input, ",");
        check_end(input);
        if (*path != '/')
            path = fmt("%s/%s", directory(call->file->path), path);
        if (is(at, "include"))
            return lex_file(path);
        size_t n;
        const char *src = read_file(path, &n);
        return single(at, STRING, is(at, "include_bytes") ? quoted_bytes(src, n) : quoted(src, n));
    }
    if (is(at, "env") || is(at, "option_env")) {
        const char *key = unquote(literal_arg(s, &input), NULL);
        const char *value = get(&s->crate->env, key);
        if (!value)
            value = getenv(key);
        if (is(at, "option_env")) {
            const char *s = value ? fmt("Some(%s)", quoted(value, strlen(value))) : "None::<&str>";
            return lex("<option_env>", s);
        }
        if (!value)
            error(at, "missing environment variable '%s'", key);
        return string(at, value);
    }
    if (is(at, "compile_error"))
        error(at, "%s", token_string(input));
    return NULL;
}
