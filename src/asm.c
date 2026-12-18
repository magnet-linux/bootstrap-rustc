#include "check.h"

// Only integer registers are needed by the bootstrap target. Each
// operand carries the input (a), output place (b), and register class.
Type *check_asm(Check *cx, Expr *e) {
    Tok *p = e->tokens;
    Buffer code = {0};
    e->kind = E_ASM;
    e->name = NULL;
    while (p->kind == STRING) {
        const char *s = unquote(p++, NULL);
        append(&code, s, strlen(s));
        PUSH(code, '\n');
        if (p->kind)
            expect(&p, ",");
    }
    e->op = finish(&code);
    while (p->kind) {
        Tok *name = NULL;
        Tok *kind = ident(&p);
        if (take(&p, "=")) {
            name = kind;
            kind = ident(&p);
        }
        Tok *reg = expect(&p, "(")->inner;
        if (is(kind, "options")) {
            while (reg->kind) {
                if (is(reg, "noreturn"))
                    e->type = TY(NEVER);
                else if (is(reg, "att_syntax"))
                    e->name = reg;
                else if (!is(reg, "nostack") && !is(reg, "preserves_flags") &&
                         !is(reg, "nomem") && !is(reg, "readonly") && !is(reg, "pure"))
                    error(reg, "unsupported assembly option '%s'", reg->text);
                reg++;
                if (reg->kind)
                    expect(&reg, ",");
            }
        } else {
            bool in = is(kind, "in") || is(kind, "inout") || is(kind, "inlateout");
            bool out = is(kind, "out") || is(kind, "lateout") ||
                       is(kind, "inout") || is(kind, "inlateout");
            if (!in && !out)
                error(kind, "unsupported assembly operand");
            check_end(reg+1);
            Expr *arg = node(E_ASM, reg);
            arg->name = name;
            if (in) {
                arg->a = parse_expr(cx->env.scope, &p);
                check(cx, arg->a, NULL);
            }
            if (out) {
                if (in && !take(&p, "=>"))
                    arg->b = arg->a;
                else if (!take(&p, "_"))
                    arg->b = parse_expr(cx->env.scope, &p);
                if (arg->b)
                    check(cx, arg->b, NULL);
            }
            PUSH(e->args, arg);
        }
        if (p->kind)
            expect(&p, ",");
    }
    return e->type ? e->type : UNIT;
}
