#include "ir.h"

// Each local or temporary that owns resources has a drop flag. An
// additional flag for a field is needed only if it can be moved out.
// Build the field tree during lowering and emit the actual cleanups
// afterwards, when all moves (including those in loops) are known.
typedef struct Owner {
    struct Owner *parent, *children, *next;
    Item *variant;
    int index;
    Value flag;
    Expr *initializer;
    bool temporary, split, moved;
} Owner;

Value track(Frame *f, Value v, bool temporary) {
    if (!v.kind || !needs_drop(v.type))
        return v;
    assert(!v.owner);
    v.owner = NEW(Owner);
    v.owner->temporary = temporary;
    PUSH(f->cleanups, v);
    return v;
}

void extend_lifetime(Value v, Expr *initializer) {
    Owner *o = v.owner;
    if (!o)
        return;
    while (o->parent)
        o = o->parent;
    if (o->temporary) {
        o->temporary = false;
        o->initializer = initializer;
    }
}

Value project(Value base, Value field, Item *variant, int index) {
    Owner *root = base.owner;
    if (variant && variant->kind != VARIANT)
        variant = NULL;
    if (!root || !needs_drop(field.type))
        return field;
    for (Owner *o = root->children; o; o = o->next)
        if (o->variant == variant && o->index == index) {
            field.owner = o;
            return field;
        }
    Owner *o = field.owner = NEW(Owner);
    o->parent = root;
    o->variant = variant;
    o->index = index;
    o->next = root->children;
    root->children = o;
    return field;
}

void initialized(Frame *f, Value v) {
    if (v.owner)
        emit(f, (Inst){.code=I_STATE, .a=v, .label=1});
}

Value move_out(Frame *f, Value v) {
    if (v.owner) {
        Owner *o = v.owner;
        o->moved = true;
        while (o->parent) {
            o = o->parent;
            o->split = true;
        }
        emit(f, (Inst){.code=I_STATE, .a=v, .label=0});
        v.owner = NULL;
    }
    return v;
}

void replace_value(Frame *f, Value lhs, Value rhs) {
    if (lhs.owner)
        emit(f, (Inst){.code=I_DROP, .a=lhs});
    else
        drop_value(f, lhs);
    copy(f, lhs, rhs);
    initialized(f, lhs);
}

// An extended temporary belongs to the enclosing let, even if created
// inside a nested block or match arm. Locals in the arm still drop there.
static bool retain(Frame *f, Value v, Cleanup mode) {
    if (mode == END_STATEMENT)
        return !v.owner->temporary;
    return mode == END_SCOPE && f->initializer && v.owner->initializer == f->initializer;
}

void cleanup(Frame *f, int mark, Cleanup mode) {
    for (int i = f->cleanups.len-1; i >= mark; i--) {
        Value v = f->cleanups.v[i];
        if (!v.owner) {
            assert(mode == EXIT_PATH);
            drop_value(f, v);
        } else if (!retain(f, v, mode)) {
            emit(f, (Inst){.code=I_DROP, .a=v});
        }
    }
    // A return/break also emits cleanups, but the fall-through path
    // still owns its variables.
    if (mode != EXIT_PATH) {
        int n = mark;
        for (int i = mark; i < f->cleanups.len; i++) {
            Value v = f->cleanups.v[i];
            if (retain(f, v, mode))
                f->cleanups.v[n++] = v;
        }
        f->cleanups.len = n;
    }
}

static Value flag(Frame *f, Owner *o) {
    if (!o->flag.kind) {
        o->flag = temp(f, TY(BOOL));
        o->flag.slot->drop_flag = true;
    }
    return o->flag;
}

static void state(Frame *f, Owner *o, bool live) {
    if (!o->parent || o->moved || o->split)
        copy(f, flag(f, o), immediate(TY(BOOL), live));
    if (o->split)
        for (Owner *p = o->children; p; p = p->next)
            state(f, p, live);
}

static void destroy(Frame *f, Value v);

static void fields(Frame *f, Value v, Item *variant) {
    Record *rec = record(v.type, variant);
    for (int i = 0; i < rec->len; i++) {
        Member m = rec->fields[i];
        if (!needs_drop(m.type))
            continue;
        Value sub = project(v, member_place(f, v, m), variant, i);
        destroy(f, sub);
    }
}

static void destroy(Frame *f, Value v) {
    Owner *o = v.owner;
    int done = ++f->labels;
    if (!o->parent || o->moved || o->split) {
        emit(f, (Inst){.code=I_JZ, .a=flag(f, o), .label=done});
        copy(f, flag(f, o), immediate(TY(BOOL), 0));
    }
    if (!o->split) {
        drop_value(f, v);
    } else if (lang(v.type->def, "owned_box")) {
        // Moving out of *box transfers the pointee. The box itself
        // still owns the allocation and its allocator.
        Type *elem = v.type->args.v[0];
        Value p = part(v, 0, pointer(T_PTR, elem, true));
        destroy(f, project(v, indirect(f, p, elem), NULL, -1));
        drop_record(f, v);
    } else if (v.type->kind == T_ARRAY) {
        Type *elem = v.type->base;
        for (int i = 0; i < (int)v.type->args.v[0]->value; i++) {
            Value sub = part(v, i*size_of(elem), elem);
            destroy(f, project(v, sub, NULL, i));
        }
    } else if (destructor(v.type)) {
        error(f->at, "cannot partially move a value with a destructor");
    } else if (v.type->kind == T_ADT && v.type->def->kind == ENUM) {
        Items cases = v.type->def->members->items;
        for (int i = 0; i < cases.len; i++) {
            Item *variant = cases.v[i];
            int next = ++f->labels;
            Value test = test_tag(f, v, variant);
            emit(f, (Inst){.code=I_JZ, .a=test, .label=next});
            fields(f, v, variant);
            emit(f, (Inst){.code=I_JUMP, .label=done});
            emit(f, (Inst){.code=I_LABEL, .label=next});
        }
    } else {
        fields(f, v, NULL);
    }
    emit(f, (Inst){.code=I_LABEL, .label=done});
}

void elaborate_drops(Frame *f) {
    Inst *code = f->code.v;
    int n = f->code.len;
    f->code.v = NULL;
    f->code.len = f->code.cap = 0;
    for (int i = 0; i < n; i++) {
        Inst inst = code[i];
        f->at = inst.at;
        if (inst.code == I_STATE)
            state(f, inst.a.owner, inst.label);
        else if (inst.code == I_DROP)
            destroy(f, inst.a);
        else
            PUSH(f->code, inst);
    }
}
