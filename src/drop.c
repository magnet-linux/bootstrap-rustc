#include "ir.h"
#include "trait.h"

bool destructor(Type *type) {
    Item *drop = get(&lang_items, "drop");
    if (type->kind != T_ADT || !drop)
        return false;
    Type *trait = named_type(T_TRAIT, drop, (Types){0});
    return select_impl(NULL, type, trait).impl != NULL;
}

static bool record_needs_drop(Record *r) {
    for (int i = 0; i < r->len; i++)
        if (needs_drop(r->fields[i].type))
            return true;
    return false;
}

static bool compute_drop(Type *t, Layout *l) {
    switch (t->kind) {
    case T_DYN: return true;
    case T_ARRAY: return t->args.v[0]->value && needs_drop(t->base);
    case T_SLICE: return needs_drop(t->base);
    case T_ADT:
        if (lang(t->def, "manually_drop"))
            return false;
        if (destructor(t))
            return true;
        if (t->def->kind == UNION)
            return false;
        if (t->def->kind == ENUM) {
            for (int i = 0; i < t->def->members->items.len; i++)
                if (record_needs_drop(&l->variants[i]))
                    return true;
            return false;
        }
        return record_needs_drop(&l->fields);
    case T_TUPLE: case T_CLOSURE:
        return record_needs_drop(&l->fields);
    default: return false;
    }
}

bool needs_drop(Type *t) {
    Layout *l = layout(t);
    if (!l->drop)
        l->drop = compute_drop(t, l) ? 1 : -1;
    return l->drop > 0;
}

Function *drop_function(Tok *at, Type *type) {
    Types args = {0};
    PUSH(args, type);
    return function(named_type(T_ITEM, language_item(at, "drop_glue"), args));
}

static void call(Frame *f, Value target, Value arg) {
    Inst i = {.code = I_CALL, .dst = temp(f, UNIT), .a = target};
    PUSH(i.args, arg);
    emit(f, i);
}

static void direct(Frame *f, Function *fn, Value arg) {
    Value target = {.kind = ADDRESS, .symbol = &fn->sym, .type = fn->type};
    call(f, target, arg);
}

void drop_value(Frame *f, Value v) {
    if (!needs_drop(v.type))
        return;
    Function *drop = drop_function(f->at, v.type);
    direct(f, drop, address(f, v, drop->type->args.v[0]));
}

static void drop_fields(Frame *f, Record *r, Value obj) {
    for (int i = 0; i < r->len; i++) {
        Member m = r->fields[i];
        drop_value(f, member_place(f, obj, m));
    }
}

static void drop_elements(Frame *f, Value ptr, Type *type) {
    Type *elem = type->base;
    Value n = type->kind == T_ARRAY ? immediate(TY(USIZE), type->args.v[0]->value)
                                    : part(ptr, 8, TY(USIZE));
    Value i = temp(f, TY(USIZE));
    copy(f, i, immediate(TY(USIZE), 0));
    int again = ++f->labels, done = ++f->labels;
    emit(f, (Inst){.code=I_LABEL, .label=again});
    Value cond = operation(f, "<", i, n, TY(BOOL));
    emit(f, (Inst){.code=I_JZ, .a=cond, .label=done});
    Value offset = operation(f, "*", i, immediate(TY(USIZE), size_of(elem)), TY(USIZE));
    Value place = operation(f, "+", part(ptr, 0, TY(USIZE)), offset, TY(USIZE));
    direct(f, drop_function(f->at, elem), place);
    copy(f, i, operation(f, "+", i, immediate(TY(USIZE), 1), TY(USIZE)));
    emit(f, (Inst){.code=I_JUMP, .label=again});
    emit(f, (Inst){.code=I_LABEL, .label=done});
}

void drop_glue(Frame *f, Value ptr) {
    Type *type = ptr.type->base;
    if (!needs_drop(type))
        return;
    if (type->kind == T_DYN) {
        Value table = part(ptr, 8, TY(USIZE));
        Value fn = temp(f, new_type(T_FN, UNIT));
        copy(f, fn, indirect(f, table, fn.type));
        int done = ++f->labels;
        emit(f, (Inst){.code=I_JZ, .a=fn, .label=done});
        call(f, fn, part(ptr, 0, TY(USIZE)));
        emit(f, (Inst){.code=I_LABEL, .label=done});
        return;
    }
    if (type->kind == T_ARRAY || type->kind == T_SLICE) {
        drop_elements(f, ptr, type);
        return;
    }
    Value obj = indirect(f, ptr, type);
    if (type->kind == T_CLOSURE && type->def->sig->generator) {
        Member dropping = layout(type)->fields.fields[type->def->sig->captures.len+1];
        copy(f, part(obj, dropping.offset, TY(BOOL)), immediate(TY(BOOL), 1));
        Function *fn = function(named_type(T_ITEM, type->def, type->args));
        Value target = {.kind=ADDRESS, .symbol=&fn->sym, .type=fn->type};
        Inst i = {.code=I_CALL, .dst=temp(f, fn->type->base), .a=target};
        PUSH(i.args, ptr);
        emit(f, i);
        return;
    }
    if (lang(type->def, "owned_box")) {
        Type *elem = type->args.v[0];
        Type *p = pointer(T_PTR, elem, true);
        drop_value(f, indirect(f, part(obj, 0, p), elem));
    }
    drop_record(f, obj);
}

void drop_record(Frame *f, Value obj) {
    Type *type = obj.type;
    if (destructor(type)) {
        Item *trait = language_item(f->at, "drop");
        Item *method = get(&trait->members->values, "drop");
        Types args = {0};
        PUSH(args, type);
        Function *fn = function(named_type(T_ITEM, method, args));
        direct(f, fn, address(f, obj, fn->type->args.v[0]));
    }
    Layout *l = layout(type);
    if (type->kind == T_ADT && type->def->kind == ENUM) {
        Items cases = type->def->members->items;
        int done = ++f->labels;
        for (int i = 0; i < cases.len; i++) {
            int next = ++f->labels;
            Value test = test_tag(f, obj, cases.v[i]);
            emit(f, (Inst){.code=I_JZ, .a=test, .label=next});
            drop_fields(f, &l->variants[i], obj);
            emit(f, (Inst){.code=I_JUMP, .label=done});
            emit(f, (Inst){.code=I_LABEL, .label=next});
        }
        emit(f, (Inst){.code=I_LABEL, .label=done});
    } else if (type->kind != T_ADT || type->def->kind != UNION) {
        drop_fields(f, &l->fields, obj);
    }
}
