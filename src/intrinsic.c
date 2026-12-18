#include "ir.h"

static bool valid(Type *t, bool zero) {
    if (t == TY(NEVER))
        return false;
    if (t->kind == T_ARRAY)
        return !t->args.v[0]->value || valid(t->base, zero);
    Layout *l = layout(t);
    if (zero && l->niche.count && !l->niche.first)
        return false;
    if (t->kind == T_ADT && t->def->kind == UNION)
        return true;
    if (t->kind == T_ADT && t->def->kind == ENUM) {
        for (int i = 0; i < t->def->members->items.len; i++) {
            Record *r = &l->variants[i];
            if (zero && (l->data_variant < 0 ? r->discriminant != 0 :
                         (l->data_variant == i) != (l->niche_value != 0)))
                continue;
            bool ok = true;
            for (int j = 0; j < r->len && ok; j++)
                ok = valid(r->fields[j].type, zero);
            if (ok)
                return true;
        }
        return false;
    }
    for (int i = 0; i < l->fields.len; i++)
        if (!valid(l->fields.fields[i].type, zero))
            return false;
    return true;
}

static Value usize(uint64_t n) {
    return immediate(TY(USIZE), n);
}

static Value round_up(Frame *f, Value size, Value align) {
    Value mask = operation(f, "-", align, usize(1), TY(USIZE));
    Value rounded = operation(f, "+", size, mask, TY(USIZE));
    Value inverse = operation(f, "!", mask, (Value){0}, TY(USIZE));
    return operation(f, "&", rounded, inverse, TY(USIZE));
}

// Metadata describes the last, dynamically sized field. For an object
// it points to a vtable, and for a slice it is an element count.
static Value dynamic_size(Frame *f, Type *t, Value ptr, bool align) {
    Layout *l = layout(t);
    if (!l->unsized)
        return usize(align ? l->align : l->size);
    Value meta = part(ptr, 8, TY(USIZE));
    if (t->kind == T_STR || t->kind == T_SLICE) {
        if (align)
            return usize(l->align);
        return t->kind == T_STR ? meta :
            operation(f, "*", meta, usize(size_of(t->base)), TY(USIZE));
    }
    if (t->kind == T_DYN) {
        Value table = indirect(f, meta, TY(USIZE));
        return part(table, align ? 16 : 8, TY(USIZE));
    }
    if (!l->fields.len)
        error(f->at, "unknown dynamically sized type '%s'", type_name(t));
    Member tail = l->fields.fields[l->fields.len-1];
    Value a = dynamic_size(f, tail.type, ptr, true);
    Value max = temp(f, TY(USIZE));
    copy(f, max, a);
    int skip = ++f->labels;
    Value greater = operation(f, ">=", a, usize(l->align), TY(BOOL));
    emit(f, (Inst){.code=I_JNZ, .a=greater, .label=skip});
    copy(f, max, usize(l->align));
    emit(f, (Inst){.code=I_LABEL, .label=skip});
    if (align)
        return max;
    Value offset = round_up(f, usize(tail.offset), a);
    Value len = dynamic_size(f, tail.type, ptr, false);
    Value sum = operation(f, "+", offset, len, TY(USIZE));
    return round_up(f, sum, max);
}

// A dynamically sized tail can need extra padding between the prefix
// and the data, e.g. an over-aligned value inside Arc<dyn Trait>.
Value member_place(Frame *f, Value obj, Member m) {
    if (!m.offset || !layout(m.type)->unsized || struct_tail(m.type)->kind != T_DYN)
        return part(obj, m.offset, m.type);
    Value ptr = address(f, obj, pointer(T_PTR, m.type, true));
    Value align = dynamic_size(f, m.type, ptr, true);
    Value offset = round_up(f, usize(m.offset), align);
    Value data = part(ptr, 0, TY(USIZE));
    copy(f, data, operation(f, "+", data, offset, TY(USIZE)));
    return indirect(f, ptr, m.type);
}

static bool math_call(Frame *f, const char *name, Values args, Value dst) {
    if (dst.type != TY(F32) && dst.type != TY(F64))
        return false;
    const char *suffix = dst.type == TY(F32) ? "f32" : "f64";
    const char *ops[] = {"round", "trunc", "floor", "ceil", "sqrt", "fma"};
    for (size_t i = 0; i < sizeof(ops)/sizeof(*ops); i++) {
        size_t n = strlen(ops[i]);
        if (strncmp(name, ops[i], n) || !eq(name+n, suffix))
            continue;
        if (const_eval)
            error(f->at, "unsupported constant intrinsic '%s'", name);
        Symbol *sym = NEW(Symbol);
        sym->external = true;
        sym->name = dst.type == TY(F32) ? fmt("%sf", ops[i]) : ops[i];
        Value callee = {.kind=ADDRESS, .symbol=sym, .type=new_type(T_FN, dst.type)};
        emit(f, (Inst){.code=I_CALL, .a=callee, .args=args, .dst=dst});
        return true;
    }
    return false;
}

// Handle compiler intrinsics at the call site, after instantiation. Many
// intrinsics have an ordinary Rust fallback body which we can compile.
bool intrinsic(Frame *f, Type *fn, Values args, Value dst) {
    Item *def = fn->def;
    const char *name = def->name;
    Type *t = fn->args.len ? fn->args.v[0] : NULL;
    Value a = args.len ? args.v[0] : (Value){0};
    Value b = args.len > 1 ? args.v[1] : (Value){0};
    if (eq(name, "const_eval_select")) {
        Type *chosen = args.v[const_eval ? 1 : 2].type;
        if (chosen->kind != T_ITEM || a.type->kind != T_TUPLE)
            error(f->at, "expected a tuple and two function items for const_eval_select");
        Function *target = function(chosen);
        Value callee = {.kind = ADDRESS, .symbol = &target->sym, .type = target->type};
        Inst call = {.code = I_CALL, .dst = dst, .a = callee};
        Record fields = layout(a.type)->fields;
        for (int i = 0; i < fields.len; i++) {
            Member field = fields.fields[i];
            Value arg = temp(f, field.type);
            copy(f, arg, part(a, field.offset, field.type));
            PUSH(call.args, arg);
        }
        emit(f, call);
    } else if (eq(name, "transmute") || eq(name, "transmute_unchecked")) {
        if (!a.kind || size_of(dst.type) != size_of(a.type))
            error(f->at, "transmute requires equal sizes");
        copy(f, dst, a);
    } else if (eq(name, "three_way_compare")) {
        // Ordering is repr(i8) with values -1, 0 and 1.
        Value gt = operation(f, ">", a, b, TY(BOOL));
        Value lt = operation(f, "<", a, b, TY(BOOL));
        copy(f, dst, operation(f, "-", gt, lt, TY(I8)));
    } else if (eq(name, "variant_count")) {
        if (t->kind != T_ADT || t->def->kind != ENUM)
            error(f->at, "variant_count on non-enum");
        copy(f, dst, usize(t->def->members->items.len));
    } else if (eq(name, "discriminant_value")) {
        copy(f, dst, discriminant(f, indirect(f, a, t), dst.type));
    } else if (eq(name, "type_id")) {
        // Every concrete type in this whole program has a unique interned id.
        if (size_of(dst.type) != 16)
            error(f->at, "unsupported TypeId representation");
        copy(f, dst, immediate(TY(U128), intern_type(t)->id));
    } else if (eq(name, "type_name")) {
        const char *s = type_name(t);
        Tok literal = {.kind = STRING, .text = quoted(s, strlen(s))};
        copy(f, dst, string_value(f, &literal, dst.type));
    } else if (eq(name, "caller_location")) {
        copy(f, dst, caller_location(f));
    } else if (eq(name, "ptr_metadata")) {
        if (size_of(dst.type))
            copy(f, dst, part(a, 8, dst.type));
    } else if (eq(name, "aggregate_raw_ptr")) {
        copy(f, part(dst, 0, TY(USIZE)), a);
        if (size_of(b.type))
            copy(f, part(dst, 8, b.type), b);
    } else if (eq(name, "assert_inhabited") || eq(name, "assert_zero_valid")) {
        if (!valid(t, eq(name, "assert_zero_valid")))
            emit(f, (Inst){.code=I_ABORT});
    } else if (eq(name, "needs_drop")) {
        copy(f, dst, immediate(TY(BOOL), needs_drop(t)));
    } else if (eq(name, "size_of_val") || eq(name, "align_of_val")) {
        copy(f, dst, dynamic_size(f, t, a, eq(name, "align_of_val")));
    } else if (eq(name, "size_of")) {
        copy(f, dst, immediate(TY(USIZE), size_of(t)));
    } else if (eq(name, "align_of")) {
        copy(f, dst, immediate(TY(USIZE), align_of(t)));
    } else if (!strncmp(name, "atomic_", 7)) {
        if (args.len && (size_of(t) > 8 || !size_of(t)))
            error(f->at, "unsupported atomic width");
        if (eq(name, "atomic_load"))
            copy(f, dst, indirect(f, a, t));
        else
            emit(f, (Inst){.code=I_ATOMIC, .op=name+7, .args=args, .dst=dst});
    } else if (eq(name, "read_via_copy") || eq(name, "volatile_load")) {
        copy(f, dst, indirect(f, a, t));
    } else if (eq(name, "write_box_via_move")) {
        if (!pointee(a.type) || size_of(a.type) != 8)
            error(f->at, "unsupported Box representation");
        copy(f, indirect(f, part(a, 0, TY(USIZE)), b.type), b);
        copy(f, dst, a);
    } else if (eq(name, "write_via_move") || eq(name, "volatile_store")) {
        copy(f, indirect(f, a, t), b);
    } else if (eq(name, "slice_get_unchecked")) {
        Value stride = immediate(TY(USIZE), size_of(dst.type->base));
        Value delta = operation(f, "*", b, stride, TY(USIZE));
        copy(f, dst, operation(f, "+", part(a, 0, TY(USIZE)), delta, dst.type));
    } else if (eq(name, "ptr_offset_from") || eq(name, "ptr_offset_from_unsigned")) {
        Value delta = operation(f, "-", a, b, dst.type);
        Value scale = immediate(dst.type, size_of(t));
        copy(f, dst, operation(f, "/", delta, scale, dst.type));
    } else if (eq(name, "compare_bytes") || eq(name, "raw_eq")) {
        bool raw = eq(name, "raw_eq");
        Value len = raw ? immediate(TY(USIZE), size_of(t)) : args.v[2];
        Value result = raw ? temp(f, TY(I32)) : dst;
        emit(f, (Inst){.code=I_MEMORY, .op="memcmp", .a=a, .b=b, .count=len, .dst=result});
        if (raw)
            copy(f, dst, operation(f, "==", result, immediate(TY(I32), 0), TY(BOOL)));
    } else if (eq(name, "copy") || eq(name, "copy_nonoverlapping") || eq(name, "write_bytes")) {
        Value stride = immediate(TY(USIZE), size_of(t));
        Value len = operation(f, "*", args.v[2], stride, TY(USIZE));
        bool set = eq(name, "write_bytes");
        const char *op = set ? "memset" : eq(name, "copy") ? "memmove" : "memcpy";
        emit(f, (Inst){.code=I_MEMORY, .op=op, .a=set ? a : b, .b=set ? b : a, .count=len});
    } else if (eq(name, "mul_with_overflow") || eq(name, "add_with_overflow") ||
               eq(name, "sub_with_overflow") || eq(name, "saturating_add") || eq(name, "saturating_sub")) {
        checked_arithmetic(f, name, a, b, dst);
    } else if (!strncmp(name, "simd_", 5)) {
        vector_op(f, name, args, dst);
    } else if (eq(name, "exact_div")) {
        copy(f, dst, operation(f, "/", a, b, dst.type));
    } else if (eq(name, "bitreverse")) {
        // Swap adjacent bits, then pairs, then nibbles within each byte.
        Type *t = a.type;
        for (int n = 1; n <= 4; n *= 2) {
            Value mask = immediate(t, (U128)-1 / ((1 << n)+1));
            Value shift = immediate(t, n);
            Value lo = operation(f, "&", a, mask, t);
            Value hi = operation(f, ">>", a, shift, t);
            lo = operation(f, "<<", lo, shift, t);
            hi = operation(f, "&", hi, mask, t);
            a = operation(f, "|", lo, hi, t);
        }
        copy(f, dst, operation(f, "bswap", a, (Value){0}, t));
    } else if (eq(name, "ctpop") || eq(name, "ctlz") || eq(name, "cttz") ||
               eq(name, "ctlz_nonzero") || eq(name, "cttz_nonzero") || eq(name, "bswap")) {
        copy(f, dst, operation(f, name, a, (Value){0}, dst.type));
    } else if (!strncmp(name, "unchecked_", 10) || !strncmp(name, "wrapping_", 9)) {
        const char *suffix = strchr(name, '_')+1;
        const char *op = eq(suffix, "add") ? "+" : eq(suffix, "sub") ? "-" :
                         eq(suffix, "mul") ? "*" : eq(suffix, "div") ? "/" :
                         eq(suffix, "rem") ? "%" : eq(suffix, "shl") ? "<<" :
                         eq(suffix, "shr") ? ">>" : NULL;
        if (!op && def->body)
            return false;
        if (!op)
            error(f->at, "unsupported intrinsic '%s'", name);
        copy(f, dst, operation(f, op, a, b, dst.type));
    } else if (eq(name, "offset") || eq(name, "arith_offset")) {
        Value stride = immediate(TY(USIZE), size_of(a.type->base));
        Value delta = operation(f, "*", b, stride, TY(USIZE));
        copy(f, dst, operation(f, "+", a, delta, dst.type));
    } else if (eq(name, "abort") || eq(name, "unreachable")) {
        emit(f, (Inst){.code = I_ABORT});
    } else if (eq(name, "likely") || eq(name, "unlikely") || eq(name, "black_box")) {
        copy(f, dst, a);
    } else if (eq(name, "ub_checks") || eq(name, "overflow_checks") ||
               eq(name, "is_val_statically_known")) {
        copy(f, dst, immediate(TY(BOOL), 0));
    } else if (eq(name, "assume") || eq(name, "cold_path") || eq(name, "forget")) {
        // No optimizer or implicit cleanup of argument temporaries.
    } else {
        if (math_call(f, name, args, dst))
            return true;
        if (!def->body)
            error(f->at, "unsupported intrinsic '%s'", name);
        return false;
    }
    return true;
}
