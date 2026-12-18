#include "ir.h"
#include <ctype.h>

// library/proc_macro/src/bridge defines the stable boundary for a single
// release. Only repr(C) values cross it. The macros and the Rust client
// library are compiled together, then linked into the next brc executable.
typedef struct Bytes Bytes;
struct Bytes {
    unsigned char *data;
    size_t len, cap;
    Bytes (*reserve)(Bytes, size_t);
    void (*drop)(Bytes);
};
typedef struct {
    Bytes input;
    Bytes (*dispatch)(void *, Bytes);
    void *env;
    bool show_panics;
} Config;

typedef struct { Bytes (*run)(Config); } EntryPoint;
struct Client {
    const char *crate, *name;
    uint64_t kind;
    EntryPoint (*make)(void);
    const char *helpers;
};

extern const Client brc_clients[] __attribute__((weak));
Map client_attrs;

bool attribute_client(Item *m) {
    return m->client && m->client->kind == PROC_ATTR;
}

bool derive_helper(Item *m, const char *name) {
    if (!m || !m->client || m->client->kind != PROC_DERIVE)
        return false;
    for (const char *s = m->client->helpers; *s; s += strlen(s)+1)
        if (eq(name, s))
            return true;
    return false;
}

void client_table(FILE *out) {
    int n = 0;
    fprintf(out, ".section .data.rel.ro.local,\"aw\",@progbits\n"
                 ".balign 8\n.globl brc_clients\nbrc_clients:\n");
    for (int i = 0; i < crates.cap; i++) {
        Crate *c = crates.entries[i].value;
        if (!c || !get(&c->cfg, "proc_macro"))
            continue;
        Items items = c->root->members->items;
        for (int j = 0; j < items.len; j++) {
            Item *fn = items.v[j];
            if (fn->kind != FN)
                continue;
            ProcKind kind;
            Tok *a = attribute(fn->attrs, "proc_macro_derive");
            const char *name = fn->name;
            if (a) {
                kind = PROC_DERIVE;
                name = a[1].inner->text;
            } else if (attribute(fn->attrs, "proc_macro_attribute"))
                kind = PROC_ATTR;
            else if (attribute(fn->attrs, "proc_macro"))
                kind = PROC_BANG;
            else
                continue;
            const char *body = fmt("fn register() -> ::proc_macro::bridge::client::Client {"
                                   "::proc_macro::bridge::client::Client::expand%d(%s) }",
                                   kind == PROC_ATTR ? 2 : 1, fn->name);
            Scope *s = new_scope(fn->scope, NULL);
            parse_items(s, lex("<proc_macro registration>", body));
            Function *client = function(named_type(T_ITEM, s->items.v[0], (Types){0}));
            fprintf(out, ".quad .Lpc%d, .Lpm%d, %d, %s, .Lph%d\n", n, n, kind, client->sym.name, n);
            fprintf(out, ".pushsection .rodata\n.Lpc%d: .asciz %s\n.Lpm%d: .asciz %s\n",
                    n, quoted(c->name, strlen(c->name)), n, quoted(name, strlen(name)));
            fprintf(out, ".Lph%d:\n", n);
            if (a) {
                Tok *p = a[1].inner+1;
                if (take(&p, ",") && p->kind) {
                    expect(&p, "attributes");
                    Tok *t = expect(&p, "(")->inner;
                    while (t->kind) {
                        const char *helper = ident(&t)->text;
                        fprintf(out, ".asciz %s\n", quoted(helper, strlen(helper)));
                        if (t->kind)
                            expect(&t, ",");
                    }
                }
            }
            fprintf(out, ".byte 0\n.popsection\n");
            n++;
        }
    }
    if (!n)
        fatal("no procedural macros to emit");
    fprintf(out, ".quad 0\n.text\n");
}

void import_clients(Crate *c, const char *name) {
    Item *root = c->root = NEW(Item);
    root->kind = MOD;
    root->name = c->name;
    Scope *s = root->members = new_scope(NULL, root);
    s->crate = c;
    put(&crates, c->name, c);
    for (const Client *p = brc_clients; p && p->crate; p++) {
        if (!eq(p->crate, name))
            continue;
        Item *m = NEW(Item);
        m->scope = s;
        m->kind = MACRO;
        m->name = p->name;
        m->client = p;
        if (attribute_client(m))
            put(&client_attrs, m->name, m);
        put(&s->macros, m->name, m);
    }
    if (!s->macros.len)
        fatal("procedural macro crate '%s' is not linked", name);
}

// Message encodings follow bridge/rpc.rs (little endian on this target).
typedef struct { const unsigned char *p, *end; } Reader;
typedef struct {
    Tok *call;
    TokenRefs spans;
    VEC(Tokens) streams;
} Server;

static Bytes reserve(Bytes b, size_t n) {
    if (b.len > INT_MAX || n > INT_MAX-b.len)
        fatal("oversized proc macro message");
    if (b.len+n > b.cap) {
        b.cap = 2*(b.len+n);
        b.data = realloc(b.data, b.cap);
        if (!b.data)
            fatal("out of memory");
    }
    return b;
}

static void discard(Bytes b) {
    free(b.data);
}

static void write_bytes(Bytes *b, const void *p, size_t n) {
    if (n > b->cap-b->len)
        *b = b->reserve(*b, n);
    memcpy(b->data+b->len, p, n);
    b->len += n;
}

static void byte(Bytes *b, uint8_t n) {
    write_bytes(b, &n, 1);
}

static void word(Bytes *b, uint32_t n) {
    write_bytes(b, &n, 4);
}

static const unsigned char *read_bytes(Reader *r, size_t n) {
    if (n > (size_t)(r->end-r->p))
        fatal("truncated proc macro message");
    const unsigned char *p = r->p;
    r->p += n;
    return p;
}

static int read_byte(Reader *r) {
    return *read_bytes(r, 1);
}

static uint32_t read_word(Reader *r) {
    uint32_t n;
    memcpy(&n, read_bytes(r, 4), 4);
    return n;
}

static size_t read_size(Reader *r) {
    size_t n;
    memcpy(&n, read_bytes(r, 8), 8);
    return n;
}

static const char *read_string(Reader *r) {
    size_t n = read_size(r);
    return intern((const char *)read_bytes(r, n), n);
}

static unsigned handle(TokenRefs *list, Tok *t) {
    PUSH(*list, t);
    return list->len;
}

static Tok *lookup_handle(TokenRefs *list, Reader *r) {
    unsigned h = read_word(r);
    if (!h || h > (unsigned)list->len)
        fatal("invalid proc macro handle %u", h);
    return list->v[h-1];
}

static void size(Bytes *b, size_t n) {
    write_bytes(b, &n, 8);
}

static void string(Bytes *b, const char *text) {
    size_t n = strlen(text);
    size(b, n);
    write_bytes(b, text, n);
}

static uint32_t new_stream(Server *s, Tok *t) {
    Tokens list = {.v=t, .len=end_of(t)-t};
    PUSH(s->streams, list);
    return s->streams.len;
}

static Tokens *read_stream(Server *s, Reader *r) {
    unsigned h = read_word(r);
    if (!h || h > (unsigned)s->streams.len)
        error(s->call, "invalid proc macro stream %u", h);
    return &s->streams.v[h-1];
}

static Tok *stream(Server *s, Reader *r) {
    return read_stream(s, r)->v;
}

// A zero capacity denotes a borrowed, immutable stream. Concatenation
// consumes its base, so we can grow an owned stream in place.
static void extend(Tokens *list, Tok *item) {
    if (!list->cap && list->len) {
        list->cap = list->len+1;
        Tok *data = ARRAY(Tok, list->cap);
        memcpy(data, list->v, list->len * sizeof(Tok));
        list->v = data;
    }
    if (list->len && name_token(item) && is(&LAST(*list), "'") && LAST(*list).joint) {
        Tok *life = &LAST(*list);
        life->kind = LIFETIME;
        life->text = str(fmt("'%s", item->text));
        life->joint = false;
        return;
    }
    PUSH(*list, *item);
}

static unsigned span(Server *s, Tok *t) {
    return handle(&s->spans, t);
}

static Tok *read_span(Server *s, Reader *r) {
    return lookup_handle(&s->spans, r);
}

static void encode_literal(Server *s, Bytes *out, Tok *t) {
    const char *p = t->text, *suffix = NULL;
    size_t len = strlen(p);
    if (t->kind == NUMBER) {
        const char *q = p;
        bool flt = false;
        if (*p == '0' && p[1] && strchr("xbo", p[1])) {
            q += 2;
            while (*q == '_' || isdigit((unsigned char)*q) ||
                   (p[1] == 'x' && isxdigit((unsigned char)*q)))
                q++;
        } else {
            while (*q == '_' || isdigit((unsigned char)*q) || *q == '.' || *q == 'e' || *q == 'E') {
                flt |= *q == '.' || *q == 'e' || *q == 'E';
                if ((*q == 'e' || *q == 'E') && (q[1] == '+' || q[1] == '-'))
                    q++;
                q++;
            }
        }
        if (*q)
            suffix = q;
        len = q-p;
        byte(out, flt ? 3 : 2);
    } else {
        int kind = t->kind == CHARACTER ? (*p == 'b' ? 0 : 1)
                                       : *p == 'b' ? 6 : *p == 'c' ? 8 : 4;
        if (*p == 'b' || *p == 'c')
            p++;
        int hashes = 0;
        if (*p == 'r') {
            kind++;
            p++;
            while (*p == '#') {
                hashes++;
                p++;
            }
        }
        byte(out, kind);
        if (kind >= 5 && (kind & 1))
            byte(out, hashes);
        p++;
        len -= (p - t->text) + hashes + 1;
    }
    size(out, len);
    write_bytes(out, p, len);
    byte(out, !suffix);
    if (suffix)
        string(out, suffix);
    word(out, span(s, t));
}

static void encode_trees(Server *s, Bytes *out, Tok *list) {
    size_t n = 0;
    for (Tok *t = list; t->kind; t++)
        n += t->kind == LIFETIME ? 2 : 1;
    size(out, n);
    for (Tok *t = list; t->kind; t++) {
        switch (t->kind) {
        case GROUP: case FRAGMENT:
            byte(out, 0);
            byte(out, t->kind == FRAGMENT ? 3 : is(t, "(") ? 0 : is(t, "{") ? 1 : 2);
            byte(out, 0);
            word(out, new_stream(s, t->inner));
            word(out, span(s, t));
            word(out, span(s, end_of(t->inner)));
            word(out, span(s, t));
            break;
        case PUNCT:
            byte(out, 1);
            byte(out, *t->text);
            byte(out, t->joint && (t[1].kind == PUNCT || t[1].kind == LIFETIME));
            word(out, span(s, t));
            break;
        case LIFETIME:
            byte(out, 1);
            byte(out, '\'');
            byte(out, 1);
            word(out, span(s, t));
            // fall through
        case IDENT: case RAW_IDENT: case CRATE_ROOT:
            byte(out, 2);
            string(out, t->text + (t->kind == LIFETIME));
            byte(out, t->kind == RAW_IDENT);
            word(out, span(s, t));
            break;
        case STRING: case CHARACTER: case NUMBER:
            byte(out, 3);
            encode_literal(s, out, t);
            break;
        default: error(t, "unsupported proc macro input");
        }
    }
}

static Tok read_tree(Server *s, Reader *r) {
    Tok token = {0};
    Tok *loc;
    switch (read_byte(r)) {
    case 0: {
        int delim = read_byte(r);
        if (delim > 3)
            error(s->call, "invalid macro delimiter");
        token.kind = delim == 3 ? FRAGMENT : GROUP;
        const char *names[] = {"(", "{", "[", "tt"};
        token.text = str(names[delim]);
        token.inner = read_byte(r) ? end_of(s->call) : stream(s, r);
        read_span(s, r);
        read_span(s, r);
        break;
    }
    case 1: {
        char ch = read_byte(r);
        token.kind = PUNCT;
        token.text = intern(&ch, 1);
        token.joint = read_byte(r);
        break;
    }
    case 2:
        token.text = read_string(r);
        token.kind = read_byte(r) ? RAW_IDENT : IDENT;
        break;
    case 3: {
        int kind = read_byte(r);
        if (kind > 9)
            error(s->call, "invalid macro literal");
        int hashes = kind >= 5 && (kind & 1) ? read_byte(r) : 0;
        const char *symbol = read_string(r);
        const char *suffix = read_byte(r) ? "" : read_string(r);
        const char *prefix[] = {"b'", "'", "", "", "\"", "r", "b\"", "br", "c\"", "cr"};
        const char *tail = kind < 2 ? "'" : kind < 4 ? "" : "\"";
        token.kind = kind < 2 ? CHARACTER : kind < 4 ? NUMBER : STRING;
        if (kind >= 5 && (kind & 1)) {
            char hash[256] = {0};
            memset(hash, '#', hashes);
            token.text = str(fmt("%s%s\"%s\"%s%s", prefix[kind], hash, symbol, hash, suffix));
        } else {
            token.text = str(fmt("%s%s%s%s", prefix[kind], symbol, tail, suffix));
        }
        break;
    }
    default: error(s->call, "invalid macro token");
    }
    loc = read_span(s, r);
    token.file = loc->file;
    token.pos = loc->pos;
    token.exp = loc->exp;
    if (token.kind == IDENT && eq(token.text, "$crate") && loc->kind == CRATE_ROOT) {
        token.kind = CRATE_ROOT;
        token.crate = loc->crate;
    }
    return token;
}

static Tok *from_string(const char *src) {
    jmp_buf trap;
    jmp_buf *save = parse_fail;
    parse_fail = &trap;
    if (setjmp(trap)) {
        parse_fail = save;
        return NULL;
    }
    Tok *t = lex("<proc_macro>", src);
    parse_fail = save;
    return t;
}

static void diagnostic(Server *s, Reader *r, int depth) {
    if (depth > 64)
        fatal("proc macro diagnostic nesting limit exceeded");
    int level = read_byte(r);
    const char *message = read_string(r);
    Tok *loc = s->call;
    size_t n = read_size(r);
    for (size_t i = 0; i < n; i++)
        loc = read_span(s, r);
    if (level == 0)
        error(loc, "%s", message);
    note(loc, "%s", message);
    n = read_size(r);
    for (size_t i = 0; i < n; i++)
        diagnostic(s, r, depth+1);
}

static void request(Server *s, int tag, Reader *r, Bytes *out) {
    switch (tag) {
    // There is no incremental cache. Paths and environment variables
    // observed by a macro are read afresh for every compilation.
    case 0: {
        const char *key = read_string(r);
        const char *value = read_byte(r) ? NULL : read_string(r);
        const char *env = getenv(key);
        if ((!env != !value) || (env && !eq(env, value)))
            error(s->call, "environment variable '%s' changed during expansion", key);
        break;
    }
    case 1: read_string(r); break;
    case 2: case 8: { // literal_from_str, ts_from_str
        Tok *v = from_string(read_string(r));
        if (!v || (tag == 2 && (!v->kind || v[1].kind || (v->kind != NUMBER && v->kind != CHARACTER &&
                                               v->kind != STRING)))) {
            byte(out, 1);
            string(out, "invalid token stream");
        } else {
            byte(out, 0);
            if (tag == 2)
                encode_literal(s, out, v);
            else
                word(out, new_stream(s, v));
        }
        break;
    }
    case 3: diagnostic(s, r, 0); break;
    case 4: stream(s, r); break; // drop
    case 5: word(out, new_stream(s, stream(s, r))); break;
    case 6: byte(out, !stream(s, r)->kind); break;
    case 9: string(out, token_string(stream(s, r))); break;
    case 10: case 11: case 12: { // from_token_tree, concat_trees, concat_streams
        Tokens result = {0};
        if (tag != 10 && !read_byte(r))
            result = *read_stream(s, r);
        size_t n = tag == 10 ? 1 : read_size(r);
        for (size_t i = 0; i < n; i++) {
            if (tag == 12) {
                for (Tok *p = stream(s, r); p->kind; p++)
                    extend(&result, p);
            } else {
                Tok token = read_tree(s, r);
                extend(&result, &token);
            }
        }
        if (result.cap || !result.v) {
            end_tokens(&result, s->call);
            result.len--;
        }
        PUSH(s->streams, result);
        word(out, s->streams.len);
        break;
    }
    case 13: encode_trees(s, out, stream(s, r)); break;
    case 14: case 15: case 16: case 17: case 18: case 19:
    case 20: case 21: case 22: case 23: case 24: case 26: case 27: {
        Tok *t = read_span(s, r);
        int col, line = line_number(t, &col);
        switch (tag) {
        case 14: string(out, fmt("%s:%d:%d", t->file->path, line, col)); break;
        case 15:
            byte(out, !t->exp);
            if (t->exp)
                word(out, span(s, t->exp->call));
            break;
        case 16:
            while (t->exp)
                t = t->exp->call;
            word(out, span(s, t));
            break;
        case 17:
            size(out, t->pos);
            size(out, t->pos + strlen(t->text));
            break;
        case 18: case 19: word(out, span(s, t)); break;
        case 20: size(out, line); break;
        case 21: size(out, col); break;
        case 22: string(out, t->file->path); break;
        case 23:
            byte(out, 0);
            string(out, t->file->path);
            break;
        case 24: {
            Tok *other = read_span(s, r);
            byte(out, t->file != other->file);
            if (t->file == other->file)
                word(out, span(s, t));
            break;
        }
        case 26: {
            Tok *joined = NEW(Tok);
            *joined = *t;
            joined->exp = read_span(s, r)->exp;
            word(out, span(s, joined));
            break;
        }
        case 27:
            byte(out, 0);
            string(out, t->text);
            break;
        }
        break;
    }
    default: error(s->call, "unsupported proc macro request %d", tag);
    }
}

static Bytes dispatch_rpc(void *env, Bytes input) {
    Server *s = env;
    Reader r = {input.data, input.data+input.len};
    int tag = read_byte(&r);
    Bytes out = {.reserve=reserve, .drop=discard};
    byte(&out, 0); // Result::Ok
    request(s, tag, &r, &out);
    if (r.p != r.end)
        error(s->call, "trailing bytes in proc macro request %d", tag);
    input.drop(input);
    return out;
}

// Keep the returned trees. Handles, partially constructed streams and
// other RPC data have the lifetime of this invocation only.
static Tok *save_tokens(Tok *t, Tok *at) {
    int n = end_of(t)-t;
    Tok *result = ARRAY(Tok, n+1);
    for (int i = 0; i <= n; i++) {
        Tok token = t[i];
        if (token.file && eq(token.file->path, "<proc_macro>")) {
            token.file = at->file;
            token.pos = at->pos;
            token.exp = at->exp;
            token.text = str(token.text);
        }
        if (token.kind == GROUP || token.kind == FRAGMENT)
            token.inner = save_tokens(token.inner, at);
        result[i] = token;
    }
    return result;
}

Tok *run_client(Item *m, ProcKind kind, Tok *at, Tok *input, Tok *item) {
    if (m->client->kind != kind)
        error(at, "wrong invocation kind for '%s'", m->name);
    if (verbose)
        fprintf(stderr, "expanding %s::%s\n", m->client->crate, m->name);
    Arena scratch = {0}, *save = arena;
    arena = &scratch;
    Server s = {.call=at};
    Bytes buf = {.reserve=reserve, .drop=discard};
    // ExpnGlobals: def_site, call_site, mixed_site.
    for (int i = 0; i < 3; i++)
        word(&buf, handle(&s.spans, at));
    word(&buf, new_stream(&s, input));
    if (item)
        word(&buf, new_stream(&s, item));
    EntryPoint entry = m->client->make();
    Bytes output = entry.run((Config){buf, dispatch_rpc, &s, true});
    Reader r = {output.data, output.data+output.len};
    if (read_byte(&r))
        error(at, "proc macro panicked: %s", read_byte(&r) ? "(unknown)" : read_string(&r));
    Tok *result = read_byte(&r) ? end_of(input) : stream(&s, &r);
    if (r.p != r.end)
        error(at, "trailing bytes in proc macro response");
    output.drop(output);
    arena = save;
    Tok *saved = save_tokens(result, at);
    release(&scratch);
    return saved;
}
