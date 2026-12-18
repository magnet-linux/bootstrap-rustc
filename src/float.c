#include "ir.h"
#include <math.h>

// The bootstrap host and target both use IEEE binary32 and binary64.
// Constants are stored as bits, including signed zero and NaN payloads.
_Static_assert(sizeof(float) == 4 && sizeof(double) == 8, "unsupported host floats");

static uint64_t f32_bits(float x) {
    uint32_t n;
    memcpy(&n, &x, 4);
    return n;
}

static uint64_t f64_bits(double x) {
    uint64_t n;
    memcpy(&n, &x, 8);
    return n;
}

static double decode(Tok *at, Type *t, uint64_t bits) {
    if (t == TY(F32)) {
        float x;
        memcpy(&x, &bits, 4);
        return x;
    }
    if (t == TY(F64)) {
        double x;
        memcpy(&x, &bits, 8);
        return x;
    }
    error(at, "unsupported floating-point type '%s'", type_name(t));
}

Type *number_type(Tok *at) {
    const char *p = at->text;
    if (!(p[0] == '0' && p[1] && strchr("xob", p[1])) &&
        strcspn(p, ".eEf") < strcspn(p, "ui")) {
        const char *suffix = strchr(p, 'f');
        Type *t = suffix ? builtin_type(suffix) : var(FLOAT);
        if (!t || !floating(t))
            error(at, "invalid floating-point suffix");
        return t;
    }
    Type *t;
    int_literal(at, &t);
    return t;
}

const char *float_text(Tok *at) {
    Buffer b = {0};
    for (const char *p = at->text; *p && *p != 'f'; p++)
        if (*p != '_')
            PUSH(b, *p);
    return finish(&b);
}

uint64_t float_literal(Tok *at, Type *type) {
    const char *s = float_text(at);
    char *end;
    uint64_t result;
    if (type == TY(F32))
        result = f32_bits(strtof(s, &end));
    else if (type == TY(F64))
        result = f64_bits(strtod(s, &end));
    else
        error(at, "unsupported floating-point literal '%s'", at->text);
    if (end == s || *end)
        error(at, "invalid floating-point literal");
    return result;
}

// Integer conversions from Rust floats saturate and map NaN to zero.
U128 float_cast(Inst *i, U128 bits) {
    Type *from = i->a.type, *to = i->dst.type;
    if (from == to)
        return bits;
    if (integer(from)) {
        if (to == TY(F32))
            return f32_bits(signed_int(from) ? (float)(I128)bits : (float)bits);
        if (to == TY(F64))
            return f64_bits(signed_int(from) ? (double)(I128)bits : (double)bits);
    }
    double x = decode(i->at, from, bits);
    if (to == TY(F32))
        return f32_bits(x);
    if (to == TY(F64))
        return f64_bits(x);
    if (!integer(to))
        error(i->at, "unsupported floating-point cast");
    bool sign = signed_int(to);
    U128 max = ~(U128)0 >> (128 - 8*size_of(to) + sign);
    U128 min = sign ? ~max : 0;
    if (isnan(x))
        return 0;
    if (x >= (double)max + 1.0)
        return max;
    if (x <= (double)(I128)min)
        return min;
    return sign ? (U128)(I128)x : (U128)x;
}

uint64_t float_binary(Inst *i, uint64_t a, uint64_t b) {
    double x = decode(i->at, i->a.type, a);
    double y = decode(i->at, i->b.type, b);
    const char *op = i->op;
    if (eq(op, "==")) return x == y;
    if (eq(op, "!=")) return x != y;
    if (eq(op, "<"))  return x < y;
    if (eq(op, "<=")) return x <= y;
    if (eq(op, ">"))  return x > y;
    if (eq(op, ">=")) return x >= y;
    if (i->dst.type == TY(F32)) {
        float l = x, r = y;
        if (eq(op, "+")) return f32_bits(l+r);
        if (eq(op, "-")) return f32_bits(l-r);
        if (eq(op, "*")) return f32_bits(l*r);
        if (eq(op, "/")) return f32_bits(l/r);
        if (eq(op, "%")) return f32_bits(fmodf(l, r));
    } else {
        if (eq(op, "+")) return f64_bits(x+y);
        if (eq(op, "-")) return f64_bits(x-y);
        if (eq(op, "*")) return f64_bits(x*y);
        if (eq(op, "/")) return f64_bits(x/y);
        if (eq(op, "%")) return f64_bits(fmod(x, y));
    }
    error(i->at, "unsupported floating-point operation '%s'", op);
}
