#include "x86.h"

// Promote whole integer and pointer slots. An indirect operand reads the
// pointer slot even when the instruction writes through that pointer.
static bool promotable(Type *t) {
    int size = size_of(t);
    if (size != 1 && size != 2 && size != 4 && size != 8)
        return false;
    // Pattern types restrict the valid values of their base type.
    if (t->kind == T_PATTERN)
        return promotable(t->base);
    // A newtype or an enum represented entirely by its tag can use
    // the same register as the integer or pointer it contains.
    if (t->kind == T_ADT || t->kind == T_TUPLE || t->kind == T_CLOSURE) {
        Layout *l = layout(t);
        if (l->tag_size == size)
            return true;
        // Zero-sized fields contribute no bits to the representation.
        Type *field = NULL;
        for (int i = 0; i < l->fields.len; i++) {
            Type *member = l->fields.fields[i].type;
            if (!size_of(member))
                continue;
            if (field)
                return false;
            field = member;
        }
        return field && size == size_of(field) && promotable(field);
    }
    return integer(t) || t == TY(CHAR) || t == TY(BOOL) || t->kind == T_FN ||
           t->kind == T_REF || t->kind == T_PTR;
}

// Use 1 for inputs and k+2 for instruction k. A second write or taking
// the address rules out sharing (-1). Drop flags are written on entry.
static void record_write(Value v, int at) {
    if (v.kind == DIRECT) {
        Slot *s = v.slot;
        s->def = s->def || s->drop_flag ? -1 : at;
    }
}

// Remember the position only for a single argument or return use.
// An indirect destination is a read of its pointer, too.
static void record_read(Value v, int at) {
    if (v.kind == DIRECT || v.kind == INDIRECT)
        v.slot->use = v.slot->use ? -1 : at;
}

static void share_slots(Frame *f) {
    for (int k = 0; k < f->inputs.len; k++)
        record_write(f->inputs.v[k], 1);
    for (int k = 0; k < f->code.len; k++) {
        Inst *i = &f->code.v[k];
        record_write(i->dst, k+2);
        if (i->dst.kind == INDIRECT)
            record_read(i->dst, -1);
        record_read(i->a, -1);
        record_read(i->b, -1);
        record_read(i->count, -1);
        if (i->code == I_RETURN)
            record_read(f->result, k+2);
        for (int m = 0; m < i->args.len; m++)
            record_read(i->args.v[m], i->code == I_CALL ? k+2 : -1);
        if (i->code == I_ADDR)
            record_write(i->a, -1);
        if (i->code == I_ASM)
            return; // Inline assembly can also write its arguments.
    }

    // An unchanged input or the preceding instruction's sole definition
    // can supply the copy. No branch can skip it between loop iterations.
    // A temporary used only by the next call or return also needs no
    // copy. No write can intervene, and earlier aliases are known.
    for (int k = 0; k < f->code.len; k++) {
        Inst *i = &f->code.v[k];
        if (i->code != I_COPY || i->dst.kind != DIRECT || i->a.kind != DIRECT)
            continue;
        Slot *dst = i->dst.slot, *src = i->a.slot;
        if (dst->def != k+2 || dst->type != src->type || i->dst.offset ||
            i->a.offset || size_of(i->dst.type) != size_of(dst->type))
            continue;
        if (src->def == 1 || src->def == k+1 ||
            (dst->use == k+3 && src->def < k+2))
            dst->alias = src->alias ? src->alias : src;
    }
}

typedef struct Basic Basic;
typedef struct Pred {
    Basic *from;
    struct Pred *next;
} Pred;

struct Basic {
    int first, limit;
    Pred *preds;
    SSAValue *current;
};

typedef VEC(Basic *) Blocks;

static void edge(Blocks *work, Basic *from, Basic *to) {
    assert(to);
    if (!to->preds)
        PUSH(*work, to);
    Pred *p = NEW(Pred);
    p->from = from;
    p->next = to->preds;
    to->preds = p;
}

static bool jump(Opcode op) {
    return op == I_JUMP || op == I_JZ || op == I_JNZ;
}

static bool falls_through(Opcode op) {
    return op != I_JUMP && op != I_RETURN && op != I_ABORT;
}

// Block zero defines the arguments. A loop may jump back to the first
// instruction, but never back to the argument definitions.
static Basic *blocks(Frame *f, int *count) {
    Inst *code = f->code.v;
    int n = f->code.len;
    Basic *bb = ARRAY(Basic, n+2);
    Basic **labels = ARRAY(Basic *, f->labels+1);
    *count = 1;
    for (int k = 0; k < n;) {
        Basic *b = &bb[(*count)++];
        b->first = k;
        if (code[k].code == I_LABEL)
            labels[code[k].label] = b;
        do {
            Opcode op = code[k++].code;
            if (jump(op) || !falls_through(op))
                break;
        } while (k < n && code[k].code != I_LABEL);
        b->limit = k;
        // If a conditional branch skips just an unconditional jump,
        // invert the condition. No other edge enters the skipped jump.
        Inst *last = &code[k-1];
        if ((last->code == I_JZ || last->code == I_JNZ) && k+1 < n &&
            code[k].code == I_JUMP && code[k+1].code == I_LABEL &&
            code[k+1].label == last->label) {
            last->code = last->code == I_JZ ? I_JNZ : I_JZ;
            last->label = code[k++].label;
        }
    }
    Blocks work = {0};
    edge(&work, bb, bb+1);
    for (int j = 0; j < work.len; j++) {
        Basic *b = work.v[j];
        Inst *last = &code[b->limit-1];
        if (jump(last->code))
            edge(&work, b, labels[last->label]);
        if (falls_through(last->code) && b->limit < n)
            edge(&work, b, b+1);
    }

    // Remove unreachable blocks and copies of shared slots. Make the
    // implicit read of the result explicit at every return.
    int out = 0;
    for (int j = 1; j < *count; j++) {
        Basic *b = &bb[j];
        if (!b->preds)
            continue;
        int first = out;
        for (int k = b->first; k < b->limit; k++) {
            Inst *i = &code[k];
            if (i->code == I_COPY && i->dst.kind == DIRECT && i->dst.slot->alias)
                continue;
            if (i->code == I_JUMP && k+1 < n && code[k+1].code == I_LABEL &&
                code[k+1].label == i->label)
                continue;
            if (i->code == I_RETURN)
                i->a = f->result;
            if (out != k)
                code[out] = *i;
            out++;
        }
        b->first = first;
        b->limit = out;
    }
    f->code.len = out;
    return bb;
}

// Build a list of accesses per slot, in program order. Instruction k
// reads at 2*k+1 and writes at 2*k+2, so a dying operand can supply the
// result register. This also handles operations such as x = x + 1.
typedef struct Access {
    Value *value;
    int pos;
    Basic *block;
    struct Access *next;
} Access;

static bool whole_slot(Value *v) {
    Type *t = v->slot->type;
    return !v->offset && (v->type == t ||
           (size_of(v->type) == size_of(t) && promotable(v->type)));
}

static void access_slot(Basic *b, Value *v, int pos, bool memory) {
    if (v->kind != DIRECT && v->kind != INDIRECT)
        return;
    if (v->slot->alias)
        v->slot = v->slot->alias;
    Slot *s = v->slot;
    if (s->stack)
        return;
    if (memory || (v->kind == DIRECT && !whole_slot(v))) {
        s->stack = true;
        return;
    }
    Access *a = NEW(Access);
    *a = (Access){v, pos, b, s->accesses};
    s->accesses = a;
}

static void collect(Frame *f, Basic *bb, int count) {
    for (int j = count-1; j > 0; j--) {
        Basic *b = &bb[j];
        if (!b->preds)
            continue;
        for (int k = b->limit-1; k >= b->first; k--) {
            Inst *i = &f->code.v[k];
            int pos = 2*k+1;
            access_slot(b, &i->dst, pos + (i->dst.kind == DIRECT),
                        i->code == I_CALL && i->dst.kind == INDIRECT);
            access_slot(b, &i->a, pos, i->code == I_ADDR && i->a.kind == DIRECT);
            access_slot(b, &i->b, pos, false);
            access_slot(b, &i->count, pos, false);
            for (int m = 0; m < i->args.len; m++)
                access_slot(b, &i->args.v[m], pos, i->code == I_ASM);
        }
    }
    for (int j = 0; j < f->inputs.len; j++)
        access_slot(bb, &f->inputs.v[j], 0, false);
}

typedef struct {
    Basic *block;
    SSAValue *value;
} Phi;

typedef struct {
    VEC(SSAValue *) names;
    VEC(Phi) phis;
} SSA;

static SSAValue *define(SSA *g, Basic *b, Slot *s, int pos) {
    if (b->current && b->current->slot == s)
        b->current->kill = pos;
    SSAValue *v = b->current = NEW(SSAValue);
    v->home = v;
    v->slot = s;
    v->start = v->end = pos;
    PUSH(g->names, v);
    return v;
}

// A read before the first write in a block needs a value from its
// predecessors. Add a block parameter only when such a read occurs.
static SSAValue *read_name(SSA *g, Basic *b, Slot *s, int pos) {
    SSAValue *v = b->current;
    if (!v || v->slot != s) {
        v = define(g, b, s, 2*b->first);
        PUSH(g->phis, ((Phi){b, v}));
    }
    v->uses++;
    if (pos > v->end)
        v->end = pos;
    return v;
}

static SSAValue *root(SSAValue *v) {
    while (v != v->home) {
        v->home = v->home->home;
        v = v->home;
    }
    return v;
}

// Rename one variable at a time. The block's current definition is
// tagged by its slot, so we need no block-by-variable table.
static void rename_slot(SSA *g, Slot *s) {
    g->phis.len = 0;
    for (Access *a = s->accesses; a; a = a->next) {
        if (a->pos & 1) {
            a->value->ssa = read_name(g, a->block, s, a->pos);
            a->value->ssa->user = a->value;
        } else {
            a->value->ssa = define(g, a->block, s, a->pos);
        }
    }

    // All local writes are known now, including those on back edges.
    // Looking up an incoming value can add parameters to earlier blocks.
    // Each phi joins versions of the same original slot. They cannot
    // interfere, so assigning one home removes all edge moves.
    for (int j = 0; j < g->phis.len; j++) {
        Phi phi = g->phis.v[j];
        for (Pred *p = phi.block->preds; p; p = p->next) {
            Basic *b = p->from;
            // An untouched slot passes through this block unchanged. Its
            // incoming name can share the successor's phi immediately.
            if (!b->current || b->current->slot != s) {
                b->current = phi.value;
                if (2*b->first < phi.value->start)
                    phi.value->start = 2*b->first;
                PUSH(g->phis, ((Phi){b, phi.value}));
            }
            SSAValue *arg = read_name(g, b, s, 2*b->limit);
            root(arg)->home = root(phi.value);
        }
    }
}

// Forward a scalar copy to its only local use. A phi input counts as a
// use but has no local user. Stop at a new definition of the source
// slot, since both versions may need the same spill slot or phi home.
static void forward_copies(Frame *f) {
    for (int k = 0; k < f->code.len; k++) {
        Inst *i = &f->code.v[k];
        if (i->code != I_COPY || i->a.kind != DIRECT || i->dst.kind != DIRECT)
            continue;
        SSAValue *src = i->a.ssa, *dst = i->dst.ssa;
        if (!src || !dst || dst->uses != 1 || !dst->user ||
            (src->kill && src->kill <= dst->end))
            continue;
        src->user = dst->user;
        src->user->slot = src->slot;
        src->user->ssa = src;
        if (src->end < dst->end)
            src->end = dst->end;
        dst->elided = true;
    }
}

SSAValue **build_ssa(Frame *f) {
    share_slots(f);
    int count;
    Basic *bb = blocks(f, &count);
    for (int j = 0; j < f->slots.len; j++) {
        Slot *s = f->slots.v[j];
        s->stack = s->drop_flag || !promotable(s->type);
    }
    collect(f, bb, count);
    SSA g = {0};
    for (int j = 0; j < f->slots.len; j++) {
        Slot *s = f->slots.v[j];
        if (!s->stack)
            rename_slot(&g, s);
    }

    forward_copies(f);

    // Each phi operand is live through the end of its predecessor.
    // Combining these intervals covers every path, including loops.
    for (int j = 0; j < g.names.len; j++) {
        SSAValue *v = g.names.v[j];
        SSAValue *h = v->home = root(v);
        if (v->start < h->start)
            h->start = v->start;
        if (v->end > h->end)
            h->end = v->end;
    }
    SSAValue **starts = ARRAY(SSAValue *, f->code.len+1);
    for (int j = g.names.len-1; j >= 0; j--) {
        SSAValue *v = g.names.v[j];
        if (v == v->home && !v->elided) {
            v->next = starts[v->start/2];
            starts[v->start/2] = v;
        }
    }
    return starts;
}
