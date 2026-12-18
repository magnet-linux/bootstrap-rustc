#include "trait.h"

// Builtin derives expand to ordinary Rust impls. Reuse the item parser,
// method lookup, generic substitution and code generation for their bodies.
static bool requested(Item *type, const char *name) {
    for (int i = 0; i < type->attrs.len; i++) {
        Tok *a = type->attrs.v[i];
        take(&a, "::");
        while (name_token(a) && is(a+1, "::"))
            a += 3;
        if (!is(a, "derive") && !is(a, "derive_const"))
            continue;
        if (!is(a+1, "("))
            error(a, "expected derive arguments");
        Tok *p = a[1].inner;
        while (p->kind) {
            Path *path = parse_path(&p, false);
            if (eq(LAST(path->parts).name->text, name))
                return true;
            if (p->kind)
                expect(&p, ",");
        }
    }
    return false;
}

static void add(Buffer *buf, const char *s) {
    append(buf, s, strlen(s));
}

static const char *field_name(Item *v, int i) {
    Tok *name = v->fields.v[i].name;
    if (!name)
        return fmt("%d", i);
    return name->kind == RAW_IDENT ? fmt("r#%s", name->text) : name->text;
}

static void constructor(Buffer *buf, Item *v) {
    add(buf, "Self");
    if (v->kind == VARIANT)
        add(buf, fmt("::%s", v->name));
}

static void destructure(Buffer *buf, Item *v, const char *prefix) {
    constructor(buf, v);
    add(buf, " { ");
    for (int i = 0; i < v->fields.len; i++)
        add(buf, fmt("%s: %s%d, ", field_name(v, i), prefix, i));
    add(buf, " } ");
}

static Items cases(Item *def) {
    if (def->kind == ENUM)
        return def->members->items;
    Items items = {0};
    PUSH(items, def);
    return items;
}

static void partial_eq(Buffer *buf, Item *def) {
    add(buf, "fn eq(&self, other: &Self) -> bool { match (self, other) { ");
    Items variants = cases(def);
    for (int i = 0; i < variants.len; i++) {
        Item *v = variants.v[i];
        add(buf, "(");
        destructure(buf, v, "a");
        add(buf, ",");
        destructure(buf, v, "b");
        add(buf, ") => true");
        for (int j = 0; j < v->fields.len; j++)
            add(buf, fmt(" && *a%d == *b%d", j, j));
        add(buf, ", ");
    }
    add(buf, "_ => false } }");
}

static void ordering(Buffer *buf, Item *def, bool partial) {
    const char *op = partial ? "PartialOrd::partial_cmp" : "Ord::cmp";
    const char *equal = partial ? "::core::option::Option::Some(::core::cmp::Ordering::Equal)"
                                : "::core::cmp::Ordering::Equal";
    add(buf, partial ? "fn partial_cmp(&self, other: &Self) -> ::core::option::Option<::core::cmp::Ordering> { "
                     : "fn cmp(&self, other: &Self) -> ::core::cmp::Ordering { ");
    Items variants = cases(def);
    if (variants.len > 1) {
        add(buf, "let a = ::core::intrinsics::discriminant_value(self); "
                 "let b = ::core::intrinsics::discriminant_value(other); ");
        add(buf, fmt("if a != b { return ::core::cmp::%s(&a, &b); } ", op));
    }
    add(buf, "match (self, other) { ");
    for (int i = 0; i < variants.len; i++) {
        Item *v = variants.v[i];
        if (!v->fields.len)
            continue;
        add(buf, "(");
        destructure(buf, v, "a");
        add(buf, ",");
        destructure(buf, v, "b");
        add(buf, ") => { ");
        for (int j = 0; j < v->fields.len; j++) {
            add(buf, fmt("match ::core::cmp::%s(a%d, b%d) { ", op, j, j));
            add(buf, fmt("%s => (), x => return x, } ", equal));
        }
        add(buf, "}, ");
    }
    add(buf, fmt("_ => () } %s }", equal));
}

static void hash_impl(Buffer *buf, Item *def) {
    add(buf, "fn hash<__H: ::core::hash::Hasher>(&self, state: &mut __H) { ");
    Items variants = cases(def);
    if (variants.len > 1)
        add(buf, "::core::hash::Hash::hash(&::core::intrinsics::discriminant_value(self), state); ");
    add(buf, "match self { ");
    for (int i = 0; i < variants.len; i++) {
        Item *v = variants.v[i];
        destructure(buf, v, "f");
        add(buf, "=> { ");
        for (int j = 0; j < v->fields.len; j++)
            add(buf, fmt("::core::hash::Hash::hash(f%d, state); ", j));
        add(buf, "}, ");
    }
    add(buf, "} }");
}

static void clone_impl(Buffer *buf, Item *def) {
    if (def->kind == UNION) {
        add(buf, "fn clone(&self) -> Self { *self }");
        return;
    }
    add(buf, "fn clone(&self) -> Self { match self { ");
    Items variants = cases(def);
    for (int i = 0; i < variants.len; i++) {
        Item *v = variants.v[i];
        destructure(buf, v, "f");
        add(buf, "=> ");
        constructor(buf, v);
        add(buf, " { ");
        for (int j = 0; j < v->fields.len; j++)
            add(buf, fmt("%s: ::core::clone::Clone::clone(f%d), ", field_name(v, j), j));
        add(buf, "}, ");
    }
    add(buf, "} }");
}

static void debug_impl(Buffer *buf, Item *def) {
    add(buf, "fn fmt(&self, out: &mut ::core::fmt::Formatter) -> ::core::fmt::Result { match self { ");
    Items variants = cases(def);
    for (int i = 0; i < variants.len; i++) {
        Item *v = variants.v[i];
        destructure(buf, v, "f");
        if (!v->fields.len) {
            add(buf, fmt("=> out.write_str(\"%s\"), ", v->name));
            continue;
        }
        add(buf, fmt("=> { let mut d = out.debug_%s(\"%s\"); ",
                     v->tuple ? "tuple" : "struct", v->name));
        for (int j = 0; j < v->fields.len; j++) {
            add(buf, "d.field(");
            if (!v->tuple)
                add(buf, fmt("\"%s\", ", v->fields.v[j].name->text));
            add(buf, fmt("&f%d); ", j));
        }
        add(buf, "d.finish() }, ");
    }
    add(buf, "} }");
}

static void default_impl(Buffer *buf, Item *def) {
    Item *v = def;
    if (def->kind == ENUM) {
        Items variants = cases(def);
        v = NULL;
        for (int i = 0; i < variants.len; i++) {
            Item *variant = variants.v[i];
            if (attribute(variant->attrs, "default")) {
                if (v)
                    error(variant->at, "multiple default variants");
                v = variant;
            }
        }
        if (!v)
            error(def->at, "missing default variant");
    }
    add(buf, "fn default() -> Self { ");
    constructor(buf, v);
    add(buf, " { ");
    bool defaults = false;
    for (int i = 0; i < v->fields.len; i++) {
        if (v->fields.v[i].fallback)
            defaults = true;
        else
            add(buf, fmt("%s: ::core::default::Default::default(), ", field_name(v, i)));
    }
    if (defaults)
        add(buf, "..");
    add(buf, "} }");
}

void derive(Item *def, Item *trait) {
    if (get(&def->derived, trait->name) || !requested(def, trait->name))
        return;
    const char *path;
    if (lang(trait, "eq"))
        path = "::core::cmp::PartialEq";
    else if (lang(trait, "clone"))
        path = "::core::clone::Clone";
    else if (lang(trait, "copy"))
        path = "::core::marker::Copy";
    else if (eq(trait->name, "Debug") && trait->scope->crate == get(&crates, "core"))
        path = "::core::fmt::Debug";
    else if (eq(trait->name, "Default") && trait->scope->crate == get(&crates, "core"))
        path = "::core::default::Default";
    else if (eq(trait->name, "Hash") && trait->scope->crate == get(&crates, "core"))
        path = "::core::hash::Hash";
    else if (eq(trait->name, "PartialOrd") && trait->scope->crate == get(&crates, "core"))
        path = "::core::cmp::PartialOrd";
    else if (eq(trait->name, "Ord") && trait->scope->crate == get(&crates, "core"))
        path = "::core::cmp::Ord";
    else if (eq(trait->name, "Eq") && trait->scope->crate == get(&crates, "core"))
        path = "::core::cmp::Eq";
    else
        return;
    Arena *save = arena;
    arena = &permanent;
    put(&def->derived, trait->name, trait);
    Buffer buf = {0};
    add(&buf, "impl");
    if (def->params.len) {
        add(&buf, "<");
        for (int i = 0; i < def->params.len; i++) {
            Param p = def->params.v[i];
            if (p.type)
                add(&buf, fmt("const %s: %s,", p.name->text, p.type->at->text));
            else
                add(&buf, fmt("%s: %s,", p.name->text, path));
        }
        add(&buf, ">");
    }
    add(&buf, fmt(" %s for %s", path, def->name));
    if (def->params.len) {
        add(&buf, "<");
        for (int i = 0; i < def->params.len; i++)
            add(&buf, fmt("%s,", def->params.v[i].name->text));
        add(&buf, ">");
    }
    add(&buf, " { ");
    if (lang(trait, "eq"))
        partial_eq(&buf, def);
    else if (lang(trait, "clone"))
        clone_impl(&buf, def);
    else if (eq(trait->name, "PartialOrd") || eq(trait->name, "Ord"))
        ordering(&buf, def, eq(trait->name, "PartialOrd"));
    else if (eq(trait->name, "Hash"))
        hash_impl(&buf, def);
    else if (eq(trait->name, "Debug"))
        debug_impl(&buf, def);
    else if (eq(trait->name, "Default"))
        default_impl(&buf, def);
    add(&buf, " }");
    const char *source = fmt("<derive(%s) for %s>", trait->name, def->name);
    parse_items(new_scope(def->scope, NULL), lex(source, finish(&buf)));
    index_impls();
    arena = save;
}
