#include "check.h"
#include "trait.h"
#include <ctype.h>

// The template encoding is part of the contract between format_args!
// and core::fmt::Arguments. The library supplies all actual formatting.
typedef struct {
    const char *name;
    Expr *value;
    bool used;
} Argument;

typedef struct {
    Check *cx;
    Tok *at;
    Expr *array;
    VEC(Argument) args;
    int next, positional;
    Buffer code;
} Format;

static Tok *token(Format *f, TokenKind kind, const char *text) {
    Tok *t = NEW(Tok);
    *t = *f->at;
    t->kind = kind;
    t->text = text;
    return t;
}

static Path *path(Tok *name) {
    Path *p = NEW(Path);
    p->at = name;
    PUSH(p->parts, ((Segment){.name = name}));
    return p;
}

static Expr *ref(Expr *value) {
    Expr *arg = node(E_UNARY, value->at);
    arg->op = "&";
    arg->a = value;
    return arg;
}

static Expr *constructor_call(Format *f, const char *lang, const char *name, Expr *first) {
    Type *self = named_type(T_ADT, language_item(f->at, lang), (Types){0});
    Segment seg = {.name = token(f, IDENT, name)};
    Type *fn = inherent_method(&f->cx->env, self, &seg, -1);
    if (!fn)
        error(f->at, "missing format constructor '%s'", name);
    Expr *call = node(E_CALL, f->at);
    call->a = node(E_PATH, f->at);
    call->a->type = fn;
    call->a->item = fn->def;
    PUSH(call->args, first);
    return call;
}

static int decimal(Format *f, const char *p, const char *end) {
    int n = 0;
    for (; p < end; p++) {
        if (!isdigit((unsigned char)*p))
            error(f->at, "invalid number in format string");
        n = n*10 + *p-'0';
        if (n > UINT16_MAX)
            error(f->at, "format count too large");
    }
    return n;
}

static int argument(Format *f, const char *name, const char *end) {
    if (name == end || isdigit((unsigned char)*name)) {
        int i = name == end ? f->next++ : decimal(f, name, end);
        if (i >= f->positional)
            error(f->at, "missing format argument %d", i);
        return i;
    }
    const char *key = intern(name, end-name);
    for (int i = 0; i < f->args.len; i++)
        if (f->args.v[i].name && eq(f->args.v[i].name, key))
            return i;
    Tok *id = token(f, IDENT, key);
    Expr *value = node(E_PATH, id);
    value->path = path(id);
    PUSH(f->args, ((Argument){key, value, false}));
    return f->args.len - 1;
}

static Tok *temp_name(Format *f, int i) {
    return token(f, IDENT, fmt("<format argument %d>", i));
}

static int add(Format *f, int i, const char *method) {
    f->args.v[i].used = true;
    Expr *value = node(E_PATH, f->at);
    value->path = path(temp_name(f, i));
    Expr *arg = constructor_call(f, "format_argument", method, value);
    if (f->array->args.len == UINT16_MAX)
        error(f->at, "too many format arguments");
    PUSH(f->array->args, arg);
    return f->array->args.len - 1;
}

static void emit16(Buffer *buf, unsigned n) {
    PUSH(*buf, n & 255);
    PUSH(*buf, (n >> 8) & 255);
}

static void literal(Format *f, Buffer *piece) {
    int i = 0;
    while (i < piece->len) {
        int n = piece->len - i;
        if (n > UINT16_MAX) {
            n = UINT16_MAX;
            while ((piece->v[i+n] & 0xc0) == 0x80)
                n--;
            if (!n)
                error(f->at, "invalid UTF-8 in format literal");
        }
        if (n < 128) {
            PUSH(f->code, n);
        } else {
            PUSH(f->code, 0x80);
            emit16(&f->code, n);
        }
        append(&f->code, piece->v+i, n);
        i += n;
    }
    piece->len = 0;
}

static const char *word(const char *p) {
    while (isalnum((unsigned char)*p) || *p == '_' || (unsigned char)*p >= 128)
        p++;
    return p;
}

static int count(Format *f, const char **p, bool precision, bool *indirect) {
    const char *s = *p;
    if (precision && *s == '*') {
        (*p)++;
        *indirect = true;
        return add(f, argument(f, s, s), "from_usize");
    }
    const char *end = word(s);
    if (end != s && *end == '$') {
        *p = end+1;
        *indirect = true;
        return add(f, argument(f, s, end), "from_usize");
    }
    while (isdigit((unsigned char)**p))
        (*p)++;
    if (*p == s && !precision)
        return -1;
    return decimal(f, s, *p);
}

static const char *placeholder(Format *f, const char *p, const char *limit) {
    const char *name = p;
    const char *end = p = word(p);
    unsigned flags = 0x60000020;
    int width = -1, precision = -1;
    bool warg = false, parg = false;
    const char *method = "new_display";
    if (*p == ':') {
        p++;
        const char *q = p;
        unsigned fill = ' ';
        if (q < limit && *q != '}') {
            unsigned c = (unsigned char)*q++;
            if (c >= 128) {
                c &= c < 224 ? 31 : c < 240 ? 15 : 7;
                while ((*q & 0xc0) == 0x80)
                    c = c*64 + (*q++ & 63);
            }
            if (*q == '<' || *q == '>' || *q == '^') {
                fill = c;
                p = q;
            }
        }
        if (*p == '<' || *p == '>' || *p == '^') {
            flags = fill | ((*p == '<' ? 0u : *p == '>' ? 1u : 2u) << 29);
            p++;
        }
        if (*p == '+' || *p == '-')
            flags |= 1u << (*p++ == '+' ? 21 : 22);
        if (*p == '#') { flags |= 1u << 23; p++; }
        if (*p == '0' && p[1] != '$') { flags |= 1u << 24; p++; }
        width = count(f, &p, false, &warg);
        if (width >= 0)
            flags |= 1u << 27;
        if (*p == '.') {
            p++;
            flags |= 1u << 28;
            precision = count(f, &p, true, &parg);
        }
        if ((*p == 'x' || *p == 'X') && p[1] == '?')
            flags |= 1u << (*p++ == 'x' ? 25 : 26);
        switch (*p) {
        case '?': method = "new_debug"; p++; break;
        case 'x': method = "new_lower_hex"; p++; break;
        case 'X': method = "new_upper_hex"; p++; break;
        case 'b': method = "new_binary"; p++; break;
        case 'o': method = "new_octal"; p++; break;
        case 'p': method = "new_pointer"; p++; break;
        case 'e': method = "new_lower_exp"; p++; break;
        case 'E': method = "new_upper_exp"; p++; break;
        }
    }
    while (isspace((unsigned char)*p))
        p++;
    if (*p != '}')
        error(f->at, "unsupported format placeholder");
    int index = add(f, argument(f, name, end), method);
    int tag = 0xc8 | (flags != 0x60000020) | ((width >= 0) << 1) |
              ((precision >= 0) << 2) | (warg << 4) | (parg << 5);
    PUSH(f->code, tag);
    if (tag & 1) {
        emit16(&f->code, flags);
        emit16(&f->code, flags >> 16);
    }
    if (width >= 0)
        emit16(&f->code, width);
    if (precision >= 0)
        emit16(&f->code, precision);
    emit16(&f->code, index);
    return p+1;
}

Expr *format_args(Check *cx, Tok *at, Tok *input) {
    Tok *s = literal_arg(cx->env.scope, &input);
    if (s->kind != STRING || *s->text == 'b' || *s->text == 'c')
        error(s, "expected format string");
    Format f = {.cx = cx, .at = s, .array = node(E_ARRAY, at)};
    while (input->kind) {
        expect(&input, ",");
        if (!input->kind)
            break;
        Argument arg = {0};
        if (name_token(input) && is(input+1, "=") && !is(input+1, "==")) {
            arg.name = input->text;
            input += 2;
        }
        arg.value = parse_expr(cx->env.scope, &input);
        PUSH(f.args, arg);
    }
    f.positional = f.args.len;
    size_t n;
    const char *p = unquote(s, &n);
    const char *end = p+n;
    Buffer piece = {0};
    while (p < end) {
        char c = *p++;
        if ((c == '{' || c == '}') && *p == c)
            p++;
        else if (c == '{') {
            literal(&f, &piece);
            p = placeholder(&f, p, end);
            continue;
        } else if (c == '}') {
            error(s, "unmatched '}' in format string");
        }
        PUSH(piece, c);
    }
    if (is(at, "format_args_nl"))
        PUSH(piece, '\n');

    // Evaluate the original expressions just once, in source order.
    Expr *block = node(E_FORMAT, at);
    for (int i = 0; i < f.args.len; i++) {
        Argument a = f.args.v[i];
        if (!a.used)
            error(a.value->at, "unused format argument");
        Expr *stmt = node(E_LET, at);
        stmt->a = ref(a.value);
        stmt->pat = NEW(Pattern);
        stmt->pat->kind = P_BIND;
        stmt->pat->at = at;
        stmt->pat->path = path(temp_name(&f, i));
        PUSH(block->args, stmt);
    }
    if (!f.args.len) {
        Tok *str = token(&f, STRING, quoted(piece.v, piece.len));
        return constructor_call(&f, "format_arguments", "from_str", node(E_LITERAL, str));
    }
    literal(&f, &piece);
    PUSH(f.code, 0);
    Tok *bytes = token(&f, STRING, quoted_bytes(f.code.v, f.code.len));
    block->a = constructor_call(&f, "format_arguments", "new", node(E_LITERAL, bytes));
    PUSH(block->a->args, ref(f.array));
    return block;
}
