#include "trait.h"

Map inherent, trait_methods;
static int nimpls, ntraits;

bool lang(Item *def, const char *name) {
    if (!def)
        return false;
    Tok *a = attribute(def->attrs, "lang");
    if (!a || !is(a+1, "=") || a[2].kind != STRING)
        return false;
    const char *s = a[2].text;
    size_t n = strlen(name);
    return *s == '"' && !strncmp(s+1, name, n) && s[n+1] == '"';
}

Item *language_item(Tok *at, const char *name) {
    Item *def = get(&lang_items, name);
    if (!def)
        error(at, "missing language item '%s'", name);
    return def;
}

static void index_item(Map *index, const char *key, Item *item) {
    Items *items = get(index, key);
    if (!items) {
        items = NEW(Items);
        put(index, key, items);
    }
    PUSH(*items, item);
}

static void index_methods(Map *index, Item *owner) {
    if (!owner->members)
        return;
    Items members = owner->members->items;
    for (int i = 0; i < members.len; i++) {
        Item *m = members.v[i];
        if (m->kind != FN && m->kind != CONST)
            continue;
        index_item(index, m->name, m);
    }
}

// Group impls with a named target by the resolved type's name. Blanket
// impls, aliases and structural types remain candidates for any type.
// Names only narrow the search. The usual head match checks identity.
static const char *impl_key(Item *impl) {
    if (impl->type->kind != S_PATH || impl->type->path->base)
        return "";
    Path *path = impl->type->path;
    for (int i = 0; path->parts.len == 1 && i < impl->params.len; i++)
        if (eq(path->parts.v[0].name->text, impl->params.v[i].name->text))
            return "";
    Item *target = resolve(impl->scope, path, NS_TYPE, NULL);
    if (target && (target->kind == STRUCT || target->kind == UNION || target->kind == ENUM))
        return target->name;
    return "";
}

void index_impls(void) {
    for (; ntraits < traits.len; ntraits++)
        index_methods(&trait_methods, traits.v[ntraits]);
    for (; nimpls < impls.len; nimpls++) {
        Item *impl = impls.v[nimpls];
        if (!impl->trait) {
            index_methods(&inherent, impl);
            continue;
        }
        if (impl->trait->kind != S_PATH)
            error(impl->trait->at, "unsupported impl trait syntax");
        Item *def = resolve(impl->scope, impl->trait->path, NS_TYPE, NULL);
        if (def && def->kind == TRAIT)
            index_item(&def->implementations, impl_key(impl), impl);
        if (lang(def, "coerce_unsized") && impl->type->kind == S_PATH) {
            Item *wrapper = resolve(impl->scope, impl->type->path, NS_TYPE, NULL);
            if (wrapper && wrapper->kind == STRUCT)
                wrapper->coerce_unsized = true;
        }
    }
}

Types variables(int n) {
    Types args = {0};
    for (int i = 0; i < n; i++)
        PUSH(args, var(ANY_TYPE));
    return args;
}

Types trait_args(Type *self, Type *trait) {
    Types args = {0};
    PUSH(args, self);
    for (int i = 0; i < trait->args.len; i++)
        PUSH(args, trait->args.v[i]);
    return args;
}

// Reject unrelated implementation heads before resolving their bounds.
// In particular, looking up a method on one type must not instantiate
// generic signatures belonging to other types with the same method name.
static bool head(Item *impl, Syntax *s, Type *actual) {
    actual = prune(actual);
    if (actual->kind == T_VAR && actual->restrict_to == ANY_TYPE)
        return true;
    switch (s->kind) {
    case S_REF: case S_PTR:
        return actual->kind == (s->kind == S_REF ? T_REF : T_PTR) &&
               s->mut == actual->mut && head(impl, s->inner, actual->base);
    case S_TUPLE: return actual->kind == T_TUPLE && actual->args.len == s->args.len;
    case S_SLICE: return actual->kind == T_SLICE && head(impl, s->inner, actual->base);
    case S_ARRAY: return actual->kind == T_ARRAY && head(impl, s->inner, actual->base);
    case S_FN: return actual->kind == T_FN;
    case S_DYN: return actual->kind == T_DYN;
    case S_NEVER: return actual->kind == T_NEVER;
    case S_PATH: {
        if (impl->target)
            return impl->target == actual->def;
        Path *path = s->path;
        if (path->base)
            return true;
        if (path->parts.len == 1) {
            const char *name = path->parts.v[0].name->text;
            for (int i = 0; i < impl->params.len; i++)
                if (eq(impl->params.v[i].name->text, name))
                    return true;
            Type *prim = builtin_type(name);
            if (prim)
                return compatible(prim, actual);
        }
        Item *def = resolve(impl->scope, path, NS_TYPE, NULL);
        if (def && def->kind == PRIMITIVE)
            return compatible(builtin_type(def->name), actual);
        // A block can still acquire items that shadow outer declarations.
        // Cache the resolved target only for complete, module-level impls.
        if (s == impl->type && impl->scope->owner && def && def->kind != ALIAS)
            impl->target = def;
        return def && (def->kind == ALIAS || def == actual->def);
    }
    default: return true;
    }
}

bool head_matches(Item *impl, Type *actual) {
    return head(impl, impl->type, actual);
}

static bool match_type(Type *pattern, Type *actual, Types *bindings, bool *defer) {
    pattern = prune(pattern);
    actual = prune(actual);
    if (pattern->kind == T_PARAM) {
        assert(pattern->value < (unsigned)bindings->len);
        Type **p = &bindings->v[pattern->value];
        if (!compatible(*p, actual))
            return false;
        // Repeated occurrences of a parameter can supply a more precise
        // binding, e.g. Extend<&T> for Vec<T> when the element is (_, _).
        if ((*p)->kind == T_VAR || (!concrete(*p) && concrete(actual)))
            *p = actual;
        return true;
    }
    if (actual->kind == T_VAR)
        return compatible(pattern, actual);
    if (defer && pattern->kind == T_PROJ) {
        *defer = true;
        return true;
    }
    if (pattern->kind != actual->kind || pattern->def != actual->def ||
        pattern->mut != actual->mut || pattern->args.len != actual->args.len ||
        pattern->value != actual->value)
        return false;
    if (pattern->base && (!actual->base || !match_type(pattern->base, actual->base, bindings, defer)))
        return false;
    for (int i = 0; i < pattern->args.len; i++)
        if (!match_type(pattern->args.v[i], actual->args.v[i], bindings, defer))
            return false;
    return true;
}

bool matches(Type *pattern, Type *actual, Types *bindings) {
    return match_type(pattern, actual, bindings, NULL);
}

// Bind the impl parameters before checking projections, as in
// impl<R: Try> ControlFlow<R, R::Output> or FromResidual's default.
bool match_impl(Env *env, Type *pattern, Type *actual, Types *args) {
    bool defer = false;
    if (!match_type(pattern, actual, args, &defer))
        return false;
    return !defer || compatible(normalize(env, subst(pattern, *args)), actual);
}

static Proof bound_proof(Type *actual) {
    return (Proof){.trait = actual, .rank = 1000};
}

static bool automatic(Type *self, Item *def) {
    if (lang(def, "fn_ptr_trait"))
        return self->kind == T_FN;
    if (lang(def, "tuple_trait"))
        return self->kind == T_TUPLE;
    if (fn_trait(def))
        return self->kind == T_FN || self->kind == T_ITEM || self->kind == T_CLOSURE;
    if (lang(def, "sized"))
        return self->kind != T_SLICE && self->kind != T_STR && self->kind != T_DYN;
    if (lang(def, "meta_sized") || lang(def, "pointee_sized") ||
        lang(def, "pointee_trait") || lang(def, "destruct"))
        return true;
    if (lang(def, "copy") || lang(def, "clone"))
        return self->kind == T_FN || self->kind == T_ITEM || self->kind == T_PATTERN;
    return false;
}

// More than one bound may imply the same trait with different
// parameters. Leave those parameters open for argument and result inference.
static void merge_bound(Proof *best, Proof p) {
    if (!p.rank)
        return;
    if (!best->rank)
        *best = p;
    else if (p.ambiguous || !same(best->trait, p.trait))
        best->ambiguous = true;
}

static Proof select_bound(Type *self, Type *bound, Type *trait, int depth) {
    if (depth > 12)
        return (Proof){0};
    if (compatible(bound, trait))
        return bound_proof(bound);
    Item *def = bound->def;
    if ((!def->bounds.len && !def->predicates.len) || (def->sig && def->sig->building))
        return (Proof){0};
    Env *env = &signature(def)->env;
    Proof result = {0};
    for (int i = 0; i < env->bounds.len; i++) {
        Bound b = env->bounds.v[i];
        if (!same(b.subject, env->self))
            continue;
        Type *sup = subst(b.trait, trait_args(self, bound));
        Proof p = select_bound(self, sup, trait, depth+1);
        merge_bound(&result, p);
    }
    return result;
}

// A bound on T can impose a trait bound on T::Assoc, including through
// a supertrait. Only inspect projected subjects of the right definition.
static Proof projected_bound(Type *self, Bound bound, Type *trait, int depth) {
    Item *def = bound.trait->def;
    if (depth > 12 || (!def->bounds.len && !def->predicates.len) ||
        (def->sig && def->sig->building))
        return (Proof){0};
    Env *env = &signature(def)->env;
    Types args = trait_args(bound.subject, bound.trait);
    Proof result = {0};
    for (int i = 0; i < env->bounds.len; i++) {
        Bound b = env->bounds.v[i];
        Proof proof = {0};
        if (b.subject->def == self->def && same(subst(b.subject, args), self)) {
            proof = select_bound(self, subst(b.trait, args), trait, 0);
        } else if (same(b.subject, env->self)) {
            Bound sup = {bound.subject, subst(b.trait, args), bound.at};
            proof = projected_bound(self, sup, trait, depth+1);
        }
        merge_bound(&result, proof);
    }
    return result;
}

// Is every application of A covered by B? Use the bounds from A as
// assumptions. In particular a subtrait is stronger than its supertraits.
static bool specializes(Item *a, Item *b) {
    Env *sub = &signature(a)->env, *sup = &signature(b)->env;
    Types args = variables(sup->args.len);
    if (!matches(sup->self, sub->self, &args) || !matches(sup->trait, sub->trait, &args))
        return false;
    for (int i = 0; i < sup->bounds.len; i++) {
        Bound req = sup->bounds.v[i];
        Type *target = subst(req.subject, args);
        Type *trait = subst(req.trait, args);
        bool found = false;
        for (int j = 0; j < sub->bounds.len && !found; j++) {
            Bound bound = sub->bounds.v[j];
            if (same(target, bound.subject) && select_bound(target, bound.trait, trait, 0).rank)
                found = true;
        }
        if (!found)
            return false;
    }
    return true;
}

static Proof select_depth(Env *env, Type *self, Type *trait, int depth, Item *member);

static bool relaxed_size(Syntaxes bounds) {
    for (int i = 0; i < bounds.len; i++) {
        Syntax *s = bounds.v[i];
        if (s->kind == S_PATH) {
            Tok *name = LAST(s->path->parts).name;
            if ((s->optional && is(name, "Sized")) || is(name, "MetaSized") ||
                is(name, "PointeeSized"))
                return true;
        }
    }
    return false;
}

static bool accepts_unsized(Item *impl, int i) {
    Param p = impl->params.v[i];
    if (relaxed_size(p.bounds))
        return true;
    for (int j = 0; j < impl->predicates.len; j++) {
        Predicate pred = impl->predicates.v[j];
        if (is(pred.subject->at, p.name->text) && relaxed_size(pred.bounds))
            return true;
    }
    return false;
}

// Auto traits are structural in the absence of an explicit impl. A
// recursive field may lead back to the same obligation (coinduction).
static bool structural(Env *env, Type *t, Type *trait, int depth) {
    if (t->kind <= T_NEVER || t->kind == T_FN || t->kind == T_ITEM)
        return true;
    if (t->kind == T_ARRAY || t->kind == T_SLICE || is_ptr(t) || t->kind == T_PATTERN)
        return select_depth(env, t->base, trait, depth+1, NULL).rank;
    if (t->kind == T_CLOSURE && !t->def->sig->closure)
        return true;
    if (t->kind == T_CLOSURE)
        t = subst(t->def->sig->inputs.v[0]->base, t->args);
    if (t->kind == T_TUPLE || (t->kind == T_ADT && lang(t->def, "phantom_data"))) {
        for (int i = 0; i < t->args.len; i++)
            if (!select_depth(env, t->args.v[i], trait, depth+1, NULL).rank)
                return false;
        return true;
    }
    if (t->kind != T_ADT)
        return false;
    bool variants = t->def->kind == ENUM;
    int count = variants ? t->def->members->items.len : 1;
    for (int i = 0; i < count; i++) {
        Item *def = variants ? t->def->members->items.v[i] : t->def;
        for (int j = 0; j < def->fields.len; j++) {
            Type *field = normalize(env, field_type(t, def, j));
            if (!select_depth(env, field, trait, depth+1, NULL).rank)
                return false;
        }
    }
    return true;
}

static Proof prove(Env *env, Type *self, Type *trait, int depth, Item *member) {
    self = prune(self);
    if (depth > 96)
        return (Proof){0};
    Proof bounds = {0};
    if (env) {
        if (env->trait && same(self, env->self) &&
            !(env->item && env->item->parent && env->item->parent->kind == IMPL)) {
            Proof p = select_bound(self, env->trait, trait, 0);
            merge_bound(&bounds, p);
        }
        for (int i = 0; i < env->bounds.len; i++) {
            Bound b = env->bounds.v[i];
            if (same(self, b.subject)) {
                Proof p = select_bound(self, b.trait, trait, 0);
                merge_bound(&bounds, p);
            } else if (self->kind == T_PROJ && same(self->base, b.subject)) {
                Proof p = projected_bound(self, b, trait, 0);
                merge_bound(&bounds, p);
            }
        }
    }
    if (self->kind == T_OPAQUE) {
        Env *owner = &signature(self->def)->env;
        for (int i = 0; i < owner->bounds.len; i++) {
            Bound b = owner->bounds.v[i];
            if (same(subst(b.subject, self->args), self))
                merge_bound(&bounds, select_bound(self, subst(b.trait, self->args), trait, 0));
        }
    }
    if (self->kind == T_DYN) {
        for (int i = 0; i < self->args.len; i++) {
            Type *bound = self->args.v[i];
            if (bound->kind == T_TRAIT) {
                Proof p = select_bound(self, bound, trait, 0);
                merge_bound(&bounds, p);
            }
        }
    }
    if (self->kind == T_PROJ && self->def->bounds.len) {
        Env *assoc = &signature(self->def)->env;
        Type *owner = named_type(T_TRAIT, self->def->parent, self->args);
        Types args = trait_args(self->base, owner);
        for (int i = 0; i < assoc->bounds.len; i++) {
            Bound b = assoc->bounds.v[i];
            if (same(subst(b.subject, args), self)) {
                Proof p = select_bound(self, subst(b.trait, args), trait, 0);
                merge_bound(&bounds, p);
            }
        }
    }
    if (bounds.rank)
        return bounds;
    if ((lang(trait->def, "copy") || lang(trait->def, "clone")) &&
        (self->kind == T_CLOSURE || self->kind == T_TUPLE)) {
        Type *fields = self;
        if (self->kind == T_CLOSURE) {
            Signature *sig = self->def->sig;
            if (!sig->closure)
                return bound_proof(trait);
            fields = subst(sig->inputs.v[0]->base, self->args);
        }
        for (int i = 0; i < fields->args.len; i++)
            if (!select_depth(env, fields->args.v[i], trait, depth+1, NULL).rank)
                return (Proof){0};
        return bound_proof(trait);
    }
    if (automatic(self, trait->def))
        return bound_proof(trait);
    if (!trait->def->members) {
        Env *alias = &signature(trait->def)->env;
        Types args = trait_args(self, trait);
        for (int i = 0; i < alias->bounds.len; i++) {
            Bound b = alias->bounds.v[i];
            Type *ty = normalize(env, subst(b.subject, args));
            Type *tr = normalize(env, subst(b.trait, args));
            if (!select_depth(env, ty, tr, depth+1, NULL).rank)
                return (Proof){0};
        }
        return bound_proof(trait);
    }
    if (self->kind == T_VAR && self->restrict_to == ANY_TYPE)
        return (Proof){0};
    if (self->kind == T_ADT)
        derive(self->def, trait->def);
    Proof best = {0};
    bool multiple = false;
    bool explicit = false;
    Map *index = &trait->def->implementations;
    Items *shared = get(index, "");
    Items *named = self->kind == T_ADT ? get(index, self->def->name) : NULL;
    int n = shared ? shared->len : 0;
    int total = n + (named ? named->len : 0);
    for (int i = 0; i < total; i++) {
        Item *impl = i < n ? shared->v[i] : named->v[i-n];
        // Downstream impls cannot participate in type inference in a dependency.
        Crate *owner = impl->scope->crate;
        if (env && env->scope && env->scope->crate != owner &&
            !get(&env->scope->crate->deps, owner->name))
            continue;
        // A specialization can inherit an associated type or method
        // from a less specific impl.
        if (member && !get(member->kind == ALIAS ? &impl->members->names :
                           &impl->members->values, member->name))
            continue;
        if (!head_matches(impl, self))
            continue;
        Env *impl_env = &signature(impl)->env;
        Types args = variables(impl_env->args.len);
        // Either head can contain a projection whose parameters
        // are determined by the other, e.g. Trait<T> for Wrap<T::Item>.
        bool defer = false;
        if (!match_type(impl_env->self, self, &args, &defer) ||
            !match_type(impl_env->trait, trait, &args, &defer))
            continue;
        if (defer && (!compatible(normalize(env, subst(impl_env->self, args)), self) ||
                      !compatible(normalize(env, subst(impl_env->trait, args)), trait)))
            continue;
        explicit = true;
        bool ok = true;
        for (int j = 0; j < args.len; j++) {
            Type *arg = prune(args.v[j]);
            if ((arg->kind == T_DYN || arg->kind == T_STR || arg->kind == T_SLICE) &&
                !accepts_unsized(impl, j)) {
                ok = false;
                break;
            }
        }
        if (!ok)
            continue;
        for (int j = 0; j < impl_env->equalities.len; j++) {
            Equality eqn = impl_env->equalities.v[j];
            Type *proj = subst(eqn.lhs, args);
            if (same(proj->base, self) && proj->def->parent == trait->def)
                continue;
            Type *actual = normalize(env, proj);
            if (actual->kind == T_PROJ && eqn.rhs->kind == T_PARAM && !same(actual, proj))
                matches(eqn.rhs, actual, &args);
            if (actual->kind != T_PROJ && !match_impl(env, eqn.rhs, actual, &args)) {
                Type *expected = normalize(env, subst(eqn.rhs, args));
                if (!compatible(expected, actual)) {
                    ok = false;
                    break;
                }
            }
        }
        if (!ok)
            continue;
        for (int j = 0; j < impl_env->bounds.len; j++) {
            Bound b = impl_env->bounds.v[j];
            Type *subject = subst(b.subject, args);
            Type *requirement = subst(b.trait, args);
            if (requirement->args.len)
                requirement = normalize(env, requirement);
            if (subject->kind == T_PROJ)
                subject = normalize(env, subject);
            if (subject->kind == T_VAR ||
                (subject->kind == T_PROJ && prune(subject->base)->kind == T_VAR))
                continue;
            if (same(self, subject) && same(trait, requirement)) {
                ok = false;
                break;
            }
            Proof sub = select_depth(env, subject, requirement, depth+1, NULL);
            if (!sub.rank) {
                ok = false;
                break;
            }
        }
        if (!ok)
            continue;
        if (impl->negative)
            return (Proof){0};
        int rank = (impl_env->self->kind == T_PARAM ? 1 : 10) + impl_env->bounds.len;
        bool fallback = impl->is_default;
        for (int j = 0; j < impl->members->items.len; j++)
            fallback |= impl->members->items.v[j]->is_default;
        if (!fallback)
            rank += 200;
        if (!impl->params.len)
            rank += 100;
        Type *candidate = subst(impl_env->trait, args);
        if (best.rank) {
            Type *old = subst(signature(best.impl)->env.self, best.args);
            Type *new = subst(impl_env->self, args);
            // Extend<&T> for Vec<_> could collect references or copy the
            // items. A later use of the collection decides which.
            if (!same(best.trait, candidate) || !compatible(old, new))
                multiple = true;
        }
        if (rank == best.rank) {
            bool a = specializes(impl, best.impl);
            bool b = specializes(best.impl, impl);
            if (a == b)
                best.ambiguous = true;
            if (!a || b)
                continue;
        }
        if (rank >= best.rank)
            best = (Proof){impl, args, candidate, rank, false};
    }
    if (multiple)
        best.ambiguous = true;
    if (!explicit && trait->def->is_auto && structural(env, self, trait, depth))
        return bound_proof(trait);
    return best;
}

static Proof try_prove(Env *env, Type *self, Type *trait, int depth, Item *member);

// Deep iterator types recur both in where clauses and in associated
// type projections. Remember closed subgoals for one proof, so that
// checking each layer does not double the work of checking the next.
typedef struct {
    unsigned long query;
    Type *type, *trait;
    Proof proof;
} Memo;

static Proof select_depth(Env *env, Type *self, Type *trait, int depth, Item *member) {
    static Memo cache[1024];
    static unsigned long query;
    static int level;
    static Env *owner;
    static Arena *storage;
    if (!level) {
        query++;
        owner = env;
        storage = arena;
    }
    Memo *slot = NULL;
    if (level && !member && !trait->def->is_auto && owner == env && storage == arena &&
        concrete(self) && concrete(trait)) {
        self = intern_type(self);
        trait = intern_type(trait);
        slot = &cache[(self->id * 31 + trait->id) % 1024];
        if (slot->query == query && slot->type == self && slot->trait == trait)
            return slot->proof;
    }
    level++;
    Proof p = try_prove(env, self, trait, depth, member);
    level--;
    if (slot && p.impl && !p.ambiguous) {
        for (int i = 0; i < p.args.len; i++)
            if (!concrete(p.args.v[i]))
                return p;
        p.args.cap = p.args.len;
        *slot = (Memo){query, self, trait, p};
    }
    return p;
}

static Proof try_prove(Env *env, Type *self, Type *trait, int depth, Item *member) {
    if (!trait->def->is_auto)
        return prove(env, self, trait, depth, member);
    typedef struct Goal {
        Type *type;
        Item *trait;
        struct Goal *outer;
    } Goal;
    static Goal *active;
    for (Goal *p = active; p; p = p->outer)
        if (p->trait == trait->def && same(p->type, self))
            return bound_proof(trait);
    Goal goal = {self, trait->def, active};
    active = &goal;
    Proof result = prove(env, self, trait, depth, member);
    active = goal.outer;
    return result;
}

Proof select_impl(Env *env, Type *self, Type *trait) {
    return select_depth(env, self, trait, 0, NULL);
}

static Type *bound_equality(Type *t, Type *subject, Type *bound, int depth) {
    Item *def = bound->def;
    if (depth > 12 || (!def->bounds.len && !def->predicates.len) || (def->sig && def->sig->building))
        return NULL;
    Env *env = &signature(def)->env;
    Types args = trait_args(subject, bound);
    for (int i = 0; i < env->equalities.len; i++) {
        Equality eqn = env->equalities.v[i];
        if (t->def == eqn.lhs->def && same(t, subst(eqn.lhs, args)))
            return subst(eqn.rhs, args);
    }
    for (int i = 0; i < env->bounds.len; i++) {
        Bound b = env->bounds.v[i];
        if (same(b.subject, env->self)) {
            Type *ty = bound_equality(t, subject, subst(b.trait, args), depth+1);
            if (ty)
                return ty;
        }
    }
    return NULL;
}

static Item *opaque_definer(Scope *scope, const char *name) {
    for (int i = 0; i < scope->items.len; i++) {
        Item *item = scope->items.v[i];
        if (item->kind == IMPL) {
            Item *fn = opaque_definer(item->members, name);
            if (fn)
                return fn;
        }
        if (scope->owner && scope->owner->kind == IMPL && item->kind == FN &&
            item->type && item->type->kind == S_PATH) {
            Path *path = item->type->path;
            if (path->parts.len == 2 && is(path->at, "Self") && is(LAST(path->parts).name, name))
                return item;
        }
        Tok *a = attribute(item->attrs, "define_opaque");
        if (item->kind == FN && a && is(a+1, "(") && is(a[1].inner, name))
            return item;
    }
    return NULL;
}

static Type *selected_method(Env *env, Type *instance, bool required);

// A trait signature can put impl Trait inside a type constructor.
// Locate the corresponding part of the impl method's result.
static Type *opaque_field(Type *sig, Type *actual, Type *needle) {
    if (sig->kind == T_OPAQUE && sig->def == needle->def && sig->value == needle->value)
        return actual;
    if (sig->kind != actual->kind || sig->args.len != actual->args.len)
        return NULL;
    if (sig->base && actual->base) {
        Type *t = opaque_field(sig->base, actual->base, needle);
        if (t)
            return t;
    }
    for (int i = 0; i < sig->args.len; i++) {
        Type *t = opaque_field(sig->args.v[i], actual->args.v[i], needle);
        if (t)
            return t;
    }
    return NULL;
}

static Type *normalize_depth(Env *env, Type *type, int depth) {
    Type *t = prune(type);
    if (!t || depth > 64 || (t->id && t->kind != T_PROJ))
        return t;
    if (env && t->kind == T_PROJ) {
        for (int i = 0; i < env->equalities.len; i++) {
            Equality eqn = env->equalities.v[i];
            if (same(eqn.lhs, t))
                return normalize_depth(env, eqn.rhs, depth+1);
        }
    }
    Type *base = normalize_depth(env, t->base, depth+1);
    Types args = t->args;
    bool changed = base != t->base;
    for (int i = 0; i < t->args.len; i++) {
        Type *arg = normalize_depth(env, t->args.v[i], depth+1);
        if (arg != t->args.v[i]) {
            if (args.v == t->args.v) {
                args.v = ARRAY(Type *, args.len);
                memcpy(args.v, t->args.v, sizeof(Type *) * args.len);
                args.cap = args.len;
            }
            changed = true;
            args.v[i] = arg;
        }
    }
    if (changed) {
        Type *copy = NEW(Type);
        *copy = *t;
        copy->base = base;
        copy->args = args;
        t = copy;
    }
    if (t->kind == T_OPAQUE) {
        Signature *sig = signature(t->def);
        Type *hidden = sig->hidden.v[t->value];
        Item *fn = t->def;
        if (fn->parent && fn->parent->kind == TRAIT && fn->kind == FN && !fn->body) {
            // A return-position impl Trait in a trait is defined by the
            // selected method. Its generic parameters belong to the impl.
            Type *inst = named_type(T_ITEM, fn, t->args);
            Type *method = selected_method(env, inst, false);
            if (method == inst)
                return t;
            Type *field = opaque_field(sig->result, signature(method->def)->result, t);
            if (!field)
                error(fn->at, "cannot locate opaque type in implementation");
            Type *result = subst(field, method->args);
            return normalize_depth(env, result, depth+1);
        }
        if (fn->kind == ALIAS) {
            // Named opaque aliases retain their identity and parameters
            // during inference. Reveal them only at a defining use or
            // after substitution when generating a concrete instance.
            if (env && (!fn->parent || fn->parent->kind != IMPL)) {
                Tok *a = env->item ? attribute(env->item->attrs, "define_opaque") : NULL;
                if (!a || !is(a+1, "(") || !is(a[1].inner, fn->name))
                    return t;
            }
            fn = opaque_definer(fn->scope, fn->name);
            if (!fn)
                error(t->def->at, "missing defining use of opaque type '%s'", t->def->name);
        }
        if (signature(fn)->checking)
            return prune(hidden);
        check_body(fn);
        return normalize_depth(env, subst(hidden, t->args), depth+1);
    }
    if (t->kind != T_PROJ)
        return t;
    if (env) {
        for (int i = 0; i < env->equalities.len; i++) {
            Equality eqn = env->equalities.v[i];
            // Compare both sides with normalized arguments. For example
            // Fn(Self::Item) and Fn(I::Item) can be the same obligation.
            Type *lhs = eqn.lhs;
            if (lhs->base->kind == T_OPAQUE && base->kind != T_OPAQUE)
                continue;
            if (lhs->def != t->def || lhs->args.len != t->args.len ||
                !same(normalize_depth(env, lhs->base, depth+1), base))
                continue;
            bool match = true;
            for (int j = 0; j < args.len; j++)
                if (!same(normalize_depth(env, lhs->args.v[j], depth+1), args.v[j]))
                    match = false;
            if (match)
                return normalize_depth(env, eqn.rhs, depth+1);
        }
    }
    if (env) {
        for (int i = 0; i < env->bounds.len; i++) {
            Bound b = env->bounds.v[i];
            if (same(b.subject, base) || (base->kind == T_PROJ && same(b.subject, base->base))) {
                Type *value = bound_equality(t, b.subject, b.trait, 0);
                if (value)
                    return normalize_depth(env, value, depth+1);
            }
        }
    }
    if (base->kind == T_OPAQUE) {
        Env *owner = &signature(base->def)->env;
        for (int i = 0; i < owner->equalities.len; i++) {
            Equality eqn = owner->equalities.v[i];
            if (same(t, subst(eqn.lhs, base->args)))
                return normalize_depth(env, subst(eqn.rhs, base->args), depth+1);
        }
    }
    Item *assoc = t->def;
    if (base->kind == T_PROJ && base->def->bounds.len) {
        Env *owner = &signature(base->def)->env;
        Type *tr = named_type(T_TRAIT, base->def->parent, base->args);
        Types params = trait_args(base->base, tr);
        for (int i = 0; i < owner->equalities.len; i++) {
            Equality eqn = owner->equalities.v[i];
            if (same(t, subst(eqn.lhs, params)))
                return normalize_depth(env, subst(eqn.rhs, params), depth+1);
        }
        for (int i = 0; i < owner->bounds.len; i++) {
            Bound b = owner->bounds.v[i];
            if (same(base, subst(b.subject, params))) {
                Type *value = bound_equality(t, base, subst(b.trait, params), 0);
                if (value)
                    return normalize_depth(env, value, depth+1);
            }
        }
    }
    if (base->kind == T_DYN) {
        for (int i = 0; i < base->args.len; i++) {
            Type *binding = base->args.v[i];
            if (binding->kind == T_TRAIT) {
                Type *value = bound_equality(t, base, binding, 0);
                if (value)
                    return normalize_depth(env, value, depth+1);
            }
            if (binding->kind == T_BINDING && binding->def == assoc)
                return binding->base;
        }
    }
    if (lang(assoc, "fn_once_output") && base->kind != T_PARAM && base->kind != T_PROJ && base->kind != T_DYN) {
        Type *fn = callable(env, base);
        if (fn && !same(fn->base, t))
            return normalize_depth(env, fn->base, depth+1);
    }
    if (lang(assoc, "discriminant_type") && (concrete(base) || base->kind == T_ADT))
        return discriminant_type(base);
    if (lang(assoc, "metadata_type")) {
        if (base->kind == T_ADT && concrete(base))
            base = struct_tail(base);
        if (base->kind == T_SLICE || base->kind == T_STR)
            return TY(USIZE);
        if (base->kind == T_DYN) {
            Types args = {0};
            PUSH(args, base);
            return named_type(T_ADT, language_item(assoc->at, "dyn_metadata"), args);
        }
        if (concrete(base))
            return UNIT;
        return t;
    }
    // A projection carries both the parent trait arguments and the
    // associated type's own arguments. Only the former select the impl.
    int n = assoc->parent->params.len;
    Types prefix = {.v=args.v, .len=n};
    Type *trait = named_type(T_TRAIT, assoc->parent, prefix);
    if (!assoc->params.len && env && env->item && env->item->parent && env->item->parent->kind == IMPL &&
        same(base, env->self) && same(trait, env->trait)) {
        Item *def = get(&env->item->parent->members->names, assoc->name);
        if (def && !signature(def)->building)
            return normalize_depth(env, signature(def)->result, depth+1);
    }
    Proof proof = select_impl(env, base, trait);
    if (!proof.impl || proof.ambiguous)
        return t;
    if (env && !concrete(base)) {
        Type *resolved = subst(signature(proof.impl)->env.self, proof.args);
        if (compatible(base, resolved))
            unify(assoc->at, base, resolved);
    }
    Item *def = get(&proof.impl->members->names, assoc->name);
    if (!def) {
        proof = select_depth(env, base, trait, 0, assoc);
        if (proof.impl && !proof.ambiguous)
            def = get(&proof.impl->members->names, assoc->name);
    }
    Types params = proof.args;
    if (!def) {
        if (!assoc->type)
            return t;
        def = assoc;
        params = trait_args(base, trait);
    }
    for (int i = n; i < args.len; i++)
        PUSH(params, args.v[i]);
    Type *result = subst(signature(def)->result, params);
    return normalize_depth(env, result, depth+1);
}

Type *normalize(Env *env, Type *type) {
    return normalize_depth(env, type, 0);
}

// Trait calls remain symbolic during generic body checking. Once the
// arguments are concrete, choose the implementation or the default body.
static Type *selected_method(Env *env, Type *instance, bool required) {
    Item *fn = instance->def;
    Item *trait = fn->parent;
    if (!trait || trait->kind != TRAIT)
        return instance;
    int n = trait->params.len;
    Types args = instance->args;
    Type *self = args.v[0];
    Types params = {.v = args.v+1, .len = n};
    Type *tr = named_type(T_TRAIT, trait, params);
    Proof proof = select_impl(env, self, tr);
    if (!required && (!proof.impl || proof.ambiguous))
        return instance;
    if (proof.rank && !proof.impl && (lang(trait, "clone") || lang(trait, "fn_ptr_trait")))
        return instance;
    if (!proof.impl || proof.ambiguous)
        error(fn->at, "cannot select impl of '%s' for '%s'", type_name(tr), type_name(self));
    Item *method = get(&proof.impl->members->values, fn->name);
    if (!method) {
        proof = select_depth(env, self, tr, 0, fn);
        if (proof.impl && !proof.ambiguous)
            method = get(&proof.impl->members->values, fn->name);
    }
    if (!method) {
        if (!fn->body)
            error(fn->at, "missing trait method '%s'", fn->name);
        return instance;
    }
    Types concrete = proof.args;
    for (int i = n+1; i < args.len; i++)
        PUSH(concrete, args.v[i]);
    return named_type(T_ITEM, method, concrete);
}


Type *dispatch(Type *instance) {
    return intern_type(selected_method(NULL, instance, true));
}
