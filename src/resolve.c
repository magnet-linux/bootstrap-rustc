#include "type.h"

Map crates;
Items impls, traits;
int nitems;

Scope *new_scope(Scope *outer, Item *owner) {
    Scope *scope = NEW(Scope);
    scope->parent = outer;
    scope->owner = owner;
    if (outer) {
        scope->crate = outer->crate;
        scope->lexical = outer->lexical;
        scope->dir = outer->dir;
        scope->path_dir = outer->path_dir;
    }
    return scope;
}

static Scope *module(Scope *scope) {
    while (scope && (!scope->owner || scope->owner->kind != MOD))
        scope = scope->parent;
    return scope;
}

static Item *search_member(Scope *s, const char *name, Namespace ns, bool exported);
static Item *member(Scope *s, const char *name, Namespace ns) {
    return search_member(s, name, ns, false);
}

static Item *first(Scope *s, Tok *t, Namespace ns, bool absolute, bool prelude) {
    if (t->kind == CRATE_ROOT)
        return t->crate->root;
    if (is(t, "crate"))
        return s->crate->root;
    if (is(t, "self"))
        return module(s)->owner;
    if (is(t, "super")) {
        Scope *parent = module(module(s)->parent);
        return parent ? parent->owner : NULL;
    }
    if (absolute && eq(s->crate->edition, "2015")) {
        Item *root = member(s->crate->root->members, t->text, ns);
        if (root)
            return root;
    }
    if (!absolute) {
        if (ns == NS_MACRO) {
            for (MacroLink *l = s->lexical; l; l = l->next)
                if (eq(l->item->name, t->text))
                    return l->item;
        }
        for (Scope *scope = s; scope; scope = scope->parent) {
            if (scope->owner && (scope->owner->kind == IMPL || scope->owner->kind == TRAIT || scope->owner->kind == ENUM))
                continue;
            Item *item = member(scope, t->text, ns);
            if (item)
                return item;
            if (scope->owner && scope->owner->kind == MOD)
                break;
        }
    }
    if (ns == NS_TYPE) {
        if (absolute) {
            Item *alias = get(&s->crate->root->members->names, t->text);
            if (alias && !alias->parent)
                return alias;
        }
        Crate *dep = get(&s->crate->deps, t->text);
        if (dep)
            return dep->root;
    }
    if (prelude && !absolute && ns == NS_MACRO) {
        Item *import = get(&s->crate->macro_use, t->text);
        if (import)
            return import;
    }
    if (prelude && !absolute && s->crate->prelude)
        return member(s->crate->prelude, t->text, ns);
    return NULL;
}

static bool within(Scope *s, Scope *ancestor) {
    for (; s; s = s->parent)
        if (s == ancestor)
            return true;
    return false;
}

static Item *next(Scope *s, Item *item, Tok *t, Namespace ns) {
    if (!item || !item->members)
        return NULL;
    if (is(t, "super")) {
        Scope *parent = module(item->members->parent);
        return parent ? parent->owner : NULL;
    }
    return search_member(item->members, t->text, ns, s && !within(s, item->members));
}

static Item *import_path(Scope *s, Import *imp, Namespace ns) {
    int n = imp->path.len;
    Item *item = NULL;
    for (int i = 0; i < n; i++) {
        Tok *t = imp->path.v[i];
        Namespace want = imp->name && i == n-1 ? ns : NS_TYPE;
        if (!i)
            item = first(s, t, want, imp->absolute || eq(s->crate->edition, "2015"), false);
        else
            item = next(s, item, t, want);
        if (!item)
            break;
    }
    if (!item && n == 1 && imp->name && ns == NS_TYPE && !imp->absolute) {
        Tok *t = imp->path.v[0];
        Type *prim = builtin_type(t->text);
        if (prim) {
            static Item primitives[T_NEVER+1];
            item = &primitives[prim->kind];
            item->kind = PRIMITIVE;
            item->name = t->text;
            item->at = t;
        }
    }
    return item;
}

// Resolving the source of a glob may itself search other globs. Retain
// the path result until the next change to the crate's module namespace.
static Item *import_target(Scope *s, Import *imp, Namespace key) {
    if (imp->busy)
        return NULL;
    if (imp->revision != s->crate->revision) {
        imp->revision = s->crate->revision;
        imp->checked = 0;
    }
    if (!(imp->checked & (1u << key))) {
        imp->busy = true;
        imp->targets[key] = import_path(s, imp, key);
        imp->busy = false;
        if (imp->targets[key])
            imp->checked |= 1u << key;
    }
    return imp->targets[key];
}

static Item *imported(Scope *s, Import *imp, const char *name, Namespace ns) {
    if (imp->name && !eq(imp->name, name))
        return NULL;
    Item *item = import_target(s, imp, imp->name ? ns : NS_TYPE);
    if (!imp->name) {
        if (!item || !item->members)
            return NULL;
        // Children inherit access to private names via use super::*.
        // Everywhere else, only public items and re-exports are visible.
        return search_member(item->members, name, ns, !within(s, item->members));
    }
    return item;
}

typedef struct Search {
    Scope *scope;
    Namespace ns;
    const char *name;
    struct Search *outer;
} Search;

static Item *search_member(Scope *s, const char *name, Namespace ns, bool exported) {
    Map *map = ns == NS_MACRO ? &s->macros : ns == NS_VALUE ? &s->values : &s->names;
    Item *item = get(map, name);
    if (!item && ns == NS_VALUE) {
        Item *ctor = get(&s->names, name);
        if (ctor && (ctor->kind == VARIANT || ctor->kind == STRUCT) && (ctor->tuple || !ctor->fields.len))
            item = ctor;
    }
    if (exported && item && item->scope == s && !item->is_pub &&
        item->kind != VARIANT && item->kind != MACRO)
        return NULL;
    if (item || !s->imports.len)
        return item;
    static Search *current;
    for (Search *p = current; p; p = p->outer)
        if (p->scope == s && p->ns == ns && eq(p->name, name))
            return NULL;
    Search search = {s, ns, name, current};
    current = &search;
    for (int glob = 0; glob < 2; glob++) {
        for (int i = 0; i < s->imports.len; i++) {
            Import *imp = s->imports.v[i];
            if ((exported && !imp->is_pub) || (imp->name == NULL) != glob)
                continue;
            item = imported(s, imp, name, ns);
            if (item) {
                current = search.outer;
                return item;
            }
        }
    }
    current = search.outer;
    return NULL;
}

Item *lookup(Scope *scope, const char *name, Namespace ns) {
    Tok t = {.kind = IDENT, .text = name};
    return first(scope, &t, ns, false, true);
}

static bool opaque_macro(Item *item) {
    Tok *attr = attribute(item->attrs, "rustc_macro_transparency");
    if (attr && is(attr+1, "="))
        return is(attr+2, "\"opaque\"");
    return !item->legacy_macro;
}

Item *resolve(Scope *scope, Path *path, Namespace ns, int *used) {
    int n = path->parts.len;
    Tok *at = path->parts.v[0].name;
    if (used)
        *used = 0;
    if (path->base)
        return NULL;
    if (ns == NS_MACRO && n == 1 && at->exp && !path->absolute) {
        Item *m = at->exp->macro;
        Tok *export = attribute(m->attrs, "macro_export");
        if (export && is(export+1, "(") && is(export[1].inner, "local_inner_macros"))
            return member(m->scope->crate->root->members, at->text, ns);
    }
    if (at->exp && opaque_macro(at->exp->macro) && !path->absolute &&
        at->kind != CRATE_ROOT) {
        Item *local = first(scope, at, n == 1 ? ns : NS_TYPE, false, false);
        if (!local || local->at->exp != at->exp)
            scope = at->exp->macro->scope;
    }
    if (ns == NS_MACRO && n == 1 && !path->absolute) {
        for (MacroLink *l = scope->lexical; l; l = l->next)
            if (eq(l->item->name, at->text))
                return l->item;
    }
    Item *item = first(scope, at, n == 1 ? ns : NS_TYPE, path->absolute, true);
    if (!item)
        return NULL;
    for (int i = 1; i < n; i++) {
        Item *part = next(NULL, item, path->parts.v[i].name, i == n-1 ? ns : NS_TYPE);
        if (!part) {
            if (!used)
                return NULL;
            *used = i;
            return item;
        }
        item = part;
    }
    if (used)
        *used = n;
    return item;
}

static bool includes_trait(Item *alias, Item *trait, int depth) {
    if (alias == trait)
        return true;
    if (!alias || alias->kind != TRAIT || alias->members || depth > 12)
        return false;
    for (int i = 0; i < alias->bounds.len; i++) {
        Syntax *bound = alias->bounds.v[i];
        if (bound->kind == S_PATH &&
            includes_trait(resolve(alias->scope, bound->path, NS_TYPE, NULL), trait, depth+1))
            return true;
    }
    return false;
}

// Imports including "use Trait as _" and trait aliases bring methods
// into scope. Only follow public re-exports across module boundaries.
typedef VEC(Scope *) Scopes;
static bool alias_in(Scope *s, Item *trait, Scopes *seen, bool exported) {
    for (int i = 0; i < seen->len; i++)
        if (seen->v[i] == s)
            return false;
    PUSH(*seen, s);
    for (int i = 0; i < s->items.len; i++) {
        Item *def = s->items.v[i];
        if (def->kind == TRAIT && (!exported || def->is_pub) && includes_trait(def, trait, 0))
            return true;
    }
    for (int i = 0; i < s->imports.len; i++) {
        Import *imp = s->imports.v[i];
        if (exported && !imp->is_pub)
            continue;
        Item *target = import_target(s, imp, NS_TYPE);
        if (imp->name) {
            if (includes_trait(target, trait, 0))
                return true;
        } else if (target && target->members) {
            if (alias_in(target->members, trait, seen, !within(s, target->members)))
                return true;
        }
    }
    return false;
}

bool trait_alias(Scope *s, Item *trait) {
    Scope *local[16];
    Scopes seen = {.v=local, .cap=16};
    for (; s; s = s->parent) {
        if (alias_in(s, trait, &seen, false))
            return true;
        if (s->owner && s->owner->kind == MOD)
            break;
    }
    return false;
}
