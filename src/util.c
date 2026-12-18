#include "brc.h"
#include <errno.h>

_Noreturn void fatal(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    fprintf(stderr, "brc: error: ");
    vfprintf(stderr, format, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

static void diagnostic(Tok *t, const char *kind, const char *format, va_list ap) {
    if (t && t->file) {
        int col;
        int line = line_number(t, &col);
        fprintf(stderr, "%s:%d:%d: ", t->file->path, line, col);
    }
    fprintf(stderr, "%s: ", kind);
    vfprintf(stderr, format, ap);
    fprintf(stderr, "\n");
    if (!t || !t->file)
        return;
    const char *pos = t->file->src + t->pos;
    const char *start = pos;
    while (start > t->file->src && start[-1] != '\n')
        start--;
    const char *end = pos + strcspn(pos, "\n");
    if (end - start > 300)
        return;
    fprintf(stderr, "  %.*s\n  ", (int)(end - start), start);
    for (; start < pos; start++)
        if ((*start & 0xc0) != 0x80)
            fputc(*start == '\t' ? '\t' : ' ', stderr);
    fprintf(stderr, "^\n");
}

jmp_buf *parse_fail;
_Noreturn void error(Tok *t, const char *format, ...) {
    if (parse_fail)
        longjmp(*parse_fail, 1);
    va_list ap;
    va_start(ap, format);
    diagnostic(t, "error", format, ap);
    va_end(ap);
    for (int n = 0; t && t->exp && n < 8; n++) {
        t = t->exp->call;
        note(t, "in expansion of '%s'", t->text);
    }
    exit(1);
}

void note(Tok *t, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    diagnostic(t, "note", format, ap);
    va_end(ap);
}

struct Block {
    Block *next;
    size_t used, left;
    max_align_t data[];
};
Arena permanent;
Arena *arena = &permanent;

void release(Arena *a) {
    while (a->head) {
        Block *b = a->head;
        a->head = b->next;
        free(b);
    }
}

void *alloc(size_t n) {
    size_t align = _Alignof(max_align_t);
    n = (n + align - 1) & -align;
    Block *b = arena->head;
    if (!b || b->left < n) {
        size_t size = n < 65536 ? 65536 : n;
        b = calloc(1, sizeof(Block) + size);
        if (!b)
            fatal("out of memory");
        b->next = arena->head;
        b->left = size;
        arena->head = b;
    }
    void *p = (char *)b->data + b->used;
    b->left -= n;
    b->used += n;
    return p;
}

void *grow(void *v, int *cap, size_t size) {
    int n = *cap ? 2 * *cap : 4;
    void *p = alloc(size * n);
    if (*cap)
        memcpy(p, v, size * *cap);
    *cap = n;
    return p;
}

void append(Buffer *b, const char *s, size_t n) {
    while ((size_t)b->len + n > (size_t)b->cap)
        b->v = grow(b->v, &b->cap, 1);
    if (n)
        memcpy(b->v + b->len, s, n);
    b->len += n;
}

const char *finish(Buffer *b) {
    PUSH(*b, '\0');
    return b->v;
}

const char *fmt(const char *format, ...) {
    va_list ap, copy;
    va_start(ap, format);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (n < 0)
        fatal("formatting failed");
    char *s = alloc(n + 1);
    vsnprintf(s, n + 1, format, ap);
    va_end(ap);
    return s;
}

static uint64_t hash_bytes(const char *s, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (unsigned char)s[i]) * 1099511628211ULL;
    return h;
}

static Entry *find(Map *m, const char *key, size_t n, uint64_t h) {
    for (int i = h & (m->cap - 1); ; i = (i+1) & (m->cap-1)) {
        Entry *e = &m->entries[i];
        if (!e->key || (e->hash == h && !strncmp(e->key, key, n) && !e->key[n]))
            return e;
    }
}

static Entry *slot(Map *m, const char *key, size_t n) {
    if (m->len * 3 >= m->cap * 2) {
        Map old = *m;
        m->cap = old.cap ? old.cap * 2 : 8;
        m->entries = ARRAY(Entry, m->cap);
        for (int i = 0; i < old.cap; i++) {
            Entry e = old.entries[i];
            if (e.key)
                *find(m, e.key, strlen(e.key), e.hash) = e;
        }
    }
    uint64_t h = hash_bytes(key, n);
    Entry *e = find(m, key, n, h);
    if (!e->key) {
        m->len++;
        e->hash = h;
    }
    return e;
}

void *get(Map *map, const char *key) {
    if (!map->len)
        return NULL;
    size_t n = strlen(key);
    return find(map, key, n, hash_bytes(key, n))->value;
}

void put(Map *map, const char *key, void *value) {
    Entry *e = slot(map, key, strlen(key));
    e->key = key;
    e->value = value;
}

const char *intern(const char *s, size_t n) {
    static Map names;
    Arena *save = arena;
    arena = &permanent;
    Entry *e = slot(&names, s, n);
    if (!e->key) {
        char *p = alloc(n + 1);
        memcpy(p, s, n);
        e->key = p;
    }
    arena = save;
    return e->key;
}

const char *str(const char *s) {
    return intern(s, strlen(s));
}

const char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f)
        fatal("cannot open %s: %s", path, strerror(errno));
    if (fseek(f, 0, SEEK_END))
        fatal("cannot seek %s", path);
    long n = ftell(f);
    if (n < 0 || n > INT_MAX)
        fatal("invalid file size for %s", path);
    rewind(f);
    char *s = alloc(n + 1);
    if (fread(s, 1, n, f) != (size_t)n || fclose(f))
        fatal("cannot read %s", path);
    if (len)
        *len = n;
    return s;
}

const char *directory(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? intern(path, slash - path) : ".";
}
