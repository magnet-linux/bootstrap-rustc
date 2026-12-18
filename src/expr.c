#include "ast.h"

enum { NO_STRUCT = 1, STMT = 2 };

Expr *node(ExprKind kind, Tok *at) {
    Expr *e = NEW(Expr);
    e->kind = kind;
    e->at = at;
    return e;
}

static Expr *expr(Scope *s, Tok **p, int min, int flags);

Expr *parse_expr(Scope *s, Tok **p) {
    return expr(s, p, 1, 0);
}

Expr *parse_one(Scope *s, Tok *tokens) {
    Expr *e = parse_expr(s, &tokens);
    check_end(tokens);
    return e;
}

static void arguments(Scope *s, Expr *e, Tok *t) {
    while (t->kind) {
        bool enabled = attributes(s ? s->crate : NULL, &t, NULL, false);
        Expr *arg = parse_expr(s, &t);
        if (enabled)
            PUSH(e->args, arg);
        if (t->kind)
            expect(&t, ",");
    }
}

static Expr *aggregate(Scope *s, Tok *at) {
    Tok *t = at->inner;
    bool tuple = is(at, "(");
    Expr *e = node(tuple ? E_TUPLE : E_ARRAY, at);
    while (t->kind) {
        bool enabled = attributes(s ? s->crate : NULL, &t, NULL, false);
        Expr *arg = parse_expr(s, &t);
        if (!e->args.len && !tuple && take(&t, ";")) {
            e->kind = E_REPEAT;
            e->a = arg;
            e->b = parse_one(s, t);
            return e;
        }
        if (!t->kind && tuple && !e->args.len) {
            arg->with_block = false;
            return arg;
        }
        if (enabled)
            PUSH(e->args, arg);
        if (t->kind)
            expect(&t, ",");
    }
    return e;
}

static Expr *struct_expr(Scope *s, Expr *e, Tok *t) {
    e->kind = E_STRUCT;
    while (t->kind) {
        bool enabled = attributes(s ? s->crate : NULL, &t, NULL, false);
        if (take(&t, "..")) {
            if (t->kind)
                e->a = parse_one(s, t);
            else
                e->op = "..";
            break;
        }
        Tok *name = t;
        Expr *field = node(E_FIELD, t);
        if ((name_token(t) || t->kind == NUMBER) && is(t+1, ":") && !is(t+1, "::")) {
            t += 2;
            field->a = parse_expr(s, &t);
        } else {
            field->a = node(E_PATH, t);
            field->a->path = parse_path(&t, false);
        }
        field->name = name;
        if (enabled)
            PUSH(e->args, field);
        if (t->kind)
            expect(&t, ",");
    }
    return e;
}

static Expr *block(Scope *s, Tok **p) {
    Tok *g = expect(p, "{");
    Expr *e = parse_block(s, g, g->inner);
    e->with_block = true;
    return e;
}

static Expr *let_expr(Scope *s, Tok **p, bool conditional) {
    Expr *e = node(E_LET, expect(p, "let"));
    e->pat = parse_pattern(s, p, true);
    if (take(p, ":"))
        e->annotation = parse_type(p);
    if (take(p, "=")) {
        e->a = conditional ? expr(s, p, 5, NO_STRUCT) : parse_expr(s, p);
        if (!conditional && take(p, "else"))
            e->b = block(s, p);
    } else if (conditional) {
        error(*p, "expected '=' in let condition");
    }
    return e;
}

static Expr *control(Scope *s, Tok **p) {
    Tok *at = (*p)++;
    ExprKind k = is(at, "if") ? E_IF : is(at, "while") ? E_WHILE :
                 is(at, "for") ? E_FOR : is(at, "loop") ? E_LOOP : E_MATCH;
    Expr *e = node(k, at);
    e->with_block = true;
    e->rescope = k == E_IF && s && eq(s->crate->edition, "2024");
    if (k == E_FOR) {
        e->pat = parse_pattern(s, p, true);
        expect(p, "in");
    }
    if (k != E_LOOP)
        e->a = expr(s, p, 1, NO_STRUCT);
    if (k == E_MATCH) {
        Tok *t = expect(p, "{")->inner;
        if (!attributes(s ? s->crate : NULL, &t, NULL, true))
            error(at, "unsupported disabled match expression");
        while (t->kind) {
            bool enabled = attributes(s ? s->crate : NULL, &t, NULL, false);
            Expr *arm = node(E_ARM, t);
            arm->pat = parse_pattern(s, &t, true);
            if (take(&t, "if"))
                arm->a = parse_expr(s, &t);
            expect(&t, "=>");
            arm->b = expr(s, &t, 1, STMT);
            if (enabled)
                PUSH(e->args, arm);
            if (t->kind && !take(&t, ",") && !arm->b->with_block)
                error(t, "missing ',' after match arm");
        }
    } else {
        e->b = block(s, p);
        if (k == E_IF && take(p, "else"))
            e->c = is(*p, "if") ? control(s, p) : block(s, p);
    }
    return e;
}

static Expr *closure(Scope *s, Tok **p, int flags) {
    Expr *e = node(E_CLOSURE, *p);
    if (take(p, "move"))
        e->op = "move";
    expect(p, "|");
    while (!take(p, "|")) {
        Expr *arg = node(E_LET, *p);
        arg->pat = parse_pattern(s, p, false);
        if (take(p, ":"))
            arg->annotation = parse_type(p);
        PUSH(e->args, arg);
        if (!is(*p, "|"))
            expect(p, ",");
    }
    if (take(p, "->")) {
        e->annotation = parse_type(p);
        e->a = block(s, p);
    } else {
        e->a = expr(s, p, 1, flags & NO_STRUCT);
    }
    return e;
}

static bool absent(Tok *t, int flags) {
    return !t->kind || is(t, ",") || is(t, ";") || is(t, "=>") ||
           ((flags & NO_STRUCT) && is(t, "{"));
}

static Expr *atom(Scope *s, Tok **p, int flags) {
    if (!attributes(s ? s->crate : NULL, p, NULL, false))
        error(*p, "cfg-disabled expression in required position");
    Tok *at = *p;
    if (is(at, "builtin") && is(at+1, "#")) {
        *p += 2;
        Tok *name = ident(p);
        Tok *t = expect(p, "(")->inner;
        if (is(name, "offset_of")) {
            Expr *e = node(E_OFFSET, at);
            e->annotation = parse_type(&t);
            expect(&t, ",");
            e->tokens = t;
            return e;
        }
        if (is(name, "type_ascribe")) {
            Expr *e = node(E_ASCRIBE, at);
            e->a = parse_expr(s, &t);
            expect(&t, ",");
            e->annotation = parse_type(&t);
            check_end(t);
            return e;
        }
        error(name, "unsupported builtin '%s'", name->text);
    }
    if (at->kind == FRAGMENT && !eq(at->text, "path") && !eq(at->text, "ty")) {
        (*p)++;
        Expr *inner = parse_one(s, at->inner);
        inner->with_block = false;
        return inner;
    }
    if (at->kind == NUMBER || at->kind == STRING || at->kind == CHARACTER ||
        is(at, "true") || is(at, "false")) {
        (*p)++;
        return node(E_LITERAL, at);
    }
    if (at->kind == LIFETIME && is(at+1, ":")) {
        *p += 2;
        Expr *e = atom(s, p, flags);
        if (e->kind == E_BLOCK) {
            Expr *label = node(E_LABEL, at);
            label->a = e;
            label->with_block = true;
            e = label;
        }
        e->name = at;
        return e;
    }
    if (take(p, "(") || take(p, "["))
        return aggregate(s, at);
    if (take(p, "unsafe") || is(at, "{"))
        return block(s, p);
    if (is(at, "gen") && (is(at+1, "{") || is(at+1, "move"))) {
        (*p)++;
        Expr *e = node(E_GEN, at);
        if (take(p, "move"))
            e->op = "move";
        e->a = block(s, p);
        e->with_block = true;
        return e;
    }
    if (take(p, "yield") || (is(at, "do") && is(at+1, "yeet"))) {
        Expr *e = node(is(at, "yield") ? E_YIELD : E_YEET, at);
        if (e->kind == E_YEET)
            *p += 2;
        if (!absent(*p, flags))
            e->a = expr(s, p, 1, flags & NO_STRUCT);
        return e;
    }
    if (is(at, "const") && (is(at+1, "move") || is(at+1, "|"))) {
        (*p)++;
        return closure(s, p, flags);
    }
    if (take(p, "const") || (is(at, "try") && is(at+1, "{") && take(p, "try")) ||
        take(p, "async")) {
        Expr *e = node(is(at, "const") ? E_CONST : is(at, "try") ? E_TRY_BLOCK : E_ASYNC, at);
        if (e->kind == E_ASYNC)
            take(p, "move");
        e->a = block(s, p);
        e->with_block = true;
        return e;
    }
    if (is(at, "if") || is(at, "while") || is(at, "loop") ||
        is(at, "match") || is(at, "for"))
        return control(s, p);
    if (is(at, "let"))
        return let_expr(s, p, true);
    if (is(at, "|") || is(at, "move"))
        return closure(s, p, flags);
    if (take(p, "return") || take(p, "break") || take(p, "continue")) {
        ExprKind k = is(at, "return") ? E_RETURN : is(at, "break") ? E_BREAK : E_CONTINUE;
        Expr *e = node(k, at);
        if (k != E_RETURN && (*p)->kind == LIFETIME)
            e->name = (*p)++;
        if (k != E_CONTINUE && !absent(*p, flags))
            e->a = expr(s, p, 1, flags & NO_STRUCT);
        return e;
    }
    if (take(p, "&") || take(p, "*") || take(p, "-") || take(p, "!")) {
        Expr *e = node(E_UNARY, at);
        e->op = at->text;
        if (is(at, "&")) {
            if (is(*p, "raw") && (is(*p+1, "const") || is(*p+1, "mut"))) {
                e->op = is(*p+1, "mut") ? "&raw mut" : "&raw const";
                *p += 2;
            } else if (take(p, "mut")) {
                e->op = "&mut";
            }
        }
        e->a = expr(s, p, 14, flags & NO_STRUCT);
        return e;
    }
    Expr *e = node(E_PATH, at);
    if (at->kind == FRAGMENT && eq(at->text, "ty")) {
        Tok *inner = (*p)++->inner;
        Syntax *base = parse_type(&inner);
        check_end(inner);
        expect(p, "::");
        e->path = parse_path(p, false);
        e->path->base = base;
    } else {
        e->path = parse_path(p, false);
    }
    if (is(*p, "!") && (*p)[1].kind == GROUP) {
        (*p)++;
        Tok *g = group(p);
        e->kind = E_MACRO;
        e->tokens = g->inner;
        e->with_block = is(g, "{");
    } else if (!(flags & NO_STRUCT) && is(*p, "{")) {
        struct_expr(s, e, (*p)++->inner);
    }
    return e;
}

static Expr *postfix(Scope *s, Tok **p, Expr *lhs, int flags) {
    for (;;) {
        Tok *at = *p;
        Expr *e;
        if (take(p, "?")) {
            e = node(E_TRY, at);
        } else if (!is(at, "..") && take(p, ".")) {
            if (take(p, "await")) {
                e = node(E_AWAIT, at);
            } else if ((*p)->kind == NUMBER) {
                Tok *num = (*p)++;
                const char *q = strchr(num->text, '.');
                e = node(E_FIELD, at);
                e->name = num;
                if (q) {
                    Tok *a = NEW(Tok), *b = NEW(Tok);
                    *a = *b = *num;
                    a->text = intern(num->text, q-num->text);
                    b->text = str(q+1);
                    e->name = a;
                    e->a = lhs;
                    lhs = e;
                    e = node(E_FIELD, num);
                    e->name = b;
                }
            } else {
                e = node(E_FIELD, at);
                e->name = ident(p);
                if (take(p, "::")) {
                    e->path = NEW(Path);
                    e->path->at = e->name;
                    Segment seg = {.name = e->name};
                    generic_args(p, &seg);
                    PUSH(e->path->parts, seg);
                }
                if (is(*p, "(")) {
                    e->kind = E_METHOD;
                    arguments(s, e, (*p)++->inner);
                }
            }
        } else if ((flags & STMT) && lhs->with_block) {
            break;
        } else if (take(p, "(")) {
            e = node(E_CALL, at);
            arguments(s, e, at->inner);
        } else if (take(p, "[")) {
            e = node(E_INDEX, at);
            e->b = parse_one(s, at->inner);
        } else {
            break;
        }
        e->a = lhs;
        lhs = e;
    }
    return lhs;
}

// Longest tokens precede their prefixes. Assignments associate right.
static const struct Op { const char *name; int precedence; } ops[] = {
    {"<<=",1}, {">>=",1}, {"+=",1}, {"-=",1}, {"*=",1}, {"/=",1},
    {"%=",1}, {"^=",1}, {"&=",1}, {"|=",1}, {"..=",2}, {"..",2},
    {"||",3}, {"&&",4}, {"==",5}, {"!=",5}, {"<=",5}, {">=",5},
    {"=",1}, {"|",6}, {"^",7}, {"&",8}, {"<<",9}, {">>",9},
    {"<",5}, {">",5}, {"+",10}, {"-",10}, {"*",11}, {"/",11},
    {"%",11}, {"as",12}, {NULL,0}
};

static Expr *expr(Scope *s, Tok **p, int min, int flags) {
    Expr *lhs = NULL;
    if (!is(*p, "..")) {
        lhs = postfix(s, p, atom(s, p, flags), flags);
        if ((flags & STMT) && lhs->with_block)
            return lhs;
    }
    for (;;) {
        Tok *at = *p;
        if (is(at, "=>") || is(at, "->"))
            break;
        const struct Op *op = ops;
        while (op->name && !is(at, op->name))
            op++;
        int prec = op->precedence;
        if (prec < min && (lhs || prec != 2))
            break;
        take(p, op->name);
        Expr *e = node(prec == 2 ? E_RANGE : prec == 12 ? E_CAST : E_BINARY, at);
        e->op = op->name;
        e->a = lhs;
        if (e->kind == E_CAST)
            e->annotation = parse_cast_type(p);
        else if (prec != 2 || !absent(*p, flags))
            e->b = expr(s, p, prec + (prec != 1), flags & NO_STRUCT);
        lhs = e;
    }
    if (!lhs)
        error(*p, "expected expression");
    return lhs;
}

Expr *parse_statement(Scope *s, Tok **p) {
    if (is(*p, "super") && is(*p+1, "let")) {
        (*p)++;
        Expr *e = let_expr(s, p, false);
        e->op = "super";
        return e;
    }
    if (is(*p, "let"))
        return let_expr(s, p, false);
    if (is_item(*p)) {
        Expr *e = node(E_ITEM, *p);
        e->tokens = *p;
        *p = item_end(*p);
        return e;
    }
    return expr(s, p, 1, STMT);
}

Expr *parse_block(Scope *s, Tok *at, Tok *t) {
    Expr *e = node(E_BLOCK, at);
    Crate *crate = s ? s->crate : NULL;
    attributes(crate, &t, NULL, true);
    bool tail = false;
    while (t->kind) {
        if (take(&t, ";")) {
            tail = false;
            continue;
        }
        Tok *before = t;
        bool active = attributes(crate, &t, NULL, false);
        Expr *stmt = parse_statement(s, &t);
        bool value = false;
        if (stmt->kind == E_ITEM) {
            stmt->tokens = copy_range(before, t);
        } else if (!take(&t, ";")) {
            if ((t->kind && !stmt->with_block) || stmt->kind == E_LET)
                error(t, "expected ';' after statement");
            value = true;
        }
        if (active) {
            stmt->has_semi = !value;
            PUSH(e->args, stmt);
            tail = value;
        }
    }
    if (tail)
        e->a = e->args.v[--e->args.len];
    return e;
}
