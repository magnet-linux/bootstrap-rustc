#include "parse.h"
#include <unistd.h>

Map lang_items, internal_symbols;

static Item *new_item(Scope *s, ItemKind kind, Tok *at, TokenRefs attrs) {
    if (s->owner && s->owner->kind == MOD && kind != IMPL)
        s->crate->revision++;
    Item *item = NEW(Item);
    item->scope = s;
    item->parent = s->owner;
    item->kind = kind;
    item->attrs = attrs;
    item->at = at;
    item->name = at->text;
    Tok *lang = attribute(attrs, "lang");
    if (lang && is(lang+1, "=") && lang[2].kind == STRING)
        put(&lang_items, unquote(lang+2, NULL), item);
    if (attribute(attrs, "rustc_std_internal_symbol"))
        put(&internal_symbols, item->name, item);
    if (attribute(attrs, "global_allocator"))
        error(at, "unsupported custom global allocator");
    nitems++;
    PUSH(s->items, item);
    if (kind == TRAIT)
        PUSH(traits, item);
    if (kind == IMPL) {
        PUSH(impls, item);
    } else if (!is(at, "_")) {
        Map *names = &s->names;
        if (kind == MACRO)
            names = &s->macros;
        if (kind == FN || kind == CONST || kind == STATIC)
            names = &s->values;
        if (kind != MACRO && get(names, at->text))
            error(at, "duplicate definition of '%s'", at->text);
        put(names, at->text, item);
    }
    return item;
}

static void use_tree(Scope *s, Tok **p, TokenRefs *prefix, bool absolute, bool pub) {
    int len = prefix->len;
    Import *imp = NEW(Import);
    imp->at = *p;
    imp->absolute = absolute;
    imp->is_pub = pub;
    for (;;) {
        if (is(*p, "{")) {
            Tok *t = (*p)++->inner;
            while (t->kind) {
                use_tree(s, &t, prefix, absolute, pub);
                if (t->kind)
                    expect(&t, ",");
            }
            prefix->len = len;
            return;
        }
        if (take(p, "*"))
            break;
        if ((*p)->kind == FRAGMENT && (is(*p, "ty") || is(*p, "path"))) {
            Tok *tokens = (*p)++->inner;
            Path *path = parse_path(&tokens, true);
            check_end(tokens);
            if (path->base || (path->absolute && prefix->len))
                error(path->at, "invalid import path");
            if (path->absolute)
                absolute = imp->absolute = true;
            for (int i = 0; i < path->parts.len; i++) {
                Segment seg = path->parts.v[i];
                if (seg.args.len || seg.bindings.len)
                    error(seg.name, "generic argument in import path");
                PUSH(*prefix, seg.name);
            }
        } else {
            Tok *part = (*p)->kind == CRATE_ROOT ? (*p)++ : ident(p);
            if (!is(part, "self") || !prefix->len)
                PUSH(*prefix, part);
        }
        if (take(p, "::"))
            continue;
        imp->name = take(p, "as") ? ident(p)->text : LAST(*prefix)->text;
        if (get(&client_attrs, LAST(*prefix)->text))
            put(&client_attrs, imp->name, imp);
        break;
    }
    for (int i = 0; i < prefix->len; i++)
        PUSH(imp->path, prefix->v[i]);
    PUSH(s->imports, imp);
    if (s->owner && s->owner->kind == MOD)
        s->crate->revision++;
    prefix->len = len;
}

static void parse_mod(Item *item, Tok **p) {
    Scope *s = item->scope;
    Scope *sub = item->members = new_scope(s, item);
    const char *path = attr_string(item->attrs, "path");
    sub->dir = fmt("%s/%s", s->dir, path ? path : item->name);
    Tok *tokens;
    if (take(p, ";")) {
        if (path) {
            path = fmt("%s/%s", s->path_dir, path);
            sub->dir = directory(path);
        } else {
            const char *a = fmt("%s.rs", sub->dir);
            const char *b = fmt("%s/mod.rs", sub->dir);
            if (!access(a, R_OK) && !access(b, R_OK))
                error(item->at, "module exists at both %s and %s", a, b);
            path = !access(a, R_OK) ? a : b;
        }
        if (verbose)
            fprintf(stderr, "loading %s\n", path);
        tokens = lex_file(path);
        sub->path_dir = directory(path);
    } else {
        tokens = expect(p, "{")->inner;
        sub->path_dir = sub->dir;
    }
    parse_items(sub, tokens);
    if (attribute(item->attrs, "macro_use"))
        s->lexical = sub->lexical;
}

static void parse_fields(Item *item, Tok *t) {
    while (t->kind) {
        Field field = {0};
        bool enabled = attributes(item->scope->crate, &t, &field.attrs, false);
        Tok *vis = t;
        field.is_pub = is(vis, "pub");
        visibility(&t);
        field.restricted = field.is_pub && t == vis+2;
        if (!item->tuple) {
            field.name = ident(&t);
            expect(&t, ":");
        }
        field.type = parse_type(&t);
        if (take(&t, "=")) {
            Tok *end = fragment_end("expr", t);
            if (!end || !field.name)
                error(t, "expected default field value");
            Item *def = field.fallback = NEW(Item);
            def->scope = item->scope;
            def->parent = item;
            def->kind = CONST;
            def->at = t;
            def->name = field.name->text;
            def->type = field.type;
            def->body = copy_range(t, end);
            t = end;
        }
        if (enabled)
            PUSH(item->fields, field);
        if (t->kind)
            expect(&t, ",");
    }
}

static void parse_enum(Item *item, Tok *t) {
    Scope *sub = item->members = new_scope(item->scope, item);
    while (t->kind) {
        TokenRefs attrs = {0};
        if (!attributes(sub->crate, &t, &attrs, false)) {
            while (t->kind && !take(&t, ","))
                t++;
            continue;
        }
        visibility(&t);
        Tok *name = ident(&t);
        Item *v = new_item(sub, VARIANT, name, attrs);
        v->index = sub->items.len - 1;
        if (is(t, "(") || is(t, "{")) {
            v->tuple = is(t, "(");
            parse_fields(v, t++->inner);
        }
        if (take(&t, "=")) {
            Tok *start = t;
            while (t->kind && !is(t, ","))
                t++;
            v->body = copy_range(start, t);
        }
        if (t->kind)
            expect(&t, ",");
    }
}

static void parse_struct(Item *item, Tok **p) {
    if (is(*p, "(")) {
        item->tuple = true;
        parse_fields(item, (*p)++->inner);
    }
    where_clause(p, item);
    if (!take(p, ";"))
        parse_fields(item, expect(p, "{")->inner);
}

static void parse_trait(Item *item, Tok **p) {
    if (take(p, "=")) {
        item->bounds = parse_bounds(p);
        where_clause(p, item);
        expect(p, ";");
        return;
    }
    if (take(p, ":"))
        item->bounds = parse_bounds(p);
    where_clause(p, item);
    item->members = new_scope(item->scope, item);
    parse_items(item->members, expect(p, "{")->inner);
}

static void parse_impl(Item *item, Tok **p) {
    take(p, "const");
    if (is(*p, "!") && !is(*p+1, "where") && !is(*p+1, "{"))
        item->negative = take(p, "!");
    item->type = parse_type(p);
    if (take(p, "for")) {
        item->trait = item->type;
        item->type = parse_type(p);
    }
    where_clause(p, item);
    item->members = new_scope(item->scope, item);
    parse_items(item->members, expect(p, "{")->inner);
}

static void parse_macro(Item *item, Tok **p, bool legacy) {
    item->legacy_macro = legacy;
    if (!legacy && is(*p, "("))
        item->args = (*p)++->inner;
    Tok *g = group(p);
    item->body = g->inner;
    if (!is(g, "{"))
        expect(p, ";");
    if (legacy) {
        MacroLink *l = NEW(MacroLink);
        l->item = item;
        l->next = item->scope->lexical;
        item->scope->lexical = l;
    }
    if (attribute(item->attrs, "macro_export"))
        put(&item->scope->crate->root->members->macros, item->name, item);
}

// Macro names can come from a module declared after the invocation. Retry
// such invocations after collecting declarations, until a pass adds nothing.
typedef struct {
    Scope *scope;
    Path *path;
    Tok *args;
    bool derive;
} Pending;
static VEC(Pending) pending;

static void invoke(Pending inv, bool defer) {
    Tok *exp = NULL;
    if (inv.derive) {
        Item *m = resolve(inv.scope, inv.path, NS_MACRO, NULL);
        if (m && m->client)
            exp = run_client(m, PROC_DERIVE, inv.path->at, inv.args, NULL);
        else if (m && m->body && is(m->body, "derive"))
            exp = expand_rules(m, inv.path->at, inv.args, true);
    } else {
        exp = expand_macro(inv.scope, inv.path, inv.args);
    }
    if (exp)
        parse_items(inv.scope, exp);
    else if (defer)
        PUSH(pending, inv);
    else if (inv.derive)
        error(inv.path->at, "unknown derive macro '%s'", LAST(inv.path->parts).name->text);
    else
        error(inv.path->at, "unknown item macro '%s!'", LAST(inv.path->parts).name->text);
}

// Rebuild outer attributes after cfg_attr expansion. A derive macro sees
// the item without derive directives. An attribute macro consumes only its
// own directive and can return further derives and attributes.
static Tok *macro_item(TokenRefs attrs, Tok *skip, Tok *outer, Tok *item, Tok *end) {
    Tokens tokens = {0};
    for (int i = 0; i < attrs.len; i++) {
        Tok *a = attrs.v[i];
        if (a == skip || (!skip && (is(a, "derive") || is(a, "derive_const"))))
            continue;
        // Preserve the location of the leading '#' and both delimiters.
        // Derives use the attribute column to verify diagnostic text.
        Tok *p = outer;
        while (p+2 < item && p[1].inner != a && p[2].pos <= a->pos)
            p += 2;
        PUSH(tokens, *p);
        Tok group = p[1];
        group.inner = a;
        PUSH(tokens, group);
    }
    for (Tok *t = item; t < end; t++)
        PUSH(tokens, *t);
    return end_tokens(&tokens, end);
}

static bool builtin_derive(const char *name) {
    static const char *const builtin[] = {
        "Copy", "Clone", "Debug", "PartialEq", "Eq", "PartialOrd", "Ord",
        "Hash", "Default", "ConstParamTy", "CoercePointee", NULL
    };
    for (int i = 0; builtin[i]; i++)
        if (eq(name, builtin[i]))
            return true;
    return false;
}

static void derives(Scope *s, TokenRefs attrs, Tok *outer, Tok *item, Tok *end) {
    Tok *input = NULL;
    for (int i = 0; i < attrs.len; i++) {
        Tok *a = attrs.v[i];
        if (!is(a, "derive") && !is(a, "derive_const"))
            continue;
        a++;
        Tok *t = expect(&a, "(")->inner;
        while (t->kind) {
            Path *path = parse_path(&t, false);
            if (!builtin_derive(LAST(path->parts).name->text)) {
                if (!input)
                    input = macro_item(attrs, NULL, outer, item, end);
                invoke((Pending){s, path, input, true}, true);
            }
            if (t->kind)
                expect(&t, ",");
        }
    }
}

static bool helper_attribute(Scope *s, TokenRefs attrs, const char *name) {
    for (int i = 0; i < attrs.len; i++) {
        Tok *a = attrs.v[i];
        if (!is(a, "derive") || !is(a+1, "("))
            continue;
        Tok *t = a[1].inner;
        while (t->kind) {
            Path *path = parse_path(&t, false);
            if (derive_helper(resolve(s, path, NS_MACRO, NULL), name))
                return true;
            if (t->kind)
                expect(&t, ",");
        }
    }
    return false;
}

static Tok *expand_attribute(Scope *s, TokenRefs attrs, Tok *outer, Tok *item) {
    for (int i = 0; i < attrs.len; i++) {
        Tok *a = attrs.v[i], *t = a;
        if (!name_token(t) && !is(t, "::") && t->kind != CRATE_ROOT)
            continue;
        if (name_token(t) && !is(t+1, "::") && !get(&client_attrs, t->text))
            continue;
        Path *path = parse_path(&t, false);
        Item *m = resolve(s, path, NS_MACRO, NULL);
        if (!m || !attribute_client(m) || helper_attribute(s, attrs, a->text))
            continue;
        Tok *end = item_end(item);
        Tok *input = t->kind == GROUP ? group(&t)->inner : t;
        check_end(t);
        Tok *tokens = macro_item(attrs, a, outer, item, end);
        parse_items(s, run_client(m, PROC_ATTR, a, input, tokens));
        return end;
    }
    return NULL;
}

// After expansion, only builtins, tool annotations and derive helpers
// should remain. An unrecognized attribute could replace the whole item.
static bool known_attribute(Tok *a) {
    static const char *const builtin[] = {
        "alloc_error_handler", "allow", "allow_internal_unsafe", "allow_internal_unstable",
        "automatically_derived", "cfi_encoding", "cold", "coverage", "define_opaque",
        "deny", "deprecated", "derive", "derive_const", "doc", "expect", "export_name",
        "ffi_const", "forbid", "fundamental", "global_allocator", "inline", "lang",
        "link", "link_name", "link_section", "linkage", "macro_export", "macro_use",
        "marker", "must_not_suspend", "must_use", "naked", "no_mangle", "non_exhaustive",
        "optimize", "panic_handler", "path", "prelude_import", "proc_macro",
        "proc_macro_attribute", "proc_macro_derive", "repr", "should_panic", "stable",
        "target_feature", "test", "thread_local", "track_caller", "unstable",
        "unstable_feature_bound", "used", "warn",
        // Crate attributes used by the compiler and its libraries.
        "compiler_builtins", "crate_name", "crate_type", "default_lib_allocator", "feature",
        "needs_allocator", "needs_panic_runtime", "no_builtins", "no_core", "no_main",
        "no_std", "panic_runtime", "recursion_limit", "unstable_removed", NULL
    };
    take(&a, "::");
    if (!name_token(a))
        return false;
    if (is(a+1, "::")) {
        if (is(a, "clippy") || is(a, "diagnostic") || is(a, "miri") ||
            is(a, "rust_analyzer") || is(a, "rustfmt"))
            return true;
        while (name_token(a) && is(a+1, "::"))
            a += 3;
        return is(a, "derive");
    }
    if (!strncmp(a->text, "rustc_", 6))
        return true;
    for (int i = 0; builtin[i]; i++)
        if (is(a, builtin[i]))
            return true;
    return false;
}

void expand_pending(void) {
    while (pending.len) {
        int n = pending.len;
        int start = nitems;
        for (int i = 0; i < n; i++)
            invoke(pending.v[i], true);
        pending.len -= n;
        memmove(pending.v, pending.v+n, pending.len * sizeof(Pending));
        if (pending.len && nitems == start)
            invoke(pending.v[0], false);
    }
}

bool is_item(Tok *t) {
    if (is(t, "pub") || is(t, "mod") || is(t, "use") || is(t, "fn") ||
        is(t, "struct") || is(t, "enum") || is(t, "impl") || is(t, "type") ||
        is(t, "trait") || is(t, "static") || is(t, "extern") || is(t, "macro") ||
        (is(t, "macro_rules") && is(t+1, "!")) ||
        (is(t, "union") && name_token(t+1)))
        return true;
    if (is(t, "const") || is(t, "unsafe") || is(t, "async"))
        return !is(t+1, "{") && !is(t+1, "|") && !is(t+1, "move");
    return false;
}

// Find the boundary of a cfg-disabled item without interpreting its body.
Tok *item_end(Tok *t) {
    while (take(&t, "#")) {
        take(&t, "!");
        expect(&t, "[");
    }
    visibility(&t);
    bool semi = is(t, "use") || is(t, "type") || is(t, "static") ||
                (is(t, "const") && name_token(t+1) && is(t+2, ":"));
    int depth = 0;
    for (; t->kind; t++) {
        if (is(t, ";"))
            return t+1;
        if (is(t, "<"))
            depth++;
        if (depth && is(t, ">"))
            depth--;
        if (!semi && !depth && is(t, "{"))
            return t+1;
    }
    error(t, "expected end of item");
}

static Tok *initializer(Tok **p) {
    Tok *t = *p;
    while ((*p)->kind && !is(*p, ";"))
        (*p)++;
    return copy_range(t, *p);
}

bool item_macro(Tok *t) {
    take(&t, "::");
    if (t->kind != CRATE_ROOT && !name_token(t))
        return false;
    t++;
    while (take(&t, "::")) {
        if (!name_token(t))
            return false;
        t++;
    }
    return is(t, "!") && t[1].kind == GROUP && (is(t+1, "{") || is(t+2, ";"));
}

Tok *parse_item(Scope *s, Tok *t, const char *foreign) {
    TokenRefs attrs = {0};
    Tok *outer = t;
    if (!attributes(s->crate, &t, &attrs, false))
        return item_end(t);
    if (take(&t, ";"))
        return t;
    Tok *start = t;
    if (client_attrs.len) {
        Tok *next = expand_attribute(s, attrs, outer, t);
        if (next)
            return next;
    }
    for (int i = 0; i < attrs.len; i++) {
        Tok *a = attrs.v[i];
        if (!known_attribute(a) && !helper_attribute(s, attrs, a->text))
            error(a, "unknown item attribute '%s'", a->text);
    }
    bool pub = is(t, "pub");
    visibility(&t);
    if (take(&t, "use")) {
        if (attribute(attrs, "prelude_import")) {
            Tok *mod = ident(&t);
            expect(&t, "::");
            Tok *edition = ident(&t);
            expect(&t, "::");
            expect(&t, "*");
            expect(&t, ";");
            Item *m = lookup(s, mod->text, NS_TYPE);
            Item *pre = m && m->members ? lookup(m->members, edition->text, NS_TYPE) : NULL;
            if (!pre || !pre->members)
                error(edition, "cannot find prelude");
            s->crate->prelude = pre->members;
            return t;
        }
        TokenRefs prefix = {0};
        bool absolute = take(&t, "::");
        use_tree(s, &t, &prefix, absolute, pub);
        expect(&t, ";");
        return t;
    }
    if (is(t, "extern") && is(t+1, "crate")) {
        t += 2;
        Tok *name = ident(&t);
        Tok *as = take(&t, "as") ? ident(&t) : name;
        Crate *crate = is(name, "self") ? s->crate : get(&s->crate->deps, name->text);
        if (!crate)
            error(name, "missing crate '%s'", name->text);
        s->crate->revision++;
        if (!is(as, "_"))
            put(&s->names, as->text, crate->root);
        if (!s->parent && !is(as, "_"))
            put(&s->crate->deps, as->text, crate);
        if (attribute(attrs, "macro_use")) {
            Map *macros = &crate->root->members->macros;
            for (int i = 0; i < macros->cap; i++)
                if (macros->entries[i].key)
                    put(&s->crate->macro_use, macros->entries[i].key, macros->entries[i].value);
        }
        expect(&t, ";");
        return t;
    }

    if (is(t, "impl") && is(t+1, "(") && (is(t+2, "unsafe") || is(t+2, "trait") || is(t+2, "const")))
        t += 2;
    bool def = is(t, "default") && name_token(t+1) && take(&t, "default");
    if (is(t, "final") && is(t+1, "fn"))
        t++;
    bool constant = is(t, "const") && (is(t+1, "fn") || is(t+1, "unsafe") ||
        is(t+1, "extern") || is(t+1, "impl") || is(t+1, "trait")) && take(&t, "const");
    bool async = take(&t, "async");
    take(&t, "unsafe");
    if (foreign) take(&t, "safe");
    bool auto_trait = take(&t, "auto");
    const char *abi = foreign ? foreign : parse_abi(&t);
    if (abi && is(t, "{")) {
        Tok *inner = t++->inner;
        if (attributes(s->crate, &inner, NULL, true))
            while (inner->kind)
                inner = parse_item(s, inner, abi);
        return t;
    }
    bool legacy = false;
    ItemKind kind;
    if (take(&t, "fn")) kind = FN;
    else if (take(&t, "mod")) kind = MOD;
    else if (take(&t, "struct")) kind = STRUCT;
    else if (take(&t, "union")) kind = UNION;
    else if (take(&t, "enum")) kind = ENUM;
    else if (take(&t, "trait")) kind = TRAIT;
    else if (take(&t, "impl")) kind = IMPL;
    else if (take(&t, "type")) kind = foreign ? EXTERN_TYPE : ALIAS;
    else if (take(&t, "const")) kind = CONST;
    else if (take(&t, "static")) {
        take(&t, "mut");
        kind = STATIC;
    } else if (take(&t, "macro")) {
        kind = MACRO;
    } else if (take(&t, "macro_rules")) {
        expect(&t, "!");
        kind = MACRO;
        legacy = true;
    } else {
        Path *path = parse_path(&t, false);
        expect(&t, "!");
        Tok *input = group(&t);
        if (!is(input, "{"))
            expect(&t, ";");
        invoke((Pending){s, path, input->inner, false}, true);
        return t;
    }

    Tok *at = kind == IMPL ? t-1 : ident(&t);
    Item *item = new_item(s, kind, at, attrs);
    item->abi = abi;
    item->is_async = async;
    item->is_const = constant;
    item->is_default = def;
    item->is_auto = auto_trait;
    item->is_pub = pub;
    item->is_extern = foreign != NULL;
    if (kind != MOD && kind != MACRO)
        generics(&t, item);
    switch (kind) {
    case MOD: parse_mod(item, &t); break;
    case MACRO: parse_macro(item, &t, legacy); break;
    case STRUCT: case UNION: parse_struct(item, &t); break;
    case ENUM:
        where_clause(&t, item);
        parse_enum(item, expect(&t, "{")->inner);
        break;
    case TRAIT: parse_trait(item, &t); break;
    case IMPL: parse_impl(item, &t); break;
    case FN:
        item->args = expect(&t, "(")->inner;
        if (take(&t, "->"))
            item->type = parse_type(&t);
        where_clause(&t, item);
        if (!take(&t, ";"))
            item->body = expect(&t, "{")->inner;
        break;
    case ALIAS: case EXTERN_TYPE:
        if (take(&t, ":"))
            item->bounds = parse_bounds(&t);
        where_clause(&t, item);
        if (take(&t, "="))
            item->type = parse_type(&t);
        where_clause(&t, item);
        expect(&t, ";");
        break;
    case STATIC: case CONST:
        expect(&t, ":");
        item->type = parse_type(&t);
        where_clause(&t, item);
        if (take(&t, "="))
            item->body = initializer(&t);
        // Anonymous constants can scope module-level impls (derive macros
        // often emit these). Their declarations participate in coherence.
        if (kind == CONST && is(at, "_") && item->body && is(item->body, "{")) {
            Scope *inner = new_scope(s, item);
            Tok *p = item->body->inner;
            while (p->kind) {
                Tok *start = p;
                attributes(s->crate, &p, NULL, false);
                if (is_item(p)) {
                    p = parse_item(inner, start, NULL);
                } else if (item_macro(p)) {
                    Path *path = parse_path(&p, false);
                    expect(&p, "!");
                    Tok *tokens = expand_macro(inner, path, group(&p)->inner);
                    if (!tokens)
                        break;
                    Tok *head = tokens;
                    attributes(s->crate, &head, NULL, false);
                    if (head->kind && !is_item(head) && !item_macro(head))
                        break;
                    parse_items(inner, tokens);
                    take(&p, ";");
                } else {
                    break;
                }
            }
        }
        expect(&t, ";");
        break;
    case VARIANT: case PRIMITIVE: abort();
    }
    if (kind == STRUCT || kind == UNION || kind == ENUM)
        derives(s, attrs, outer, start, t);
    return t;
}

void parse_items(Scope *s, Tok *t) {
    if (!attributes(s->crate, &t, NULL, true))
        return;
    while (t->kind)
        t = parse_item(s, t, NULL);
}

void parse_crate(Crate *c, const char *path) {
    Tok *t = lex_file(path);
    Item *root = c->root = NEW(Item);
    root->kind = MOD;
    root->name = c->name;
    root->at = t;
    Scope *s = root->members = new_scope(NULL, root);
    s->crate = c;
    s->path_dir = s->dir = directory(path);
    put(&crates, c->name, c);
    if (!attributes(c, &t, &root->attrs, true))
        return;
    for (int i = 0; i < root->attrs.len; i++) {
        Tok *a = root->attrs.v[i];
        if (!known_attribute(a))
            error(a, "unsupported crate attribute '%s'", a->text);
    }
    c->no_core = attribute(root->attrs, "no_core") != NULL;
    c->no_std = c->no_core || attribute(root->attrs, "no_std");
    Crate *prelude = get(&c->deps, c->no_std ? "core" : "std");
    if (!c->no_core && prelude) {
        Item *mod = lookup(prelude->root->members, "prelude", NS_TYPE);
        Item *v = mod && mod->members ? lookup(mod->members, fmt("rust_%s", c->edition), NS_TYPE) : NULL;
        if (v)
            c->prelude = v->members;
    }
    parse_items(s, t);
    expand_pending();
    if (verbose)
        fprintf(stderr, "loaded %s (%d items total, %d impls)\n", c->name, nitems, impls.len);
}
