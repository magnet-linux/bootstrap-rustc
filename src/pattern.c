#include "ast.h"

static Pattern *pattern(PatternKind k, Tok *at) {
    Pattern *p = NEW(Pattern);
    p->kind = k;
    p->at = at;
    return p;
}

static Pattern *subpatterns(Scope *s, Pattern *pat, Tok *t) {
    while (t->kind) {
        bool active = attributes(s ? s->crate : NULL, &t, NULL, false);
        Tok *name = NULL;
        if (pat->kind == P_STRUCT && (name_token(t) || t->kind == NUMBER) &&
            is(t+1, ":") && !is(t+1, "::")) {
            name = t;
            t += 2;
        }
        Pattern *p = parse_pattern(s, &t, true);
        if (pat->kind == P_STRUCT && !name && p->kind != P_REST)
            name = p->path ? LAST(p->path->parts).name : p->at;
        p->field = name;
        if (active)
            PUSH(pat->parts, p);
        if (t->kind)
            expect(&t, ",");
    }
    return pat;
}

static Pattern *pat_atom(Scope *s, Tok **p) {
    Tok *at = *p;
    if (at->kind == FRAGMENT && !eq(at->text, "path")) {
        Tok *t = (*p)++->inner;
        Pattern *inner = parse_pattern(s, &t, true);
        check_end(t);
        return inner;
    }
    if (take(p, "_"))
        return pattern(P_WILD, at);
    if (take(p, "&")) {
        Pattern *pat = pattern(P_REF, at);
        pat->mut = take(p, "mut");
        Pattern *inner = pat_atom(s, p);
        PUSH(pat->parts, inner);
        return pat;
    }
    if (take(p, "(") || take(p, "[")) {
        PatternKind k = is(at, "(") ? P_TUPLE : P_SLICE;
        Pattern *pat = subpatterns(s, pattern(k, at), at->inner);
        if (k == P_TUPLE && pat->parts.len == 1 && !is(end_of(at->inner)-1, ",") &&
            pat->parts.v[0]->kind != P_REST)
            return pat->parts.v[0];
        return pat;
    }
    bool neg = take(p, "-");
    Tok *lit = *p;
    if (lit->kind == STRING || lit->kind == NUMBER || lit->kind == CHARACTER ||
        is(lit, "true") || is(lit, "false")) {
        (*p)++;
        Pattern *pat = pattern(P_LITERAL, at);
        pat->value = node(E_LITERAL, lit);
        if (neg) {
            Expr *e = node(E_UNARY, at);
            e->op = "-";
            e->a = pat->value;
            pat->value = e;
        }
        return pat;
    }
    if (neg)
        error(at, "expected literal after '-' in pattern");
    bool by_ref = take(p, "ref");
    bool mut = take(p, "mut");
    Path *path = parse_path(p, false);
    Pattern *pat = pattern(P_PATH, at);
    pat->path = path;
    if (take(p, "!")) {
        pat->kind = P_MACRO;
        pat->tokens = group(p)->inner;
    } else if (is(*p, "(") || is(*p, "{")) {
        pat->kind = is(*p, "{") ? P_STRUCT : P_CTOR;
        subpatterns(s, pat, (*p)++->inner);
    } else if (by_ref || mut || is(*p, "@")) {
        pat->kind = P_BIND;
        pat->by_ref = by_ref;
        pat->mut = mut;
        if (take(p, "@")) {
            Pattern *sub = parse_pattern(s, p, false);
            PUSH(pat->parts, sub);
        }
    }
    return pat;
}

static Pattern *range_pat(Scope *s, Tok **p) {
    Tok *at = *p;
    Pattern *lo = is(at, "..") ? NULL : pat_atom(s, p);
    if (!is(*p, ".."))
        return lo;
    Pattern *r = pattern(P_RANGE, at);
    r->inclusive = take(p, "..=") || take(p, "...");
    if (!r->inclusive)
        expect(p, "..");
    Tok *t = *p;
    bool end = !t->kind || is(t, ",") || is(t, "|") || is(t, "=") ||
               is(t, "if") || is(t, "in") || is(t, ":");
    if (end && !lo && !r->inclusive)
        return pattern(P_REST, at);
    Pattern *hi = end && !r->inclusive ? NULL : pat_atom(s, p);
    PUSH(r->parts, lo);
    PUSH(r->parts, hi);
    return r;
}

Pattern *parse_pattern(Scope *s, Tok **p, bool allow_or) {
    if (allow_or)
        take(p, "|");
    Pattern *first = range_pat(s, p);
    if (!allow_or || !is(*p, "|"))
        return first;
    Pattern *pat = pattern(P_OR, first->at);
    PUSH(pat->parts, first);
    while (take(p, "|")) {
        Pattern *alt = range_pat(s, p);
        PUSH(pat->parts, alt);
    }
    return pat;
}

bool rest_pattern(Pattern *p) {
    return p->kind == P_REST || (p->kind == P_BIND && p->parts.len &&
                                p->parts.v[0]->kind == P_REST);
}
