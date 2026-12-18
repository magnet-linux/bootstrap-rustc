#include "ir.h"
#include "check.h"

// The interpreter uses the same layouts and operations as code generation.
// Pointers are (object, byte offset) pairs. The offset lives in the bytes
// of its containing allocation, and the object is recorded as a relocation.
// No target pointer can be dereferenced as a compiler host pointer.
bool const_eval;

typedef struct {
    U128 bits;
    Symbol *object;
} Scalar;
typedef struct {
    Symbol *object;
    int offset;
} Location;

static Tok *at;

static Symbol *storage(Type *type) {
    Symbol *s = NEW(Symbol);
    s->align = align_of(type);
    s->len = size_of(type);
    s->bytes = alloc(s->len + 1);
    return s;
}

static void bounds(Location loc, int n) {
    if (!loc.object || !loc.object->bytes || loc.offset < 0 ||
        (size_t)loc.offset + n > loc.object->len)
        error(at, "invalid memory access in constant");
}

static Symbol *relocation(Location loc) {
    for (int i = 0; i < loc.object->relocs.len; i++) {
        Reloc r = loc.object->relocs.v[i];
        if (r.offset == loc.offset)
            return r.target;
    }
    return NULL;
}

static void clear(Location loc, int n) {
    Symbol *s = loc.object;
    for (int i = s->relocs.len-1; i >= 0; i--) {
        int offset = s->relocs.v[i].offset;
        if (offset < loc.offset+n && loc.offset < offset+8) {
            s->relocs.v[i] = LAST(s->relocs);
            s->relocs.len--;
        }
    }
}

static Location location(Value v) {
    if (v.kind != DIRECT && v.kind != INDIRECT)
        error(at, "expected a place in constant");
    Symbol *obj = v.slot->storage;
    if (v.kind == DIRECT)
        return (Location){obj, v.offset};
    uint64_t off;
    bounds((Location){obj, 0}, 8);
    memcpy(&off, obj->bytes, 8);
    off += v.offset;
    if (off > INT_MAX)
        error(at, "out-of-range constant pointer");
    return (Location){relocation((Location){obj,0}), off};
}

static U128 extend(U128 bits, Type *type) {
    int size = size_of(type);
    if (size > 16)
        error(at, "unsupported constant scalar '%s'", type_name(type));
    if (!size)
        return 0;
    int shift = 128-8*size;
    if (signed_int(type))
        return (I128)(bits << shift) >> shift;
    return (bits << shift) >> shift;
}

static Scalar read_value(Value v) {
    if (v.kind == ADDRESS)
        return (Scalar){0, v.symbol};
    if (v.kind == IMM)
        return (Scalar){extend(v.bits, v.type), NULL};
    Location loc = location(v);
    int size = size_of(v.type);
    if (size > 16)
        error(at, "constant scalar too wide");
    bounds(loc, size);
    U128 bits = 0;
    memcpy(&bits, loc.object->bytes + loc.offset, size);
    return (Scalar){extend(bits, v.type), size == 8 ? relocation(loc) : NULL};
}

static void store_value(Value v, Scalar val) {
    Location loc = location(v);
    int n = size_of(v.type);
    if (n > 16 || (val.object && n != 8))
        error(at, "unsupported constant store");
    bounds(loc, n);
    clear(loc, n);
    memcpy(loc.object->bytes + loc.offset, &val.bits, n);
    if (val.object)
        PUSH(loc.object->relocs, ((Reloc){loc.offset, val.object}));
}

static void copy_bytes(Location a, Location b, int n) {
    bounds(a, n);
    bounds(b, n);
    if (a.object == b.object && a.offset == b.offset)
        return;
    // Save the source relocations before overwriting a possibly
    // overlapping range of the same allocation.
    VEC(Reloc) refs = {0};
    for (int i = 0; i < b.object->relocs.len; i++) {
        Reloc r = b.object->relocs.v[i];
        if (r.offset >= b.offset && r.offset+8 <= b.offset+n) {
            r.offset += a.offset-b.offset;
            PUSH(refs, r);
        }
    }
    memmove(a.object->bytes + a.offset, b.object->bytes + b.offset, n);
    clear(a, n);
    for (int i = 0; i < refs.len; i++)
        PUSH(a.object->relocs, refs.v[i]);
}

static void copy_value(Value dst, Value src) {
    int n = size_of(dst.type);
    if (!n)
        return;
    if (src.kind == IMM || src.kind == ADDRESS) {
        store_value(dst, read_value(src));
        return;
    }
    copy_bytes(location(dst), location(src), n);
}

static void memory_op(Inst *i) {
    U128 count = read_value(i->count).bits;
    if (count > INT_MAX)
        error(at, "constant memory operation too large");
    Scalar x = read_value(i->a), y = read_value(i->b);
    if (!count) {
        if (i->dst.kind)
            store_value(i->dst, (Scalar){0});
        return;
    }
    Location a = {x.object, x.bits}, b = {y.object, y.bits};
    bounds(a, count);
    if (eq(i->op, "memset")) {
        clear(a, count);
        memset(a.object->bytes+a.offset, y.bits, count);
    } else if (eq(i->op, "memcmp")) {
        bounds(b, count);
        int r = memcmp(a.object->bytes+a.offset, b.object->bytes+b.offset, count);
        store_value(i->dst, (Scalar){r, NULL});
    } else {
        copy_bytes(a, b, count);
    }
}

static Scalar binary(Inst *i) {
    Scalar x = read_value(i->a), y = read_value(i->b);
    U128 a = x.bits, b = y.bits;
    if (floating(i->a.type))
        return (Scalar){float_binary(i, a, b), NULL};
    const char *op = i->op;
    bool sign = signed_int(i->a.type);
    if (x.object || y.object) {
        if (!y.object && (eq(op, "+") || eq(op, "-")))
            return (Scalar){eq(op, "+") ? a+b : a-b, x.object};
        if (x.object != y.object && ((!y.object && !b) || (!x.object && !a)) &&
            (eq(op, "==") || eq(op, "!=")))
            return (Scalar){eq(op, "!="), NULL};
        if (x.object != y.object)
            error(at, "unrelated pointers in constant operation");
    }
    U128 r;
    if (eq(op, "+")) r = a+b;
    else if (eq(op, "-")) r = a-b;
    else if (eq(op, "*")) r = a*b;
    else if (eq(op, "&")) r = a&b;
    else if (eq(op, "|")) r = a|b;
    else if (eq(op, "^")) r = a^b;
    else if (eq(op, "==")) r = a == b;
    else if (eq(op, "!=")) r = a != b;
    else if (eq(op, "<")) r = sign ? (I128)a < (I128)b : a < b;
    else if (eq(op, ">")) r = sign ? (I128)a > (I128)b : a > b;
    else if (eq(op, "<=")) r = sign ? (I128)a <= (I128)b : a <= b;
    else if (eq(op, ">=")) r = sign ? (I128)a >= (I128)b : a >= b;
    else if (eq(op, ">>") || eq(op, "<<")) {
        int shift = b & (size_of(i->a.type)*8-1);
        if (eq(op, "<<"))
            r = a << shift;
        else
            r = sign ? (U128)((I128)a >> shift) : a >> shift;
    } else if (eq(op, "/") || eq(op, "%")) {
        if (!b || (sign && a == (U128)1<<127 && b == (U128)-1))
            error(at, "invalid division in constant");
        if (eq(op, "/"))
            r = sign ? (U128)((I128)a / (I128)b) : a / b;
        else
            r = sign ? (U128)((I128)a % (I128)b) : a % b;
    } else {
        error(at, "unsupported constant operator '%s'", op);
    }
    return (Scalar){r, NULL};
}

static Frame *prepare(Function *fn) {
    Frame *f = lower(fn);
    for (int i = 0; i < f->slots.len; i++) {
        Slot *slot = f->slots.v[i];
        slot->storage = storage(slot->type);
    }
    return f;
}

static void evaluate(Frame *f, int depth) {
    if (depth > 256)
        error(at, "constant recursion limit exceeded");
    int *labels = ARRAY(int, f->labels+1);
    for (int n = 0; n < f->code.len; n++)
        if (f->code.v[n].code == I_LABEL)
            labels[f->code.v[n].label] = n;
    for (int pc = 0; pc < f->code.len; pc++) {
        Inst *i = &f->code.v[pc];
        at = i->at;
        switch (i->code) {
        case I_LABEL: break;
        case I_JUMP: pc = labels[i->label]; break;
        case I_JZ: case I_JNZ:
            if (!!read_value(i->a).bits == (i->code == I_JNZ))
                pc = labels[i->label];
            break;
        case I_COPY:
            copy_value(i->dst, i->a);
            break;
        case I_ADDR: {
            Location loc = location(i->a);
            store_value(i->dst, (Scalar){loc.offset, loc.object});
            break;
        }
        case I_CAST: {
            Scalar v = read_value(i->a);
            if (floating(i->a.type) || floating(i->dst.type))
                v.bits = float_cast(i, v.bits);
            store_value(i->dst, v);
            break;
        }
        case I_UNARY: {
            U128 a = read_value(i->a).bits;
            U128 r = eq(i->op, "-") ? -a : i->a.type == TY(BOOL) ? !a : ~a;
            int bits = 8*size_of(i->a.type);
            if (floating(i->a.type))
                r = a ^ ((U128)1 << (bits-1));
            if (!strncmp(i->op, "ctlz", 4) || !strncmp(i->op, "cttz", 4)) {
                r = 0;
                while (r < (unsigned)bits && !(a & ((U128)1 << (i->op[2] == 'l' ? bits-1-r : r))))
                    r++;
            } else if (eq(i->op, "bswap")) {
                r = 0;
                for (int k = 0; k < bits; k += 8)
                    r = (r << 8) | ((a >> k) & 255);
            } else if (eq(i->op, "ctpop")) {
                a &= (U128)-1 >> (128-8*size_of(i->a.type));
                r = __builtin_popcountll(a) + __builtin_popcountll(a >> 64);
            }
            store_value(i->dst, (Scalar){r, NULL});
            break;
        }
        case I_BINARY:
            store_value(i->dst, binary(i));
            break;
        case I_STATE: case I_DROP: fatal("unexpanded cleanup");
        case I_ASM: case I_X86: case I_XGETBV: case I_XMM:
            error(at, "assembly in constant");
        case I_ATOMIC: error(at, "unsupported atomic operation in constant");
        case I_MEMORY: memory_op(i); break;
        case I_CALL: {
            Symbol *sym = read_value(i->a).object;
            if (!sym || !sym->fn || sym->external)
                error(at, "unsupported external call in constant");
            Frame *callee = prepare(sym->fn);
            for (int j = 0; j < i->args.len; j++)
                copy_value(callee->inputs.v[j], i->args.v[j]);
            evaluate(callee, depth+1);
            at = i->at;
            copy_value(i->dst, callee->result);
            break;
        }
        case I_ABORT:
            error(at, "aborted during constant evaluation");
        case I_RETURN:
            return;
        }
    }
    error(at, "constant evaluation fell off end of function");
}

// Keep only the objects reachable from the result. A reference into a
// promoted constant becomes a relocation against a fresh local symbol.
static Symbol *promote(Symbol *s) {
    if (s->promoted)
        return s->promoted;
    if (s->name)
        return s;
    Symbol *out = NEW(Symbol);
    out->len = s->len;
    out->align = s->align;
    out->bytes = alloc(s->len+1);
    memcpy(out->bytes, s->bytes, s->len);
    out->name = fmt(".Lpromoted%d", data_symbols.len);
    PUSH(data_symbols, out);
    s->promoted = out;
    for (int i = 0; i < s->relocs.len; i++) {
        Reloc r = s->relocs.v[i];
        r.target = promote(r.target);
        PUSH(out->relocs, r);
    }
    return out;
}

Symbol *global_object(Type *instance) {
    instance = dispatch(instance);
    Item *item = instance->def;
    if (instance->object) {
        if (instance->object->evaluating && item->kind != STATIC)
            error(item->at, "recursive constant initializer");
        return instance->object;
    }
    Arena *saved = arena;
    arena = &permanent;
    Symbol *sym = instance->object = NEW(Symbol);
    sym->tls = attribute(item->attrs, "thread_local") != NULL;
    const char *section = attr_string(item->attrs, "link_section");
    if (section) {
        const char *prefix = ".init_array.";
        size_t n = strlen(prefix);
        if (sym->tls || strncmp(section, prefix, n) || !section[n] ||
            section[n + strspn(section+n, "0123456789")] ||
            signature(item)->result->kind != T_FN)
            error(item->at, "unsupported static section '%s'", section);
        sym->section = section;
    }
    const char *linkage = attr_string(item->attrs, "linkage");
    if (linkage && (!item->is_extern || !eq(linkage, "extern_weak")))
        error(item->at, "unsupported static linkage '%s'", linkage);
    if (item->is_extern) {
        sym->name = link_name(item);
        sym->external = true;
        if (linkage) {
            Symbol *target = sym;
            target->weak = true;
            sym = instance->object = NEW(Symbol);
            sym->name = fmt(".Lweak%d", data_symbols.len);
            sym->align = sym->len = 8;
            sym->bytes = alloc(8);
            PUSH(sym->relocs, ((Reloc){0, target}));
            PUSH(data_symbols, sym);
        }
    } else {
        sym->evaluating = true;
        sym->name = fmt(".Ldata%u", instance->id);
        bool old = const_eval;
        const_eval = true;
        Arena scratch = {0};
        arena = &scratch;
        Frame *f = prepare(function(instance));
        evaluate(f, 0);
        Symbol *value = f->result.slot->storage;
        arena = &permanent;
        sym->len = value->len;
        sym->align = value->align;
        sym->bytes = alloc(sym->len+1);
        memcpy(sym->bytes, value->bytes, value->len);
        sym->writable = item->kind == STATIC;
        for (int i = 0; i < value->relocs.len; i++) {
            Reloc r = value->relocs.v[i];
            r.target = promote(r.target);
            PUSH(sym->relocs, r);
        }
        PUSH(data_symbols, sym);
        release(&scratch);
        sym->evaluating = false;
        const_eval = old;
    }
    arena = saved;
    return sym;
}

// Check an anonymous constant in the source environment. Its result
// must fit in a scalar and have no pointer relocations.
U128 eval_scalar(Env *env, Expr *expr, Type *type) {
    Signature sig = {.env = *env, .result = type, .body = expr};
    Check cx = {.env = *env, .sig = &sig, .returns = type};
    check(&cx, expr, type);
    type = mono(expr->at, type, (Types){0});
    Item def = {.kind = CONST, .at = expr->at, .sig = &sig, .name = "<constant>"};
    Type instance = {.kind = T_ITEM, .def = &def};
    Type fn_type = {.kind = T_FN, .base = type};
    Function fn = {.instance = &instance, .type = &fn_type};
    bool old = const_eval;
    const_eval = true;
    Arena scratch = {0};
    Arena *saved = arena;
    arena = &scratch;
    Frame *f = prepare(&fn);
    evaluate(f, 0);
    Scalar r = read_value(f->result);
    if (r.object)
        error(expr->at, "pointer in integer constant");
    arena = saved;
    release(&scratch);
    const_eval = old;
    return r.bits;
}
