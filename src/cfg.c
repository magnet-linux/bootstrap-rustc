#include "parse.h"

void set_cfg(Crate *c, const char *spec) {
    put(&c->cfg, spec, c);
}

static bool target(const char *key) {
    static const char *const values[] = {
        "unix", "target_thread_local", "target_arch=x86_64", "target_os=linux", "target_family=unix",
        "target_env=" BRC_TARGET_ENV, "target_vendor=unknown", "target_endian=little",
        "target_pointer_width=64", "target_feature=fxsr", "target_feature=sse",
        "target_feature=sse2", "panic=immediate-abort", "target_has_atomic",
        "target_has_atomic_load_store", "target_has_reliable_f16",
        "target_has_reliable_f16_math", NULL
    };
    for (int i = 0; values[i]; i++)
        if (eq(key, values[i]))
            return true;
    const char *prefixes[] = {
        "target_has_atomic=", "target_has_atomic_load_store=",
        "target_has_atomic_equal_alignment=", "target_has_atomic_primitive_alignment=", NULL
    };
    for (int i = 0; prefixes[i]; i++) {
        size_t n = strlen(prefixes[i]);
        if (!strncmp(key, prefixes[i], n)) {
            const char *w = key + n;
            return eq(w, "8") || eq(w, "16") || eq(w, "32") || eq(w, "64") || eq(w, "ptr");
        }
    }
    return false;
}

static bool predicate(Crate *c, Tok **p) {
    Tok *name = ident(p);
    if (take(p, "(")) {
        Tok *args = (*p)[-1].inner;
        if (is(name, "not")) {
            bool result = !predicate(c, &args);
            take(&args, ",");
            check_end(args);
            return result;
        }
        bool all = is(name, "all");
        if (!all && !is(name, "any"))
            error(name, "unsupported cfg predicate '%s'", name->text);
        bool result = all;
        while (args->kind) {
            if (predicate(c, &args) != all)
                result = !all;
            if (args->kind)
                expect(&args, ",");
        }
        return result;
    }
    if (is(name, "true"))
        return true;
    const char *key = name->text;
    if (take(p, "=")) {
        key = fmt("%s=%s", key, unquote(*p, NULL));
        (*p)++;
    }
    return target(key) || (c && get(&c->cfg, key));
}

bool cfg(Crate *c, Tok *t) {
    bool result = predicate(c, &t);
    take(&t, ",");
    check_end(t);
    return result;
}

static bool attr(Crate *c, Tok *t, TokenRefs *attrs) {
    while (t->kind == FRAGMENT && !t[1].kind)
        t = t->inner;
    if (is(t, "cfg") && is(t+1, "("))
        return cfg(c, t[1].inner);
    if (is(t, "cfg_attr") && is(t+1, "(")) {
        Tok *p = t[1].inner;
        if (!predicate(c, &p))
            return true;
        expect(&p, ",");
        while (p->kind) {
            Tok *start = p;
            while (p->kind && !is(p, ","))
                p++;
            if (!attr(c, copy_range(start, p), attrs))
                return false;
            take(&p, ",");
        }
        return true;
    }
    if (is(t, "unsafe") && is(t+1, "("))
        t = t[1].inner;
    if (attrs)
        PUSH(*attrs, t);
    return true;
}

bool attributes(Crate *c, Tok **p, TokenRefs *attrs, bool inner) {
    bool active = true;
    while (is(*p, "#") && is(*p+1, "!") == inner) {
        *p += inner ? 2 : 1;
        Tok *group = expect(p, "[");
        if (active)
            active = attr(c, group->inner, attrs);
    }
    return active;
}

Tok *attribute(TokenRefs attrs, const char *name) {
    for (int i = 0; i < attrs.len; i++)
        if (is(attrs.v[i], name))
            return attrs.v[i];
    return NULL;
}

const char *attr_string(TokenRefs attrs, const char *name) {
    Tok *t = attribute(attrs, name);
    if (!t)
        return NULL;
    t++;
    expect(&t, "=");
    return unquote(t, NULL);
}
