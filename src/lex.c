#include "brc.h"
#include <ctype.h>

int line_number(Tok *t, int *column) {
    int line = 1, col = 1;
    for (const char *p = t->file->src; p < t->file->src + t->pos; p++) {
        if (*p == '\n') {
            line++;
            col = 1;
        } else if ((*p & 0xc0) != 0x80) {
            col++;
        }
    }
    if (column)
        *column = col;
    return line;
}

static bool id_start(unsigned char c) {
    return isalpha(c) || c == '_' || c >= 128;
}

static bool id_part(unsigned char c) {
    return id_start(c) || isdigit(c);
}

static const char *scan_number(const char *p) {
    if (*p == '0' && p[1] && strchr("xob", p[1])) {
        p += 2;
    } else {
        while (isdigit(*p) || *p == '_')
            p++;
        if (*p == '.' && p[1] != '.' && !id_start(p[1])) {
            p++;
            if (!isdigit(*p))
                return p;
            while (isdigit(*p) || *p == '_')
                p++;
        }
        if (*p == 'e' || *p == 'E') {
            p++;
            if (*p == '-' || *p == '+')
                p++;
        }
    }
    while (id_part(*p))
        p++;
    return p;
}

static const char *scan_literal(Tok *t, const char *p) {
    if (*p == 'b' || *p == 'c')
        p++;
    bool raw = *p == 'r';
    if (raw)
        p++;
    int hashes = 0;
    while (*p == '#') {
        hashes++;
        p++;
    }
    if (*p != '"' && *p != '\'')
        error(t, "invalid literal prefix");
    char quote = *p++;
    t->kind = quote == '"' ? STRING : CHARACTER;
    for (;;) {
        if (!*p)
            error(t, "unterminated literal");
        if (!raw && *p == '\\' && p[1]) {
            p += 2;
            continue;
        }
        if (*p++ == quote) {
            int i = 0;
            while (i < hashes && p[i] == '#')
                i++;
            if (i == hashes)
                return p + i;
        }
    }
}

static bool raw_string(const char *p) {
    if (*p++ != 'r')
        return false;
    while (*p == '#')
        p++;
    return *p == '"';
}

static const char *scan(Tok *t, const char *p) {
    if (isdigit(*p)) {
        t->kind = NUMBER;
        return scan_number(p);
    }
    if (*p == '\'' && id_start(p[1])) {
        const char *q = p + 1;
        while (id_part(*q))
            q++;
        if (*q != '\'') {
            t->kind = LIFETIME;
            return q;
        }
    }
    if (*p == '\'' || *p == '"' || raw_string(p) ||
        (*p == 'b' && p[1] == '\'') ||
        ((*p == 'b' || *p == 'c') && (p[1] == '"' || raw_string(p+1))))
        return scan_literal(t, p);

    if (id_start(*p)) {
        t->kind = IDENT;
        if (p[0] == 'r' && p[1] == '#' && id_start(p[2])) {
            t->kind = RAW_IDENT;
            p += 2;
        }
        while (id_part(*p))
            p++;
        return p;
    }
    if (!strchr("+-*/%^!&|=<>@_.,;:#$?~", *p))
        error(t, "invalid token 0x%02x", (unsigned char)*p);
    t->kind = PUNCT;
    return p+1;
}

static const char *comment(Tok *at, const char *p) {
    if (p[1] == '/')
        return p + strcspn(p, "\n");
    p += 2;
    int depth = 1;
    while (depth) {
        if (!*p)
            error(at, "unterminated block comment");
        if (*p == '/' && p[1] == '*') {
            depth++;
            p += 2;
        } else if (*p == '*' && p[1] == '/') {
            depth--;
            p += 2;
        } else {
            p++;
        }
    }
    return p;
}

// Macros see a doc attribute with a raw string literal. Choose the
// shortest delimiter that cannot close inside the comment.
static const char *doc_literal(const char *s, const char *end) {
    size_t hashes = 0;
    for (const char *p = s; p < end; p++) {
        if (*p == '"') {
            size_t n = 1 + strspn(p+1, "#");
            if (n > hashes)
                hashes = n;
        }
    }
    char *marks = alloc(hashes+1);
    memset(marks, '#', hashes);
    return fmt("r%s\"%.*s\"%s", marks, (int)(end-s), s, marks);
}

static void doc_comment(Tokens *out, Tok at, const char *s, const char *end) {
    at.kind = PUNCT;
    at.text = "#";
    PUSH(*out, at);
    if (s[2] == '!') {
        at.text = "!";
        PUSH(*out, at);
    }
    Tok *body = ARRAY(Tok, 4);
    body[0] = body[1] = body[2] = body[3] = at;
    body[0].kind = IDENT;
    body[0].text = "doc";
    body[1].text = "=";
    body[2].kind = STRING;
    body[2].text = doc_literal(s+3, s[1] == '*' ? end-2 : end);
    body[3].kind = END;
    body[3].text = "]";
    at.kind = GROUP;
    at.text = "[";
    at.inner = body;
    PUSH(*out, at);
}

static Tok *lex_group(File *file, const char **input, char close, int depth) {
    if (depth > 512)
        fatal("%s: delimiter nesting too deep", file->path);
    const char *p = *input;
    Tokens out = {0};
    for (;;) {
        while (isspace((unsigned char)*p))
            p++;
        Tok t = {.file = file, .pos = p - file->src};
        if (!*p || strchr(")]}", *p)) {
            if (*p != close) {
                if (!close)
                    error(&t, "unexpected closing '%c'", *p);
                error(&t, "expected closing '%c'", close);
            }
            t.text = close ? intern(p, 1) : "<end>";
            PUSH(out, t);
            *input = p + (close != 0);
            return out.v;
        }
        if (*p == '/' && (p[1] == '/' || p[1] == '*')) {
            const char *q = comment(&t, p);
            if (p[2] == '!' || (p[1] == p[2] && p[3] != p[1] &&
                                !(p[1] == '*' && p[3] == '/')))
                doc_comment(&out, t, p, q);
            p = q;
            continue;
        }
        if (strchr("([{", *p)) {
            t.kind = GROUP;
            t.text = intern(p, 1);
            char c = *p == '(' ? ')' : *p == '[' ? ']' : '}';
            p++;
            t.inner = lex_group(file, &p, c, depth+1);
        } else {
            const char *s = p;
            p = scan(&t, p);
            if (t.kind == RAW_IDENT)
                s += 2;
            t.text = intern(s, p - s);
        }
        t.joint = *p && !isspace((unsigned char)*p);
        PUSH(out, t);
    }
}

Tok *lex(const char *path, const char *src) {
    File *file = NEW(File);
    file->path = path;
    if (!strncmp(src, "\xef\xbb\xbf", 3))
        src += 3;
    file->src = src;
    return lex_group(file, &src, 0, 0);
}

Tok *lex_file(const char *path) {
    size_t n;
    const char *s = read_file(path, &n);
    if (memchr(s, 0, n))
        fatal("%s: unexpected NUL in source", path);
    return lex(path, s);
}

Tok *end_of(Tok *t) {
    while (t->kind)
        t++;
    return t;
}

Tok *end_tokens(Tokens *v, Tok *at) {
    Tok t = *at;
    t.kind = END;
    t.text = "<end>";
    PUSH(*v, t);
    return v->v;
}

bool name_token(Tok *t) {
    return t->kind == IDENT || t->kind == RAW_IDENT;
}

bool is(Tok *t, const char *s) {
    if (!t->kind || t->kind == RAW_IDENT || t->text[0] != *s)
        return false;
    if (t->kind != PUNCT || !s[1])
        return eq(t->text, s);
    for (; *s; s++, t++)
        if (t->kind != PUNCT || t->text[0] != *s || (s[1] && !t->joint))
            return false;
    return true;
}

bool take(Tok **p, const char *s) {
    if (!is(*p, s))
        return false;
    *p += (*p)->kind == PUNCT ? strlen(s) : 1;
    return true;
}

Tok *expect(Tok **p, const char *s) {
    Tok *t = *p;
    if (!take(p, s))
        error(t, "expected '%s', got '%s'", s, t->text);
    return t;
}

Tok *ident(Tok **p) {
    if (!name_token(*p))
        error(*p, "expected identifier, got '%s'", (*p)->text);
    return (*p)++;
}

Tok *group(Tok **p) {
    if ((*p)->kind != GROUP && (*p)->kind != FRAGMENT)
        error(*p, "expected delimited group, got '%s'", (*p)->text);
    return (*p)++;
}

static void stringify(Buffer *b, Tok *t) {
    for (; t->kind; t++) {
        if (t->kind == RAW_IDENT)
            append(b, "r#", 2);
        if (t->kind != FRAGMENT)
            append(b, t->text, strlen(t->text));
        if (t->kind == FRAGMENT || t->kind == GROUP) {
            stringify(b, t->inner);
            if (t->kind == GROUP)
                PUSH(*b, *t->text == '(' ? ')' : *t->text == '[' ? ']' : '}');
        }
        if (!t->joint && t[1].kind)
            PUSH(*b, ' ');
    }
}

const char *token_string(Tok *t) {
    Buffer b = {0};
    stringify(&b, t);
    return finish(&b);
}

static int hex(Tok *t, char c) {
    if (!isxdigit((unsigned char)c))
        error(t, "invalid hexadecimal escape");
    return c <= '9' ? c - '0' : tolower(c) - 'a' + 10;
}

static void utf8(Buffer *b, unsigned c) {
    if (c < 128) {
        PUSH(*b, c);
        return;
    }
    if (c >= 65536) {
        PUSH(*b, 0xf0 | (c >> 18));
        PUSH(*b, 0x80 | ((c >> 12) & 63));
    } else if (c >= 2048) {
        PUSH(*b, 0xe0 | (c >> 12));
    }
    if (c >= 2048)
        PUSH(*b, 0x80 | ((c >> 6) & 63));
    else
        PUSH(*b, 0xc0 | (c >> 6));
    PUSH(*b, 0x80 | (c & 63));
}

const char *unquote(Tok *t, size_t *len) {
    while (t->kind == FRAGMENT && t->inner->kind && !t->inner[1].kind)
        t = t->inner;
    if (t->kind != STRING && t->kind != CHARACTER)
        error(t, "expected a string or character literal");
    const char *p = t->text;
    bool byte = *p == 'b';
    if (byte || *p == 'c')
        p++;
    bool raw = *p == 'r';
    if (raw)
        p++;
    const char *end = p + strlen(p) - 1;
    while (*p == '#') {
        p++;
        end--;
    }
    Buffer b = {0};
    p++;
    while (p < end) {
        char c = *p++;
        if (c == '\r' && *p == '\n')
            continue;
        if (c != '\\' || raw) {
            if (byte && (unsigned char)c >= 128)
                error(t, "non-ASCII character in byte literal");
            PUSH(b, c);
            continue;
        }
        c = *p++;
        switch (c) {
        case 'n': c = '\n'; break;
        case 'r': c = '\r'; break;
        case 't': c = '\t'; break;
        case '0': c = 0; break;
        case '\\': case '"': case '\'': break;
        case 'x': {
            if (end-p < 2)
                error(t, "short hexadecimal escape");
            c = hex(t, p[0]) * 16 + hex(t, p[1]);
            if (!byte && t->text[0] != 'c' && (unsigned char)c >= 128)
                error(t, "non-ASCII hexadecimal escape");
            p += 2;
            break;
        }
        case 'u': {
            if (byte || *p++ != '{')
                error(t, "invalid Unicode escape");
            unsigned cp = 0;
            int digits = 0;
            for (; p < end && *p != '}'; p++) {
                if (*p == '_' && digits)
                    continue;
                cp = 16 * cp + hex(t, *p);
                digits++;
            }
            if (p == end || !digits || digits > 6 || cp > 0x10ffff ||
                (cp >= 0xd800 && cp <= 0xdfff))
                error(t, "invalid Unicode scalar value");
            p++;
            utf8(&b, cp);
            continue;
        }
        case '\r': case '\n':
            while (isspace((unsigned char)*p))
                p++;
            continue;
        default: error(t, "unknown escape '\\%c'", c);
        }
        PUSH(b, c);
    }
    if (len)
        *len = b.len;
    return finish(&b);
}

const char *quoted(const char *s, size_t n) {
    Buffer b = {0};
    PUSH(b, '"');
    for (size_t i = 0; i < n; i++) {
        switch (s[i]) {
        case '"': case '\\': PUSH(b, '\\'); PUSH(b, s[i]); break;
        case '\n': append(&b, "\\n", 2); break;
        case '\r': append(&b, "\\r", 2); break;
        case '\t': append(&b, "\\t", 2); break;
        case 0: append(&b, "\\0", 2); break;
        default: PUSH(b, s[i]);
        }
    }
    PUSH(b, '"');
    return finish(&b);
}

const char *quoted_bytes(const char *s, size_t n) {
    static const char digits[] = "0123456789abcdef";
    Buffer b = {0};
    append(&b, "b\"", 2);
    for (size_t i = 0; i < n; i++) {
        unsigned char byte = s[i];
        append(&b, "\\x", 2);
        PUSH(b, digits[byte >> 4]);
        PUSH(b, digits[byte & 15]);
    }
    PUSH(b, '"');
    return finish(&b);
}
