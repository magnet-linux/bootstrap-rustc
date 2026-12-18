#include "ir.h"

static Value overflow(Frame *f, const char *op, Value a, Value b, Value r) {
    Type *t = a.type;
    Value zero = immediate(t, 0);
    if (*op == '*') {
        // For b != 0 the exact product must round-trip through division.
        // Avoid the one signed division that would itself overflow.
        Value flag = temp(f, TY(BOOL));
        copy(f, flag, immediate(TY(BOOL), 0));
        int done = ++f->labels;
        Value skip = operation(f, "==", b, zero, TY(BOOL));
        emit(f, (Inst){.code=I_JNZ, .a=skip, .label=done});
        if (signed_int(t)) {
            int normal = ++f->labels;
            Value minus = operation(f, "==", b, immediate(t, -1), TY(BOOL));
            emit(f, (Inst){.code=I_JZ, .a=minus, .label=normal});
            Value min = immediate(t, (U128)1 << (size_of(t)*8-1));
            copy(f, flag, operation(f, "==", a, min, TY(BOOL)));
            emit(f, (Inst){.code=I_JUMP, .label=done});
            emit(f, (Inst){.code=I_LABEL, .label=normal});
        }
        Value q = operation(f, "/", r, b, t);
        copy(f, flag, operation(f, "!=", q, a, TY(BOOL)));
        emit(f, (Inst){.code=I_LABEL, .label=done});
        return flag;
    }
    if (!signed_int(t))
        return *op == '+' ? operation(f, "<", r, a, TY(BOOL))
                          : operation(f, "<", a, b, TY(BOOL));
    // Overflow requires a change of sign from a to r. For addition
    // both inputs must have the same sign, for subtraction opposite.
    Value x = operation(f, "^", a, r, t);
    Value y = operation(f, "^", b, *op == '+' ? r : a, t);
    return operation(f, "<", operation(f, "&", x, y, t), zero, TY(BOOL));
}

void checked_arithmetic(Frame *f, const char *name, Value a, Value b, Value dst) {
    Type *t = a.type;
    bool sat = !strncmp(name, "saturating_", 11);
    const char *kind = sat ? name+11 : name;
    const char *op = !strncmp(kind, "add", 3) ? "+" : !strncmp(kind, "sub", 3) ? "-" : "*";
    Value r = operation(f, op, a, b, t);
    Value flag = overflow(f, op, a, b, r);
    copy(f, part(dst, 0, t), r);
    if (!sat) {
        Record fields = layout(dst.type)->fields;
        copy(f, part(dst, fields.fields[1].offset, TY(BOOL)), flag);
        return;
    }
    int done = ++f->labels;
    emit(f, (Inst){.code=I_JZ, .a=flag, .label=done});
    if (signed_int(t)) {
        U128 min = (U128)1 << (size_of(t)*8-1);
        copy(f, dst, immediate(t, min));
        Value negative = operation(f, "<", a, immediate(t, 0), TY(BOOL));
        emit(f, (Inst){.code=I_JNZ, .a=negative, .label=done});
        copy(f, dst, immediate(t, min-1));
    } else {
        copy(f, dst, immediate(t, *op == '+' ? -1 : 0));
    }
    emit(f, (Inst){.code=I_LABEL, .label=done});
}

static Value lane_at(Frame *f, Value base, Value index) {
    Type *elem = base.type->base;
    Value size = immediate(TY(USIZE), size_of(elem));
    Value delta = operation(f, "*", index, size, TY(USIZE));
    return indirect(f, operation(f, "+", base, delta, base.type), elem);
}

// Keeping the lanes scalar lets constant evaluation share these operations.
// Shuffles copy the original bits of each lane, including floating point.
void vector_op(Frame *f, const char *name, Values args, Value dst) {
    bool splat = eq(name, "simd_splat");
    Value a = args.v[0];
    Type *vector = splat ? dst.type : a.type;
    Record rec = layout(vector)->fields;
    if (rec.len != 1 || rec.fields[0].type->kind != T_ARRAY)
        error(f->at, "unsupported SIMD representation '%s'", type_name(vector));
    Type *array = rec.fields[0].type, *elem = array->base;
    int n = array->args.v[0]->value;
    int width = size_of(elem);
    if (n > 128 || (!integer(elem) && !(eq(name, "simd_shuffle") &&
                                        (elem == TY(F32) || elem == TY(F64)))))
        error(f->at, "unsupported SIMD lanes");
    // Hash table probes compare a group of bytes and extract its sign bits.
    // These operations map directly to baseline SSE2 instructions.
    if (!const_eval && width == 1 && n == 16 && !splat) {
        if (eq(name, "simd_bitmask") && dst.type == TY(U16)) {
            emit(f, (Inst){.code=I_XMM, .op="pmovmskb", .a=a, .dst=dst});
            return;
        }
        bool lt = eq(name, "simd_lt") && signed_int(elem);
        if ((lt || eq(name, "simd_eq")) && size_of(dst.type) == 16) {
            emit(f, (Inst){.code=I_XMM, .op=lt ? "pcmpgtb" : "pcmpeqb",
                           .a=args.v[lt], .b=args.v[!lt], .dst=dst});
            return;
        }
    }
    if (eq(name, "simd_extract")) {
        Value base = address(f, a, pointer(T_PTR, elem, false));
        copy(f, dst, lane_at(f, base, args.v[1]));
        return;
    }
    if (eq(name, "simd_insert")) {
        copy(f, dst, a);
        Value base = address(f, dst, pointer(T_PTR, elem, true));
        copy(f, lane_at(f, base, args.v[1]), args.v[2]);
        return;
    }
    if (eq(name, "simd_shuffle")) {
        Value indices = args.v[2];
        int count = size_of(indices.type) / 4;
        if (size_of(dst.type) != count * width || size_of(vector) != n * width)
            error(f->at, "unsupported shuffle layout");
        Value pair = temp(f, array_type(elem, constant(2*n)));
        copy(f, part(pair, 0, vector), a);
        copy(f, part(pair, n*width, vector), args.v[1]);
        Value base = address(f, pair, pointer(T_PTR, elem, false));
        for (int i = 0; i < count; i++) {
            Value idx = part(indices, 4*i, TY(U32));
            copy(f, part(dst, i*width, elem), lane_at(f, base, idx));
        }
        return;
    }
    if (eq(name, "simd_reduce_all") || eq(name, "simd_reduce_any")) {
        bool all = eq(name, "simd_reduce_all");
        Value accum = immediate(TY(BOOL), all);
        for (int i = 0; i < n; i++) {
            Value lane = part(a, i*width, elem);
            Value set = operation(f, "!=", lane, immediate(elem, 0), TY(BOOL));
            accum = operation(f, all ? "&" : "|", set, accum, TY(BOOL));
        }
        copy(f, dst, accum);
        return;
    }
    if (eq(name, "simd_bitmask")) {
        if (!integer(dst.type) || n > 8*size_of(dst.type))
            error(f->at, "unsupported SIMD mask type");
        Value mask = immediate(dst.type, 0);
        Value shift = immediate(TY(U32), width*8-1);
        for (int i = n-1; i >= 0; i--) {
            Value lane = part(a, i*width, elem);
            Value bit = operation(f, ">>", lane, shift, elem);
            bit = operation(f, "&", bit, immediate(elem, 1), elem);
            Value wide = temp(f, dst.type);
            emit(f, (Inst){.code=I_CAST, .a=bit, .dst=wide});
            mask = operation(f, "<<", mask, immediate(TY(U32), 1), dst.type);
            mask = operation(f, "|", mask, wide, dst.type);
        }
        copy(f, dst, mask);
        return;
    }
    const char *op = eq(name, "simd_eq") ? "==" : eq(name, "simd_ne") ? "!=" :
                     eq(name, "simd_lt") ? "<" : eq(name, "simd_gt") ? ">" :
                     eq(name, "simd_shr") ? ">>" : eq(name, "simd_shl") ? "<<" :
                     eq(name, "simd_and") ? "&" : eq(name, "simd_or") ? "|" :
                     eq(name, "simd_mul") ? "*" :
                     eq(name, "simd_add") ? "+" : eq(name, "simd_xor") ? "^" : NULL;
    if ((!splat && (!op || args.len != 2)) || size_of(dst.type) != size_of(vector))
        error(f->at, "unsupported vector intrinsic '%s'", name);
    for (int i = 0; i < n; i++) {
        Value lane = part(dst, i*width, elem);
        if (splat) {
            copy(f, lane, a);
            continue;
        }
        Value lhs = part(a, i*width, elem), rhs = part(args.v[1], i*width, elem);
        if (strchr("=!<>", op[0]) && !eq(op, "<<") && !eq(op, ">>")) {
            Value cmp = operation(f, op, lhs, rhs, TY(BOOL));
            Value bit = temp(f, elem);
            emit(f, (Inst){.code=I_CAST, .a=cmp, .dst=bit});
            copy(f, lane, operation(f, "-", bit, (Value){0}, elem));
        } else {
            copy(f, lane, operation(f, op, lhs, rhs, elem));
        }
    }
}

// stdarch declares these as extern functions. The symbol selects the
// instruction, and the caller is responsible for CPU feature detection.
void target_intrinsic(Frame *f, const char *name, Values args, Value dst) {
    if (eq(name, "llvm.x86.sse2.pause") || eq(name, "llvm.x86.avx.vzeroupper")) {
        const char *op = eq(name, "llvm.x86.sse2.pause") ? "pause" : "vzeroupper";
        emit(f, (Inst){.code=I_X86, .op=op});
        return;
    }
    if (eq(name, "llvm.x86.xgetbv")) {
        emit(f, (Inst){.code=I_XGETBV, .a=args.v[0], .dst=dst});
        return;
    }
    if (eq(name, "llvm.x86.pclmulqdq")) {
        if (args.v[2].kind != IMM)
            error(f->at, "expected immediate selector for pclmulqdq");
        emit(f, (Inst){.code=I_XMM, .a=args.v[0], .b=args.v[1], .count=args.v[2], .dst=dst});
        return;
    }
    const char *op = NULL;
    if (eq(name, "llvm.x86.ssse3.pshuf.b.128") || eq(name, "llvm.x86.avx2.pshuf.b"))
        op = "pshufb";
    if (eq(name, "llvm.x86.sse2.psad.bw"))
        op = "psadbw";
    if (eq(name, "llvm.x86.sse2.pmadd.wd"))
        op = "pmaddwd";
    if (!op || args.len != 2 || (size_of(dst.type) != 16 && size_of(dst.type) != 32))
        error(f->at, "unsupported target intrinsic '%s'", name);
    // These operations act independently on each 128-bit lane.
    for (int k = 0; k < size_of(dst.type); k += 16)
        emit(f, (Inst){.code=I_XMM, .op=op, .a=part(args.v[0], k, TY(U128)),
                       .b=part(args.v[1], k, TY(U128)), .dst=part(dst, k, TY(U128))});
}
