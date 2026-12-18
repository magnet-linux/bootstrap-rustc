#ifndef BRC_H
#define BRC_H

#include <assert.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <setjmp.h>
extern jmp_buf *parse_fail;
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned __int128 U128;
typedef __int128 I128;
typedef struct Symbol Symbol;
typedef struct Tok Tok;
typedef struct Item Item;
typedef struct Scope Scope;
typedef struct Crate Crate;
typedef struct Path Path;
typedef struct Syntax Syntax;
typedef struct Expr Expr;
typedef struct Pattern Pattern;
typedef struct Type Type;
typedef struct Env Env;
typedef struct Local Local;
typedef struct Signature Signature;
typedef struct Function Function;

#define PRINTF(i, j) __attribute__((format(printf, i, j)))
_Noreturn void fatal(const char *fmt, ...) PRINTF(1, 2);
_Noreturn void error(Tok *t, const char *fmt, ...) PRINTF(2, 3);
void note(Tok *t, const char *fmt, ...) PRINTF(2, 3);

// Allocation in a region. The default region lives until compiler exit.
typedef struct Block Block;
typedef struct { Block *head; } Arena;
extern Arena permanent;
extern Arena *arena;
void release(Arena *a);
void *alloc(size_t n);
#define NEW(T) ((T *)alloc(sizeof(T)))
#define ARRAY(T, n) ((T *)alloc((size_t)(n) * sizeof(T)))
#define VEC(T) struct { T *v; int len, cap; }
#define PUSH(a, x) do { \
    if ((a).len == (a).cap) \
        (a).v = grow((a).v, &(a).cap, sizeof *(a).v); \
    (a).v[(a).len++] = (x); \
} while (0)
#define LAST(a) ((a).v[(a).len-1])
void *grow(void *v, int *cap, size_t size);

typedef VEC(char) Buffer;
void append(Buffer *b, const char *s, size_t n);
const char *finish(Buffer *b);
const char *fmt(const char *format, ...) PRINTF(1, 2);
const char *intern(const char *s, size_t n);
const char *str(const char *s);
const char *read_file(const char *path, size_t *len);
const char *directory(const char *path);
#define eq(a,b) (strcmp((a), (b)) == 0)

typedef struct {
    const char *key;
    void *value;
    uint64_t hash;
} Entry;
typedef struct { Entry *entries; int len, cap; } Map;
void *get(Map *map, const char *key);
void put(Map *map, const char *key, void *value);

// Each balanced delimiter is one token containing another token stream.
// Streams end in END, located at the closing delimiter or physical EOF.
// Punctuation is stored one character at a time, e.g. a generic argument
// list can consume just the first '>' in '>>='.
typedef enum {
    END, IDENT, RAW_IDENT, LIFETIME, NUMBER, STRING, CHARACTER, PUNCT, GROUP,
    FRAGMENT, CRATE_ROOT
} TokenKind;

typedef struct {
    const char *path, *src;
    Symbol *path_symbol;
    Map locations;
} File;

typedef struct Expansion {
    Item *macro;
    Tok *call;
    struct Expansion *parent, *next;
} Expansion;

struct Tok {
    const char *text;
    File *file;
    union { Tok *inner; Crate *crate; };
    Expansion *exp;
    unsigned pos;
    TokenKind kind : 8;
    bool joint;
};

typedef VEC(Tok) Tokens;
typedef VEC(Tok *) TokenRefs;

Tok *lex(const char *path, const char *src);
Tok *lex_file(const char *path);
Tok *end_of(Tok *t);
Tok *end_tokens(Tokens *v, Tok *at);
bool is(Tok *t, const char *s);
bool take(Tok **p, const char *s);
Tok *expect(Tok **p, const char *s);
Tok *ident(Tok **p);
Tok *group(Tok **p);
bool name_token(Tok *t);
int line_number(Tok *t, int *column);
const char *token_string(Tok *t);
const char *unquote(Tok *t, size_t *len);
const char *quoted_bytes(const char *s, size_t n);
const char *quoted(const char *s, size_t n);

#endif
