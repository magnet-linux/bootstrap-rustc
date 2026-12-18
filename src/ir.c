#include "ir.h"
#include "trait.h"

Value immediate(Type *t, U128 value) {
    return (Value){.kind = IMM, .type = t, .bits = value};
}

Value part(Value v, int offset, Type *type) {
    assert(v.kind == DIRECT || v.kind == INDIRECT);
    v.owner = NULL;
    v.offset += offset;
    v.type = type;
    return v;
}

Value temp(Frame *f, Type *t) {
    Slot *slot = NEW(Slot);
    slot->type = t;
    PUSH(f->slots, slot);
    return (Value){.kind = DIRECT, .slot = slot, .type = t};
}

void emit(Frame *f, Inst inst) {
    inst.at = f->at;
    if (inst.code == I_CALL && inst.a.kind == ADDRESS && inst.a.symbol->fn &&
        inst.a.symbol->fn->instance->def->sig->track_caller) {
        Value loc = caller_location(f);
        PUSH(inst.args, loc);
    }
    PUSH(f->code, inst);
}

void copy(Frame *f, Value dst, Value src) {
    if (!src.kind || !dst.kind || src.type == TY(NEVER) || !size_of(dst.type))
        return;
    if (size_of(dst.type) != size_of(src.type))
        error(f->at, "cannot copy '%s' into '%s'", type_name(src.type), type_name(dst.type));
    emit(f, (Inst){.code = I_COPY, .dst = dst, .a = src});
}

static Value save(Frame *f, Value v) {
    if (v.kind == IMM || v.kind == ADDRESS || !v.kind)
        return v;
    Value dst = temp(f, v.type);
    copy(f, dst, v);
    return dst;
}

Value address(Frame *f, Value place, Type *type) {
    if (place.kind != DIRECT && place.kind != INDIRECT) {
        Value tmp = temp(f, place.type);
        copy(f, tmp, place);
        place = tmp;
    }
    Value ptr = temp(f, type);
    emit(f, (Inst){.code = I_ADDR, .dst = part(ptr, 0, TY(USIZE)), .a = place});
    if (size_of(type) == 16) {
        if (place.kind != INDIRECT || size_of(place.slot->type) != 16)
            error(f->at, "missing pointer metadata for '%s'", type_name(place.type));
        Value meta = {.kind = DIRECT, .slot = place.slot, .type = TY(USIZE), .offset = 8};
        copy(f, part(ptr, 8, TY(USIZE)), meta);
    }
    return ptr;
}

Value indirect(Frame *f, Value ptr, Type *type) {
    if (ptr.kind != DIRECT || ptr.offset || ptr.slot->type != ptr.type) {
        Value tmp = temp(f, ptr.type);
        copy(f, tmp, ptr);
        ptr = tmp;
    }
    return (Value){.kind = INDIRECT, .slot = ptr.slot, .type = type};
}

Value operation(Frame *f, const char *op, Value a, Value b, Type *type) {
    Value dst = temp(f, type);
    emit(f, (Inst){.code = b.kind ? I_BINARY : I_UNARY, .op = op,
                   .a = a, .b = b, .dst = dst});
    return dst;
}

static void branch(Frame *f, Opcode op, Value test, int label) {
    // A guard or loop condition can itself transfer control.
    if (!test.kind || test.type == TY(NEVER))
        return;
    emit(f, (Inst){.code = op, .a = test, .label = label});
}

static void label(Frame *f, int n) {
    emit(f, (Inst){.code = I_LABEL, .label = n});
}

static void jump(Frame *f, int n) {
    emit(f, (Inst){.code = I_JUMP, .label = n});
}

static void guard(Frame *f, Value condition) {
    int pass = ++f->labels;
    branch(f, I_JNZ, condition, pass);
    emit(f, (Inst){.code = I_ABORT});
    label(f, pass);
}

Value string_value(Frame *f, Tok *t, Type *type) {
    // Key by the token spelling. The decoded bytes can contain NULs.
    static Map literals;
    Symbol *sym = get(&literals, t->text);
    if (!sym) {
        Arena *saved = arena;
        arena = &permanent;
        sym = NEW(Symbol);
        sym->name = fmt(".Lstr%d", data_symbols.len);
        sym->bytes = (char *)unquote(t, &sym->len);
        if (*t->text == 'c')
            sym->len++;
        put(&literals, str(t->text), sym);
        PUSH(data_symbols, sym);
        arena = saved;
    }
    Value addr = {.kind = ADDRESS, .type = TY(USIZE), .symbol = sym};
    Value dst = temp(f, type);
    copy(f, part(dst, 0, TY(USIZE)), addr);
    if (size_of(type) == 16)
        copy(f, part(dst, 8, TY(USIZE)), immediate(TY(USIZE), sym->len));
    return dst;
}

static Value literal(Frame *f, Expr *e, Type *type) {
    Tok *t = e->at;
    if (t->kind == STRING)
        return string_value(f, t, type);
    if (t->kind == NUMBER)
        return immediate(type, floating(type) ? float_literal(t, type) : int_literal(t, NULL));
    if (t->kind == CHARACTER)
        return immediate(type, char_literal(t));
    return immediate(type, is(t, "true"));
}

static Type *uint_for_size(int n) {
    switch (n) {
    case 1: return TY(U8);
    case 2: return TY(U16);
    case 4: return TY(U32);
    case 8: return TY(U64);
    case 16: return TY(U128);
    default: fatal("invalid integer size %d", n);
    }
}

static Value field(Frame *f, Value v, Item *variant, int index) {
    Record *r = record(v.type, variant);
    assert(index >= 0 && index < r->len);
    Member m = r->fields[index];
    return project(v, member_place(f, v, m), variant, index);
}

static void set_tag(Frame *f, Value dest, Item *variant) {
    if (!variant || variant->kind != VARIANT)
        return;
    Layout *l = layout(dest.type);
    if (!l->tag_size || l->data_variant == variant->index)
        return;
    Type *tag = uint_for_size(l->tag_size);
    uint64_t bits = l->data_variant >= 0 ? l->niche_value :
                    l->variants[variant->index].discriminant;
    copy(f, part(dest, l->tag_offset, tag), immediate(tag, bits));
}

Value test_tag(Frame *f, Value v, Item *variant) {
    Layout *l = layout(v.type);
    if (!l->tag_size)
        return immediate(TY(BOOL), 1);
    Type *tag = uint_for_size(l->tag_size);
    Value x = part(v, l->tag_offset, tag);
    uint64_t bits = l->data_variant >= 0 ? l->niche_value :
                    l->variants[variant->index].discriminant;
    const char *op = l->data_variant == variant->index ? "!=" : "==";
    return operation(f, op, x, immediate(tag, bits), TY(BOOL));
}

Value discriminant(Frame *f, Value v, Type *type) {
    if (v.type->kind != T_ADT || v.type->def->kind != ENUM)
        return immediate(type, 0);
    Layout *l = layout(v.type);
    Items variants = v.type->def->members->items;
    // Without a physical tag the discriminant is an isize, even when
    // the destination of the cast is wider.
    if (!l->tag_size)
        return immediate(type, variants.len ? (int64_t)l->variants[0].discriminant : 0);
    Value dst = temp(f, type);
    if (l->data_variant >= 0) {
        int done = ++f->labels;
        copy(f, dst, immediate(type, l->variants[0].discriminant));
        branch(f, I_JNZ, test_tag(f, v, variants.v[0]), done);
        copy(f, dst, immediate(type, l->variants[1].discriminant));
        label(f, done);
    } else {
        Type *tag = uint_for_size(l->tag_size);
        if (l->tag_signed)
            tag += T_I8 - T_U8;
        emit(f, (Inst){.code=I_CAST, .dst=dst, .a=part(v, l->tag_offset, tag)});
    }
    return dst;
}

static Value subscript(Frame *f, Value base, Value i) {
    Type *elem = base.type->base;
    Type *ptr = pointer(T_PTR, elem, true);
    Value len;
    if (base.type->kind == T_ARRAY) {
        len = immediate(TY(USIZE), base.type->args.v[0]->value);
    } else {
        if (base.kind != INDIRECT)
            error(f->at, "slice without metadata");
        len = (Value){.kind = DIRECT, .type = TY(USIZE), .offset = 8, .slot = base.slot};
    }
    guard(f, operation(f, "<", i, len, TY(BOOL)));
    Value scale = immediate(TY(USIZE), size_of(elem));
    Value offset = operation(f, "*", i, scale, TY(USIZE));
    Value addr = operation(f, "+", address(f, base, ptr), offset, ptr);
    return indirect(f, addr, elem);
}

// A pattern can fail after binding some of its variables. Keep its
// moves pending until the complete pattern and any guard succeeded.
typedef struct Choice {
    Value selected;
    int index;
    struct Choice *outer;
} Choice;

typedef struct BindingMove {
    struct BindingMove *next;
    Choice *choice;
    Value src, dst;
} BindingMove;

static void pending_move(Frame *f, Value src, Value dst) {
    BindingMove *m = NEW(BindingMove);
    *m = (BindingMove){f->moves, f->choice, src, dst};
    f->moves = m;
}

static Value element(Value array, int index) {
    Type *t = array.type->base;
    return project(array, part(array, index * size_of(t), t), NULL, index);
}

static void commit(Frame *f, BindingMove *mark) {
    while (f->moves != mark) {
        BindingMove *m = f->moves;
        int skip = ++f->labels;
        for (Choice *p = m->choice; p; p = p->outer) {
            Value index = immediate(TY(U32), p->index);
            branch(f, I_JZ, operation(f, "==", p->selected, index, TY(BOOL)), skip);
        }
        move_out(f, m->src);
        initialized(f, m->dst);
        if (m->choice)
            label(f, skip);
        f->moves = m->next;
    }
}

static Value binding(Frame *f, Local *local) {
    Value *v = &f->locals.v[local->index];
    if (!v->kind)
        *v = temp(f, mono(local->name, local->type, f->params));
    if (!v->owner)
        *v = track(f, *v, false);
    return *v;
}

// Matching a const is structural. Never compare record padding or the
// inactive payload of an enum as if it were part of the value.
static void const_pattern(Frame *f, Value a, Value b, int fail) {
    Type *t = a.type;
    if (t->kind == T_ADT && t->def->kind == ENUM) {
        Items variants = t->def->members->items;
        int done = ++f->labels;
        for (int i = 0; i < variants.len; i++) {
            Item *v = variants.v[i];
            int next = ++f->labels;
            branch(f, I_JZ, test_tag(f, b, v), next);
            branch(f, I_JZ, test_tag(f, a, v), fail);
            for (int j = 0; j < v->fields.len; j++)
                const_pattern(f, field(f, a, v, j), field(f, b, v, j), fail);
            jump(f, done);
            label(f, next);
        }
        jump(f, fail);
        label(f, done);
    } else if (t->kind == T_ADT || t->kind == T_TUPLE) {
        if (t->kind == T_ADT && t->def->kind != STRUCT)
            error(f->at, "unsupported constant pattern '%s'", type_name(t));
        for (int i = 0; i < layout(t)->fields.len; i++)
            const_pattern(f, field(f, a, NULL, i), field(f, b, NULL, i), fail);
    } else if (t->kind == T_ARRAY) {
        for (uint64_t i = 0; i < t->args.v[0]->value; i++) {
            int off = i * size_of(t->base);
            const_pattern(f, part(a, off, t->base), part(b, off, t->base), fail);
        }
    } else if (t->kind == T_REF) {
        const_pattern(f, indirect(f, a, t->base), indirect(f, b, t->base), fail);
    } else {
        if (layout(t)->unsized)
            error(f->at, "unsupported unsized constant pattern '%s'", type_name(t));
        branch(f, I_JZ, operation(f, "==", a, b, TY(BOOL)), fail);
    }
}

static Value unbox(Frame *f, Value v, Type *type) {
    Value ptr = part(v, 0, pointer(T_PTR, type, true));
    return project(v, indirect(f, ptr, type), NULL, -1);
}

static bool borrows_mutably(Pattern *p) {
    if (!p)
        return false;
    if (p->local && p->by_ref && p->local->type->mut)
        return true;
    for (int i = 0; i < p->parts.len; i++)
        if (borrows_mutably(p->parts.v[i]))
            return true;
    return false;
}

static Value pattern_deref(Frame *f, Pattern *p, Value v) {
    if (v.type->kind == T_REF)
        return indirect(f, v, v.type->base);
    if (lang(v.type->def, "owned_box"))
        return unbox(f, v, v.type->args.v[0]);
    const char *name = borrows_mutably(p) ? "deref_mut" : "deref";
    Item *trait = language_item(p->at, name);
    Item *method = get(&trait->members->values, name);
    Types args = {0};
    PUSH(args, v.type);
    Function *fn = function(named_type(T_ITEM, method, args));
    Value ptr = temp(f, fn->type->base);
    Inst call = {.code=I_CALL, .dst=ptr,
                 .a={.kind=ADDRESS, .symbol=&fn->sym, .type=fn->type}};
    PUSH(call.args, address(f, v, fn->type->args.v[0]));
    emit(f, call);
    return indirect(f, ptr, ptr.type->base);
}

static void pattern(Frame *f, Pattern *p, Value v, int fail) {
    if (!p)
        return;
    f->at = p->at;
    for (int i = 0; i < p->derefs; i++)
        v = pattern_deref(f, p, v);
    switch (p->kind) {
    case P_WILD: case P_REST:
        break;
    case P_BIND: {
        Value dst = binding(f, p->local);
        if (p->by_ref)
            extend_lifetime(v, NULL);
        copy(f, dst, p->by_ref ? address(f, v, dst.type) : v);
        if (dst.owner)
            pending_move(f, v, dst);
        if (p->parts.len)
            pattern(f, p->parts.v[0], v, fail);
        break;
    }
    case P_REF:
        pattern(f, p->parts.v[0], indirect(f, v, v.type->base), fail);
        break;
    case P_LITERAL: {
        Value lit = load_expr(f, p->value);
        if (v.type->kind == T_REF && (p->at->kind == STRING || v.type->base == TY(STR))) {
            Type *base = v.type->base;
            Value n;
            if (base->kind == T_ARRAY) {
                n = immediate(TY(USIZE), size_of(base));
            } else {
                n = part(v, 8, TY(USIZE));
                Value m = part(lit, 8, TY(USIZE));
                branch(f, I_JZ, operation(f, "==", n, m, TY(BOOL)), fail);
            }
            Value cmp = temp(f, TY(I32));
            emit(f, (Inst){.code=I_MEMORY, .op="memcmp", .dst=cmp,
                           .a=part(v, 0, TY(USIZE)), .b=part(lit, 0, TY(USIZE)), .count=n});
            branch(f, I_JNZ, cmp, fail);
        } else {
            const_pattern(f, v, lit, fail);
        }
        break;
    }
    case P_RANGE:
        for (int i = 0; i < 2; i++) {
            Pattern *bound = p->parts.v[i];
            if (!bound)
                continue;
            if (bound->kind != P_LITERAL)
                error(bound->at, "invalid range pattern bound");
            Value lit = load_expr(f, bound->value);
            const char *op = !i ? ">=" : p->inclusive ? "<=" : "<";
            branch(f, I_JZ, operation(f, op, v, lit, TY(BOOL)), fail);
        }
        break;
    case P_SLICE: {
        int count = p->parts.len - (p->rest != 0);
        Value n = immediate(TY(USIZE), count);
        Value len = v.type->kind == T_ARRAY
            ? immediate(TY(USIZE), v.type->args.v[0]->value)
            : (Value){.kind = DIRECT, .type = TY(USIZE), .slot = v.slot, .offset = 8};
        branch(f, I_JZ, operation(f, p->rest ? ">=" : "==", len, n, TY(BOOL)), fail);
        for (int i = 0; i < p->parts.len; i++) {
            Pattern *sub = p->parts.v[i];
            if (sub->kind == P_REST)
                continue;
            if (rest_pattern(sub)) {
                Type *type = mono(sub->at, sub->type, f->params);
                Value mid = part(v, i*size_of(v.type->base), type);
                if (type->kind == T_SLICE) {
                    Value ptr = address(f, mid, pointer(T_PTR, type, true));
                    copy(f, part(ptr, 8, TY(USIZE)), operation(f, "-", len, n, TY(USIZE)));
                    mid = indirect(f, ptr, type);
                } else if (sub->by_ref) {
                    extend_lifetime(v, NULL);
                } else if (v.owner) {
                    // A rest binding takes several elements in a single copy.
                    for (int j = 0; j < (int)type->args.v[0]->value; j++)
                        pending_move(f, element(v, i+j), (Value){0});
                }
                pattern(f, sub, mid, fail);
            } else if (v.type->kind == T_ARRAY) {
                int index = i;
                if (p->rest && i >= p->rest)
                    index = (int)len.bits - (p->parts.len-i);
                pattern(f, sub, element(v, index), fail);
            } else {
                Value idx = immediate(TY(USIZE), i);
                if (p->rest && i >= p->rest) {
                    Value back = immediate(TY(USIZE), p->parts.len-i);
                    idx = operation(f, "-", len, back, TY(USIZE));
                }
                pattern(f, sub, subscript(f, v, idx), fail);
            }
        }
        break;
    }
    case P_OR: {
        int success = ++f->labels;
        Value selected = temp(f, TY(U32));
        Choice *outer = f->choice;
        for (int i = 0; i < p->parts.len; i++) {
            f->choice = NEW(Choice);
            *f->choice = (Choice){selected, i, outer};
            copy(f, selected, immediate(TY(U32), i));
            bool last = i == p->parts.len-1;
            int next = last ? fail : ++f->labels;
            pattern(f, p->parts.v[i], v, next);
            if (!last) {
                jump(f, success);
                label(f, next);
            }
        }
        f->choice = outer;
        label(f, success);
        break;
    }
    case P_PATH: case P_CTOR: case P_STRUCT: case P_TUPLE:
        if (p->variant && p->variant->kind == VARIANT)
            branch(f, I_JZ, test_tag(f, v, p->variant), fail);
        for (int i = 0; i < p->parts.len; i++) {
            Pattern *sub = p->parts.v[i];
            if (sub->kind != P_REST)
                pattern(f, sub, field(f, v, p->variant, sub->index), fail);
        }
        break;
    default:
        error(p->at, "unsupported pattern '%s'", p->at->text);
    }
}

static void end_scope(Frame *f, int mark) {
    cleanup(f, mark, END_SCOPE);
}

// A result with kind NONE means evaluation transferred control (e.g.
// return or break). Propagate it instead of using a nonexistent operand.
static Value eval(Frame *f, Expr *e);

// A consumed rvalue goes directly to its new owner. Only places that
// already have an owner need to have a drop flag cleared.
static Value consume(Frame *f, Expr *e) {
    return move_out(f, eval(f, e));
}

// While evaluating operands, a later expression can still return, break
// or use ?. Protect the initialized prefix until the call or aggregate
// takes ownership. These entries are live unconditionally on this path.
static void protect(Frame *f, Value v) {
    assert(!v.owner);
    if (needs_drop(v.type))
        PUSH(f->cleanups, v);
}

static void finish_operands(Frame *f, int mark) {
    int n = mark;
    for (int i = mark; i < f->cleanups.len; i++) {
        Value v = f->cleanups.v[i];
        if (v.owner)
            f->cleanups.v[n++] = v;
    }
    f->cleanups.len = n;
}

// A generator is a closure with one entry point per suspension. Each
// entry either continues execution or drops exactly the values that
// were in scope at that yield.
typedef struct Generator {
    int dispatch, start, done;
    Value env, state, dropping;
    VEC(int) resumes;
} Generator;

static void cancel(Frame *f) {
    int run = ++f->labels;
    branch(f, I_JZ, f->gen->dropping, run);
    cleanup(f, 0, EXIT_PATH);
    jump(f, f->gen->done);
    label(f, run);
}

static Value suspend(Frame *f, Expr *e) {
    Generator *g = f->gen;
    Item *some = language_item(e->at, "Some");
    Value item = e->a ? consume(f, e->a) : immediate(UNIT, 0);
    set_tag(f, f->result, some);
    copy(f, field(f, f->result, some, 0), item);
    int resume = ++f->labels;
    PUSH(g->resumes, resume);
    copy(f, g->state, immediate(TY(U32), g->resumes.len));
    emit(f, (Inst){.code=I_RETURN, .label=resume});
    label(f, resume);
    cancel(f);
    return immediate(UNIT, 0);
}

// Lay out the suspended frame immediately after the captured values.
// The input pointer and return slot belong to the current call to next().
// Copy the remaining slots, including drop flags, across suspensions.
void layout_generator(Type *t, Layout *l) {
    Function *fn = function(named_type(T_ITEM, t->def, t->args));
    Frame *f = fn->prepared = lower(fn);
    Generator *g = f->gen;
    Values saved = {0}, locals = {0};
    for (int i = 0; i < f->slots.len; i++) {
        Slot *s = f->slots.v[i];
        if (s == f->result.slot || s == g->env.slot || !size_of(s->type))
            continue;
        int align = align_of(s->type);
        if (align > l->align)
            l->align = align;
        l->size = align_up(l->size, align);
        Value local = {.kind=DIRECT, .slot=s, .type=s->type};
        PUSH(locals, local);
        PUSH(saved, part(g->env, l->size, s->type));
        if (size_of(s->type) > INT_MAX-l->size)
            error(t->def->at, "generator too large");
        l->size += size_of(s->type);
    }
    l->size = align_up(l->size, l->align);
    l->niche = (Niche){0};
    l->drop = 1;
    Inst *code = f->code.v;
    int n = f->code.len;
    f->code.v = NULL;
    f->code.len = f->code.cap = 0;
    for (int i = 0; i < n; i++) {
        if (code[i].code == I_RETURN && code[i].label)
            for (int j = 0; j < locals.len; j++)
                copy(f, saved.v[j], locals.v[j]);
        PUSH(f->code, code[i]);
    }
    label(f, g->dispatch);
    branch(f, I_JZ, g->state, g->start);
    Value done = operation(f, "==", g->state, immediate(TY(U32), UINT32_MAX), TY(BOOL));
    branch(f, I_JNZ, done, g->done);
    for (int i = 0; i < locals.len; i++)
        copy(f, locals.v[i], saved.v[i]);
    for (int i = 0; i < g->resumes.len; i++) {
        Value test = operation(f, "==", g->state, immediate(TY(U32), i+1), TY(BOOL));
        branch(f, I_JNZ, test, g->resumes.v[i]);
    }
    emit(f, (Inst){.code=I_ABORT});
}

static void assign(Frame *f, Expr *lhs, Value rhs) {
    if (!lhs->type)
        return; // wildcard
    if (lhs->kind == E_STRUCT) {
        for (int i = 0; i < lhs->args.len; i++) {
            Expr *arg = lhs->args.v[i];
            assign(f, arg->a, field(f, rhs, NULL, arg->index));
        }
        return;
    }
    if (lhs->kind != E_TUPLE && lhs->kind != E_ARRAY) {
        replace_value(f, load_expr(f, lhs), move_out(f, rhs));
        return;
    }
    bool array = lhs->kind == E_ARRAY;
    int count = array ? (int)rhs.type->args.v[0]->value : rhs.type->args.len;
    int index = 0;
    for (int i = 0; i < lhs->args.len; i++) {
        Expr *place = lhs->args.v[i];
        if (place->kind == E_RANGE) {
            index = count - (lhs->args.len - i - 1);
            continue;
        }
        if (array) {
            Type *t = rhs.type->base;
            Value elem = part(rhs, size_of(t)*index, t);
            assign(f, place, project(rhs, elem, NULL, index));
        } else {
            assign(f, place, field(f, rhs, NULL, index));
        }
        index++;
    }
}

// Boolean operands have their own temporary scopes. A let condition
// keeps its scrutinee and bindings alive on the successful path.
static Value condition(Frame *f, Expr *e) {
    int mark = f->cleanups.len;
    Value v = load_expr(f, e);
    if (e->kind == E_LET || (e->kind == E_BINARY && eq(e->op, "&&")))
        return v;
    if (mark != f->cleanups.len) {
        v = save(f, v);
        end_scope(f, mark);
    }
    return v;
}

static Value binary(Frame *f, Expr *e, Type *t) {
    const char *op = e->op;
    if (eq(op, "&&") || eq(op, "||")) {
        Value result = temp(f, TY(BOOL));
        int done = ++f->labels;
        Value lhs = condition(f, e->a);
        if (!lhs.kind)
            return lhs;
        copy(f, result, lhs);
        branch(f, eq(op, "&&") ? I_JZ : I_JNZ, result, done);
        copy(f, result, condition(f, e->b));
        label(f, done);
        return result;
    }
    if (t == UNIT) {
        if (!e->a) {
            load_expr(f, e->b);
            return immediate(UNIT, 0);
        }
        // Rust evaluates the RHS before the assignee for plain assignment
        // and primitive compound assignments.
        Value rhs = save(f, consume(f, e->b));
        if (!rhs.kind)
            return rhs;
        if (e->a->kind == E_TUPLE || e->a->kind == E_ARRAY || e->a->kind == E_STRUCT) {
            rhs = track(f, rhs, true);
            initialized(f, rhs);
            assign(f, e->a, rhs);
            return immediate(UNIT, 0);
        }
        Value lhs = load_expr(f, e->a);
        if (!lhs.kind)
            return lhs;
        if (lhs.kind != DIRECT && lhs.kind != INDIRECT)
            error(e->at, "invalid assignment target");
        if (!eq(op, "="))
            rhs = operation(f, intern(op, strlen(op)-1), lhs, rhs, lhs.type);
        replace_value(f, lhs, rhs);
        return immediate(UNIT, 0);
    }
    Value lhs = save(f, load_expr(f, e->a));
    if (!lhs.kind)
        return lhs;
    Value rhs = load_expr(f, e->b);
    if (!rhs.kind)
        return rhs;
    if (t == TY(BOOL) && lhs.type->kind == T_PTR && size_of(lhs.type) == 16) {
        // Compare the data addresses first. Equal addresses are ordered
        // by slice length or vtable address.
        Value a = part(lhs, 0, TY(USIZE)), b = part(rhs, 0, TY(USIZE));
        Value result = operation(f, op, a, b, t);
        int done = ++f->labels;
        branch(f, I_JNZ, operation(f, "!=", a, b, t), done);
        copy(f, result, operation(f, op, part(lhs, 8, TY(USIZE)), part(rhs, 8, TY(USIZE)), t));
        label(f, done);
        return result;
    }
    return operation(f, op, lhs, rhs, t);
}

static Value aggregate(Frame *f, Expr *e, Type *t) {
    Value dst = temp(f, t);
    if (e->kind == E_REPEAT) {
        Type *elem = t->base;
        uint64_t count = t->args.v[0]->value;
        if (!count && e->a->kind == E_PATH && e->a->item && e->a->item->kind == CONST)
            return dst;
        Value init = consume(f, e->a);
        if (!init.kind)
            return init;
        if (!count)
            drop_value(f, init);
        if (!count || !size_of(elem))
            return dst;
        Value i = temp(f, TY(USIZE));
        copy(f, i, immediate(TY(USIZE), 0));
        int again = ++f->labels;
        label(f, again);
        copy(f, subscript(f, dst, i), init);
        copy(f, i, operation(f, "+", i, immediate(TY(USIZE), 1), TY(USIZE)));
        branch(f, I_JNZ, operation(f, "<", i, immediate(TY(USIZE), count), TY(BOOL)), again);
        return dst;
    }
    Item *variant = e->item;
    set_tag(f, dst, variant);
    int mark = f->cleanups.len;
    for (int i = 0; i < e->args.len; i++) {
        Expr *arg = e->args.v[i];
        Value place;
        if (e->kind == E_ARRAY)
            place = part(dst, i*size_of(t->base), t->base);
        else if (e->kind == E_STRUCT) {
            place = field(f, dst, variant, arg->index);
            arg = arg->a;
        } else {
            place = field(f, dst, variant, i);
        }
        Value value = consume(f, arg);
        if (!value.kind) {
            finish_operands(f, mark);
            return value;
        }
        copy(f, place, value);
        if (i+1 < e->args.len || (e->kind == E_STRUCT && e->a))
            protect(f, place);
    }
    if (e->kind == E_STRUCT && e->a) {
        Value base = load_expr(f, e->a);
        if (!base.kind) {
            finish_operands(f, mark);
            return base;
        }
        for (int i = 0; i < variant->fields.len; i++) {
            bool supplied = false;
            for (int j = 0; j < e->args.len; j++)
                if (e->args.v[j]->index == i)
                    supplied = true;
            if (!supplied)
                copy(f, field(f, dst, variant, i), move_out(f, field(f, base, variant, i)));
        }
    }
    finish_operands(f, mark);
    return dst;
}

static Value call(Frame *f, Expr *e, Type *result) {
    Type *callee = mono(e->at, e->a->type, f->params);
    if (callee->kind == T_ITEM && (callee->def->kind == VARIANT || callee->def->kind == STRUCT)) {
        e->item = callee->def;
        return aggregate(f, e, result);
    }
    Value target = {0};
    if (callee->kind != T_ITEM) {
        target = load_expr(f, e->a);
        if (!target.kind)
            return target;
        if (callee->kind == T_FN)
            target = save(f, target);
    }
    Inst call = {.code = I_CALL, .dst = temp(f, result)};
    int mark = f->cleanups.len;
    for (int i = 0; i < e->args.len; i++) {
        Value arg = save(f, consume(f, e->args.v[i]));
        // A return or jump can end argument evaluation. Generic code
        // may also try to pass an uninhabited field, e.g. Err(e) in a
        // match on Result<T, !>. That path cannot reach the call.
        if (!arg.kind || arg.type == TY(NEVER)) {
            if (arg.kind)
                emit(f, (Inst){.code=I_ABORT});
            finish_operands(f, mark);
            return (Value){0};
        }
        if (i+1 < e->args.len)
            protect(f, arg);
        PUSH(call.args, arg);
    }
    finish_operands(f, mark);
    f->at = e->at;
    if (target.kind) {
        invoke_callable(f, target, call.args, call.dst, e->op && eq(e->op, "once"));
        return call.dst;
    }
    // Explicit Fn::call on a record uses its own rust-call impl. It
    // can differ from FnMut::call_mut even for the same receiver.
    if (callee->def->parent && callee->def->parent->kind == TRAIT &&
        fn_trait(callee->def->parent) &&
        callable(NULL, callee->args.v[0])) {
        Value tuple = call.args.v[1];
        Values args = {0};
        for (int i = 0; i < tuple.type->args.len; i++) {
            Value v = save(f, field(f, tuple, NULL, i));
            PUSH(args, v);
        }
        invoke_callable(f, call.args.v[0], args, call.dst, lang(callee->def->parent, "fn_once"));
        return call.dst;
    }
    if (callee->kind == T_ITEM && callee->def->parent &&
        callee->def->parent->kind == TRAIT && callee->args.v[0]->kind == T_DYN &&
        signature(callee->def)->has_receiver && virtual_call(f, &call, callee)) {
        // The receiver supplies the function pointer.
    } else if (callee->kind == T_ITEM) {
        if (callee->def->is_extern) {
            const char *name = link_name(callee->def);
            if (!strncmp(name, "llvm.", 5)) {
                target_intrinsic(f, name, call.args, call.dst);
                return call.dst;
            }
        }
        if (lang(callee->def, "fn_ptr_as_ptr") || lang(callee->def, "fn_ptr_from_ptr")) {
            copy(f, call.dst, call.args.v[0]);
            return call.dst;
        }
        if (attribute(callee->def->attrs, "rustc_intrinsic") &&
            intrinsic(f, callee, call.args, call.dst))
            return call.dst;
        Function *fn = function(callee);
        call.a = (Value){.kind = ADDRESS, .symbol = &fn->sym, .type = fn->type};
    }
    emit(f, call);
    if (result == TY(NEVER))
        emit(f, (Inst){.code = I_ABORT});
    return call.dst;
}

typedef struct Jump {
    struct Jump *outer;
    Expr *loop;
    Value result;
    int head, done, mark;
} Jump;

// Determine the result of a boolean expression when it is independent
// of its inputs. Evaluate the condition even then, for its side effects.
static int truth(Expr *e, int depth) {
    if (!e || depth > 8)
        return -1;
    if (e->kind == E_LITERAL && e->type == TY(BOOL))
        return is(e->at, "true");
    if (e->kind == E_BLOCK && !e->args.len)
        return truth(e->a, depth+1);
    if (e->kind == E_UNARY && eq(e->op, "!")) {
        int a = truth(e->a, depth+1);
        return a < 0 ? -1 : !a;
    }
    if (e->kind == E_BINARY && (eq(e->op, "&&") || eq(e->op, "||"))) {
        int a = truth(e->a, depth+1), b = truth(e->b, depth+1);
        int stop = eq(e->op, "||");
        return a == stop || b == stop ? stop : a < 0 || b < 0 ? -1 : !stop;
    }
    if (e->kind == E_CALL && e->a->item && !e->args.len) {
        Item *fn = e->a->item;
        if (attribute(fn->attrs, "rustc_intrinsic") &&
            (eq(fn->name, "ub_checks") || eq(fn->name, "overflow_checks")))
            return 0;
        if (fn->is_const && fn->body && !fn->params.len)
            return truth(check_body(fn), depth+1);
    }
    return -1;
}

static Value control(Frame *f, Expr *e, Type *type) {
    int mark = f->cleanups.len;
    Value result = temp(f, type);
    int done = ++f->labels;
    if (e->kind == E_IF) {
        int no = ++f->labels;
        Value cond = condition(f, e->a);
        if (!cond.kind)
            return cond;
        int bindings = f->cleanups.len;
        int known = truth(e->a, 0);
        if (known >= 0) {
            Expr *taken = known ? e->b : e->c;
            if (!known && e->rescope)
                end_scope(f, mark);
            if (taken)
                copy(f, result, consume(f, taken));
            end_scope(f, mark);
            return result;
        }
        branch(f, I_JZ, cond, no);
        copy(f, result, consume(f, e->b));
        jump(f, done);
        label(f, no);
        if (e->rescope && bindings > mark)
            cleanup(f, mark, EXIT_PATH);
        if (e->c)
            copy(f, result, consume(f, e->c));
    } else if (e->kind == E_MATCH) {
        Value v = load_expr(f, e->a);
        if (!v.kind)
            return v;
        for (int i = 0; i < e->args.len; i++) {
            int begin = f->cleanups.len;
            Expr *arm = e->args.v[i];
            int next = ++f->labels;
            BindingMove *pending = f->moves;
            pattern(f, arm->pat, v, next);
            if (arm->a) {
                int guard_mark = f->cleanups.len;
                Value cond = condition(f, arm->a);
                if (guard_mark == f->cleanups.len) {
                    branch(f, I_JZ, cond, next);
                } else {
                    int yes = ++f->labels;
                    branch(f, I_JNZ, cond, yes);
                    cleanup(f, guard_mark, EXIT_PATH);
                    jump(f, next);
                    label(f, yes);
                }
            }
            commit(f, pending);
            copy(f, result, consume(f, arm->b));
            end_scope(f, begin);
            jump(f, done);
            label(f, next);
        }
        emit(f, (Inst){.code = I_ABORT});
    } else {
        Value iter = {0};
        if (e->kind == E_FOR) {
            iter = load_expr(f, e->a);
            if (!iter.kind)
                return iter;
        }
        Jump j = {f->jumps, e, result, ++f->labels, done, f->cleanups.len};
        f->jumps = &j;
        label(f, j.head);
        if (e->kind == E_FOR) {
            Function *fn = function(mono(e->at, e->instance, f->params));
            Value next = {.kind = ADDRESS, .symbol = &fn->sym, .type = fn->type};
            Inst call = {.code = I_CALL, .dst = temp(f, fn->type->base), .a = next};
            Value arg = address(f, iter, fn->type->args.v[0]);
            PUSH(call.args, arg);
            emit(f, call);
            Item *some = language_item(e->at, "Some");
            branch(f, I_JZ, test_tag(f, call.dst, some), done);
            Value item = track(f, call.dst, true);
            initialized(f, item);
            BindingMove *pending = f->moves;
            pattern(f, e->pat, field(f, item, some, 0), done);
            commit(f, pending);
        } else if (e->a) {
            branch(f, I_JZ, condition(f, e->a), done);
        }
        load_expr(f, e->b);
        cleanup(f, j.mark, EXIT_PATH);
        jump(f, j.head);
        f->jumps = j.outer;
    }
    label(f, done);
    end_scope(f, mark);
    return result;
}

static void declare_bindings(Frame *f, Pattern *p) {
    if (!p)
        return;
    if (p->kind == P_BIND)
        binding(f, p->local);
    for (int i = 0; i < p->parts.len; i++)
        declare_bindings(f, p->parts.v[i]);
}

static Value let(Frame *f, Expr *e, Type *type) {
    if (!e->a) {
        declare_bindings(f, e->pat);
        return immediate(UNIT, 0);
    }
    Expr *outer = f->initializer;
    f->initializer = e;
    Value init = load_expr(f, e->a);
    f->initializer = outer;
    if (!init.kind)
        return init;
    // Plain let bindings are irrefutable, just like function parameters.
    int fail = type == TY(BOOL) || e->b ? ++f->labels : f->bad_pattern;
    Value ok = type == TY(BOOL) ? temp(f, type) : immediate(UNIT, 0);
    BindingMove *pending = f->moves;
    pattern(f, e->pat, init, fail);
    commit(f, pending);
    if (fail == f->bad_pattern)
        return ok;
    int done = ++f->labels;
    if (type == TY(BOOL))
        copy(f, ok, immediate(type, 1));
    jump(f, done);
    label(f, fail);
    if (type == TY(BOOL))
        copy(f, ok, immediate(type, 0));
    else
        load_expr(f, e->b);
    label(f, done);
    return ok;
}

static Value try_expr(Frame *f, Expr *e) {
    Value flow = load_expr(f, e->a);
    if (!flow.kind)
        return flow;
    Item *brk = language_item(e->at, "Break");
    Item *cont = language_item(e->at, "Continue");
    int ok = ++f->labels;
    branch(f, I_JNZ, test_tag(f, flow, cont), ok);
    Function *fn = function(mono(e->at, e->instance, f->params));
    Value from = {.kind = ADDRESS, .symbol = &fn->sym, .type = fn->type};
    Inst call = {.code = I_CALL, .dst = temp(f, fn->type->base), .a = from};
    Value arg = save(f, move_out(f, field(f, flow, brk, 0)));
    PUSH(call.args, arg);
    emit(f, call);
    if (e->target) {
        Jump *j = f->jumps;
        while (j && j->loop != e->target)
            j = j->outer;
        if (!j)
            error(e->at, "missing try block target");
        copy(f, j->result, call.dst);
        cleanup(f, j->mark, EXIT_PATH);
        jump(f, j->done);
    } else {
        copy(f, f->result, call.dst);
        cleanup(f, 0, EXIT_PATH);
        emit(f, (Inst){.code = I_RETURN});
    }
    label(f, ok);
    return field(f, flow, cont, 0);
}

// A constant aggregate can need no cleanup even if its type generally
// does. For example, a Cow::Borrowed contains no owned data.
static bool drop_free(Frame *f, Expr *e) {
    Type *t = mono(e->at, e->type, f->params);
    if (!needs_drop(t))
        return true;
    if (destructor(t))
        return false;
    if (e->kind == E_PATH)
        return e->item && e->item->kind == VARIANT;
    if (e->kind == E_REPEAT)
        return drop_free(f, e->a);
    if (e->kind != E_ARRAY && e->kind != E_TUPLE && e->kind != E_CALL && e->kind != E_STRUCT)
        return false;
    for (int i = 0; i < e->args.len; i++) {
        Expr *arg = e->args.v[i];
        if (!drop_free(f, e->kind == E_STRUCT ? arg->a : arg))
            return false;
    }
    return true;
}

static Value eval(Frame *f, Expr *e) {
    f->at = e->at;
    Type *type = mono(e->at, e->type, f->params);
    switch (e->kind) {
    case E_LITERAL: return literal(f, e, type);
    case E_ASM: {
        Inst ins = {.code=I_ASM, .expr=e};
        for (int i = 0; i < e->args.len; i++) {
            Expr *arg = e->args.v[i];
            Value in = arg->a ? load_expr(f, arg->a) : (Value){0};
            Value out = arg->b == arg->a ? in : arg->b ? load_expr(f, arg->b) : (Value){0};
            in = save(f, in);
            PUSH(ins.args, in);
            PUSH(ins.args, out);
        }
        emit(f, ins);
        if (type == TY(NEVER))
            emit(f, (Inst){.code=I_ABORT});
        return immediate(UNIT, 0);
    }
    case E_OFFSET: {
        Type *base = mono(e->at, e->instance, f->params);
        Tok *p = e->tokens;
        while (p->kind == FRAGMENT && !p[1].kind)
            p = p->inner;
        int off = 0;
        do {
            Tok *field = p++;
            while (field->kind == FRAGMENT && !field->inner[1].kind)
                field = field->inner;
            Item *variant = NULL;
            if (base->kind == T_ADT && base->def->kind == ENUM) {
                variant = get(&base->def->members->names, field->text);
                if (!variant || variant->kind != VARIANT)
                    error(field, "unknown variant '%s'", field->text);
                expect(&p, ".");
                field = p++;
            }
            int idx = field_index(base, variant, field);
            Member m = record(base, variant)->fields[idx];
            off += m.offset;
            base = m.type;
        } while (take(&p, "."));
        take(&p, ",");
        check_end(p);
        return immediate(type, off);
    }
    case E_PATH:
        if (e->local)
            return f->locals.v[e->local->index];
        if (type->kind == T_ITEM)
            return immediate(type, 0);
        if (e->instance && e->instance->kind == T_PARAM) {
            Type *n = mono(e->at, e->instance, f->params);
            if (n->kind != T_CONST)
                error(e->at, "expected constant parameter");
            return immediate(type, n->value);
        }
        if (e->item->kind == VARIANT || e->item->kind == STRUCT)
            return aggregate(f, e, type);
        if (e->item->kind == CONST || e->item->kind == STATIC) {
            Type *instance = mono(e->at, e->instance, f->params);
            Symbol *sym = global_object(instance);
            Value ptr = {.kind = ADDRESS, .symbol = sym, .type = TY(USIZE)};
            return indirect(f, ptr, type);
        }
        error(e->at, "unsupported value '%s'", e->item->name);
    case E_LET: return let(f, e, type);
    case E_FORMAT: {
        // The synthetic bindings in format_args! are references. They
        // evaluate each argument once without introducing a new scope.
        Expr *outer = f->initializer;
        if (!e->extend)
            f->initializer = NULL;
        for (int i = 0; i < e->args.len; i++) {
            Expr *stmt = e->args.v[i];
            Value arg = load_expr(f, stmt->a);
            if (!arg.kind) {
                f->initializer = outer;
                return arg;
            }
            copy(f, binding(f, stmt->pat->local), arg);
        }
        f->initializer = outer;
        return consume(f, e->a);
    }
    case E_BLOCK: {
        int mark = f->cleanups.len;
        for (int i = 0; i < e->args.len; i++) {
            int start = f->cleanups.len;
            load_expr(f, e->args.v[i]);
            Expr *stmt = e->args.v[i];
            if (stmt->kind == E_LET && stmt->op && eq(stmt->op, "super")) {
                if (start != mark)
                    error(stmt->at, "unsupported super let following local bindings");
                mark = f->cleanups.len;
                continue;
            }
            if (f->code.len) {
                Opcode last = LAST(f->code).code;
                if (last == I_ABORT || last == I_RETURN || last == I_JUMP) {
                    f->cleanups.len = mark;
                    return (Value){0};
                }
            }
            cleanup(f, start, END_STATEMENT);
        }
        Value result = e->a ? consume(f, e->a) : immediate(type, 0);
        if (f->cleanups.len > mark) {
            result = save(f, result);
            end_scope(f, mark);
        }
        return result;
    }
    case E_ITEM: return immediate(UNIT, 0);
    case E_YIELD: return suspend(f, e);
    case E_RETURN:
        if (e->a) {
            Value value = consume(f, e->a);
            if (!f->gen)
                copy(f, f->result, value);
        }
        cleanup(f, 0, EXIT_PATH);
        if (f->gen)
            jump(f, f->gen->done);
        else
            emit(f, (Inst){.code = I_RETURN});
        return (Value){0};
    case E_BREAK: case E_CONTINUE:
        for (Jump *j = f->jumps; j; j = j->outer) {
            if (j->loop == e->target) {
                if (e->a)
                    copy(f, j->result, consume(f, e->a));
                cleanup(f, j->mark, EXIT_PATH);
                jump(f, e->kind == E_BREAK ? j->done : j->head);
                return (Value){0};
            }
        }
        error(e->at, "missing loop target");
    case E_UNARY: {
        if (!const_eval && e->instance && eq(e->op, "&") && drop_free(f, e->a)) {
            Item *freeze = get(&lang_items, "freeze");
            if (!freeze || select_impl(NULL, type->base, named_type(T_TRAIT, freeze, (Types){0})).rank) {
                Type *instance = mono(e->at, e->instance, f->params);
                return (Value){.kind=ADDRESS, .symbol=global_object(instance), .type=type};
            }
        }
        Value v = load_expr(f, e->a);
        // A diverging operand leaves no place to borrow or dereference.
        if (!v.kind)
            return v;
        if (*e->op == '&')
            return address(f, v, type);
        if (*e->op == '*') {
            if (eq(e->op, "*box"))
                return unbox(f, v, type);
            return indirect(f, v, type);
        }
        return operation(f, e->op, v, (Value){0}, type);
    }
    case E_BINARY: return binary(f, e, type);
    case E_CAST: case E_COERCE: {
        Value v = consume(f, e->a);
        if (!v.kind)
            return v;
        if (v.kind == IMM && integer(type) && integer(v.type) && size_of(type) <= size_of(v.type))
            return immediate(type, v.bits);
        Value out = temp(f, type);
        if ((type->kind == T_FN || type->kind == T_PTR || integer(type)) &&
            (v.type->kind == T_ITEM || v.type->kind == T_CLOSURE)) {
            Function *fn = function_pointer(named_type(T_ITEM, v.type->def, v.type->args));
            Value addr = {.kind = ADDRESS, .type = fn->type, .symbol = &fn->sym};
            if (size_of(type) == 8)
                copy(f, out, addr);
            else
                emit(f, (Inst){.code=I_CAST, .dst=out, .a=addr});
        } else if (integer(type) && v.type->kind == T_ADT && v.type->def->kind == ENUM) {
            return discriminant(f, v, type);
        } else if (pointee(type) && pointee(v.type) && size_of(type) == 16 && size_of(v.type) == 8) {
            copy(f, part(out, 0, TY(USIZE)), v);
            Value meta;
            Type *src = pointee(v.type), *dst = pointee(type);
            while (dst->kind == T_ADT && src->def == dst->def &&
                   dst->def->kind == STRUCT && dst->def->fields.len) {
                int last = dst->def->fields.len - 1;
                src = mono(e->at, field_type(src, NULL, last), (Types){0});
                dst = mono(e->at, field_type(dst, NULL, last), (Types){0});
            }
            if (dst->kind == T_DYN) {
                Symbol *table = vtable(e->at, src, dst);
                meta = (Value){.kind = ADDRESS, .type = TY(USIZE), .symbol = table};
            } else if (dst->kind == T_SLICE && src->kind == T_ARRAY) {
                meta = immediate(TY(USIZE), src->args.v[0]->value);
            } else {
                error(e->at, "unsupported unsizing conversion");
            }
            copy(f, part(out, 8, TY(USIZE)), meta);
        } else if (pointee(v.type) && size_of(v.type) == 16) {
            if (pointee(type) && size_of(type) == 16)
                copy(f, out, v);
            else if (is_ptr(type))
                copy(f, out, part(v, 0, TY(USIZE)));
            else
                error(e->at, "invalid cast of wide pointer");
        } else if (e->kind == E_COERCE) {
            copy(f, out, v);
        } else {
            emit(f, (Inst){.code = I_CAST, .dst = out, .a = v});
        }
        return out;
    }
    case E_CALL: return call(f, e, type);
    case E_TRY: return try_expr(f, e);
    case E_LABEL: case E_TRY_BLOCK: {
        Jump j = {f->jumps, e, temp(f, type), 0, ++f->labels, f->cleanups.len};
        f->jumps = &j;
        copy(f, j.result, consume(f, e->a));
        end_scope(f, j.mark);
        label(f, j.done);
        f->jumps = j.outer;
        return j.result;
    }
    case E_CLOSURE: {
        Value dst = temp(f, type);
        Locals captures = e->item->sig->captures;
        for (int i = 0; i < captures.len; i++) {
            Local *cap = captures.v[i];
            Value src = load_expr(f, cap->place);
            Value place = field(f, dst, NULL, i);
            copy(f, place, cap->borrowed ? address(f, src, place.type) : move_out(f, src));
        }
        if (e->item->sig->generator) {
            copy(f, field(f, dst, NULL, captures.len), immediate(TY(U32), 0));
            copy(f, field(f, dst, NULL, captures.len+1), immediate(TY(BOOL), 0));
        }
        return dst;
    }
    case E_ARRAY: case E_REPEAT: case E_TUPLE: case E_STRUCT:
        return aggregate(f, e, type);
    case E_FIELD: {
        Value base = load_expr(f, e->a);
        return base.kind ? field(f, base, NULL, e->index) : base;
    }
    case E_INDEX: {
        Value base = load_expr(f, e->a);
        if (!base.kind)
            return base;
        Value i = load_expr(f, e->b);
        return i.kind ? subscript(f, base, i) : i;
    }
    case E_IF: case E_WHILE: case E_LOOP: case E_MATCH: case E_FOR:
        return control(f, e, type);
    case E_ASSERT: {
        int ok = ++f->labels;
        branch(f, I_JNZ, load_expr(f, e->a), ok);
        if (e->b)
            load_expr(f, e->b);
        emit(f, (Inst){.code = I_ABORT});
        label(f, ok);
        return immediate(UNIT, 0);
    }
    case E_ABORT:
        if (e->a)
            load_expr(f, e->a);
        emit(f, (Inst){.code = I_ABORT});
        return (Value){0};
    default:
        error(e->at, "unsupported expression lowering");
    }
}

Value load_expr(Frame *f, Expr *e) {
    Value v = eval(f, e);
    if (!v.kind || v.owner)
        return v;
    switch (e->kind) {
    case E_INDEX: case E_FIELD: case E_UNARY: case E_TRY:
        return v;
    case E_PATH:
        if (e->local || !e->item || e->item->kind == STATIC)
            return v;
        if (e->item->kind == CONST && needs_drop(v.type))
            v = save(f, v);
        break;
    default: break;
    }
    v = track(f, v, true);
    if (e->extend && f->initializer)
        extend_lifetime(v, f->initializer);
    initialized(f, v);
    return v;
}

// The compiler supplies Clone for tuples, callable items and closures.
static void clone_fields(Frame *f, Value src) {
    Type *type = f->result.type;
    if (type->kind == T_FN || type->kind == T_ITEM || type->kind == T_PATTERN) {
        copy(f, f->result, src);
        return;
    }
    Record rec = layout(type)->fields;
    for (int i = 0; i < rec.len; i++) {
        Member m = rec.fields[i];
        Types args = {0};
        PUSH(args, m.type);
        Function *clone = function(named_type(T_ITEM, f->fn->instance->def, args));
        Value arg = address(f, part(src, m.offset, m.type), clone->type->args.v[0]);
        Value dst = temp(f, m.type);
        Inst call = {.code=I_CALL, .dst=dst,
                     .a={.kind=ADDRESS, .symbol=&clone->sym, .type=clone->type}};
        PUSH(call.args, arg);
        emit(f, call);
        copy(f, part(f->result, m.offset, m.type), dst);
    }
}

Frame *lower(Function *fn) {
    Item *item = fn->instance->def;
    if (item->sig->generator && fn->prepared)
        return fn->prepared;
    if (item->sig->forward)
        return lower_forward(fn);
    bool ctor = item->kind == VARIANT || item->kind == STRUCT;
    Expr *body = ctor || lang(item, "clone_fn") ? NULL : check_body(item);
    Signature *sig = item->sig;
    Frame *f = NEW(Frame);
    f->fn = fn;
    f->params = fn->instance->args;
    f->at = item->at;
    f->result = temp(f, fn->type->base);
    // A tuple struct or enum variant can also be used as a first-class
    // function, e.g. iter.map(Some).
    if (ctor) {
        set_tag(f, f->result, item);
        for (int i = 0; i < fn->type->args.len; i++) {
            Value arg = temp(f, fn->type->args.v[i]);
            PUSH(f->inputs, arg);
            copy(f, field(f, f->result, item, i), arg);
        }
        emit(f, (Inst){.code=I_RETURN});
        return f;
    }
    if (!body) {
        Value ptr = temp(f, fn->type->args.v[0]);
        PUSH(f->inputs, ptr);
        clone_fields(f, indirect(f, ptr, f->result.type));
        emit(f, (Inst){.code=I_RETURN});
        return f;
    }
    // Allocate slots on binding. Captures alias the closure environment
    // and variables in unreachable blocks need no stack space.
    f->locals.v = ARRAY(Value, sig->locals.len);
    f->locals.len = sig->locals.len;
    f->bad_pattern = ++f->labels;
    for (int i = 0; i < fn->type->args.len; i++) {
        Value arg = temp(f, fn->type->args.v[i]);
        PUSH(f->inputs, arg);
        if (sig->closure && !i) {
            Value env = indirect(f, arg, arg.type->base);
            if (sig->generator) {
                Generator *g = f->gen = NEW(Generator);
                g->env = env;
                g->state = field(f, env, NULL, sig->captures.len);
                g->dropping = field(f, env, NULL, sig->captures.len+1);
                g->dispatch = ++f->labels;
                g->start = ++f->labels;
                g->done = ++f->labels;
                jump(f, g->dispatch);
                label(f, g->start);
            }
            if (sig->generator || fn->instance->value) {
                env = track(f, env, false);
                initialized(f, env);
            }
            for (int j = 0; j < sig->captures.len; j++) {
                Local *cap = sig->captures.v[j];
                Value v = field(f, env, NULL, j);
                if (cap->borrowed)
                    v = indirect(f, v, v.type->base);
                f->locals.v[cap->index] = v;
            }
        } else {
            arg = track(f, arg, false);
            initialized(f, arg);
            Pattern *p = sig->patterns.v[i];
            // The argument slot already owns a by-value parameter.
            if (p && p->kind == P_BIND && !p->by_ref && !p->parts.len)
                f->locals.v[p->local->index] = arg;
            else {
                pattern(f, p, arg, f->bad_pattern);
                commit(f, NULL);
            }
        }
    }
    if (sig->track_caller) {
        Item *loc = language_item(item->at, "panic_location");
        Type *type = named_type(T_ADT, loc, (Types){0});
        f->caller = temp(f, intern_type(pointer(T_REF, type, false)));
        PUSH(f->inputs, f->caller);
    }
    if (lang(item, "drop_glue"))
        drop_glue(f, f->inputs.v[0]);
    else if (f->gen) {
        cancel(f);
        consume(f, body);
    }
    else
        copy(f, f->result, consume(f, body));
    end_scope(f, 0);
    if (f->gen) {
        label(f, f->gen->done);
        copy(f, f->gen->state, immediate(TY(U32), UINT32_MAX));
        set_tag(f, f->result, language_item(item->at, "None"));
    }
    emit(f, (Inst){.code = I_RETURN});
    label(f, f->bad_pattern);
    emit(f, (Inst){.code = I_ABORT});
    elaborate_drops(f);
    return f;
}
