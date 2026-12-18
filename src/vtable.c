#include "ir.h"
#include "trait.h"

// A trait object is a (data, vtable) pair. Slots 0..2 hold the drop
// function, size and alignment. Supertrait methods come first.
typedef struct {
    Item *method;
    Type *trait;
} Method;
typedef VEC(Method) Methods;

static void collect(Methods *out, Type *trait, Type *self, int depth) {
    Item *def = trait->def;
    if (depth > 32)
        error(def->at, "cycle in supertraits");
    Env *env = &signature(def)->env;
    Types args = trait_args(self, trait);
    for (int i = 0; i < env->bounds.len; i++) {
        Bound b = env->bounds.v[i];
        if (same(env->self, b.subject))
            collect(out, subst(b.trait, args), self, depth+1);
    }
    Items items = def->members->items;
    for (int i = 0; i < items.len; i++) {
        Item *m = items.v[i];
        if (m->kind != FN || m->params.len)
            continue;
        Signature *sig = signature(m);
        if (!sig->has_receiver)
            continue;
        bool skip = false;
        for (int j = 0; j < sig->env.bounds.len; j++) {
            Bound b = sig->env.bounds.v[j];
            if (same(b.subject, env->self) && lang(b.trait->def, "sized"))
                skip = true;
        }
        for (int j = 0; j < out->len; j++)
            if (out->v[j].method == m && same(out->v[j].trait, trait))
                skip = true;
        if (!skip)
            PUSH(*out, ((Method){m, trait}));
    }
}

static Methods methods(Type *obj, Type *self) {
    Methods result = {0};
    for (int i = 0; i < obj->args.len; i++) {
        Type *trait = obj->args.v[i];
        if (trait->kind == T_TRAIT)
            collect(&result, trait, self, 0);
    }
    return result;
}

static Function *forwarder(Tok *at, Type *source, Item *method);

// A bare function pointer has no slot for #[track_caller]'s hidden
// argument. Call through a shim located at the function's definition.
Function *function_pointer(Type *instance) {
    Function *fn = function(instance);
    Item *def = fn->instance->def;
    if (!def->sig->track_caller)
        return fn;
    if (!fn->shim) {
        Arena *saved = arena;
        arena = &permanent;
        fn->shim = forwarder(def->at, fn->instance, NULL);
        arena = saved;
    }
    return function(fn->shim->instance);
}

Symbol *vtable(Tok *at, Type *source, Type *object) {
    static Map tables;
    const char *key = fmt("%u/%u", source->id, object->id);
    Symbol *sym = get(&tables, key);
    if (sym)
        return sym;
    Methods slots = methods(object, source);
    Arena *saved = arena;
    arena = &permanent;
    sym = NEW(Symbol);
    put(&tables, str(key), sym);
    sym->name = fmt(".Lvtable%d", tables.len);
    sym->align = 8;
    sym->len = (slots.len + 3) * 8;
    sym->bytes = alloc(sym->len);
    uint64_t size = size_of(source), align = align_of(source);
    memcpy(sym->bytes + 8, &size, 8);
    memcpy(sym->bytes + 16, &align, 8);
    if (needs_drop(source)) {
        Function *drop = drop_function(at, source);
        PUSH(sym->relocs, ((Reloc){0, &drop->sym}));
    }
    for (int i = 0; i < slots.len; i++) {
        Method m = slots.v[i];
        Types args = trait_args(source, m.trait);
        Type *fn = mono(at, named_type(T_ITEM, m.method, args), (Types){0});
        Function *body;
        if (fn_trait(m.trait->def))
            body = forwarder(at, source, m.method);
        else if (attribute(m.method->attrs, "track_caller"))
            body = function(fn);
        else
            body = function_pointer(fn);
        Symbol *target = &body->sym;
        PUSH(sym->relocs, ((Reloc){(i+3)*8, target}));
    }
    PUSH(data_symbols, sym);
    arena = saved;
    return sym;
}

bool virtual_call(Frame *f, Inst *call, Type *callee) {
    Type *obj = callee->args.v[0];
    Methods slots = methods(obj, obj);
    int i = 0;
    while (i < slots.len && slots.v[i].method != callee->def)
        i++;
    if (i == slots.len)
        return false; // An explicit impl for the object uses static dispatch.
    if (!call->args.len)
        error(f->at, "missing vtable method '%s'", callee->def->name);
    Value recv = call->args.v[0];
    if (size_of(recv.type) != 16)
        error(f->at, "unsupported virtual receiver");
    Value table = part(recv, 8, TY(USIZE));
    Value ptr = indirect(f, table, TY(USIZE));
    Type *fn = new_type(T_FN, call->dst.type);
    call->a = temp(f, fn);
    copy(f, call->a, part(ptr, 8*(i+3), fn));
    call->args.v[0] = part(recv, 0, TY(USIZE));
    if (attribute(callee->def->attrs, "track_caller")) {
        Value loc = caller_location(f);
        PUSH(call->args, loc);
    }
    return true;
}

// Closure bodies use a hidden environment pointer. Adapt a function
// pointer, item or closure to the uniform (data, args...) vtable ABI.
static Function *forwarder(Tok *at, Type *source, Item *method) {
    Item *item = NEW(Item);
    item->kind = FN;
    item->name = "<call shim>";
    item->at = at;
    item->parent = method;
    Signature *sig = item->sig = NEW(Signature);
    sig->forward = source;
    Type *fn = callable(NULL, source);
    if (!fn)
        error(at, "'%s' is not callable", type_name(source));
    sig->result = fn->base;
    if (method)
        PUSH(sig->inputs, pointer(T_PTR, source, true));
    for (int i = 0; i < fn->args.len; i++)
        PUSH(sig->inputs, fn->args.v[i]);
    return function(named_type(T_ITEM, item, (Types){0}));
}

static void dynamic(Frame *f, Value data, Values args, Value dst, Type *obj, bool once) {
    Type *trait = NULL;
    for (int i = 0; i < obj->args.len; i++) {
        Type *b = obj->args.v[i];
        if (b->kind == T_TRAIT && fn_trait(b->def)) {
            trait = b;
            break;
        }
    }
    if (!trait)
        error(f->at, "missing callable trait");
    if (once)
        trait = named_type(T_TRAIT, language_item(f->at, "fn_once"), trait->args);
    const char *name = lang(trait->def, "fn") ? "call" :
                       lang(trait->def, "fn_mut") ? "call_mut" : "call_once";
    Item *method = get(&trait->def->members->values, name);
    Type *callee = named_type(T_ITEM, method, trait_args(obj, trait));
    Inst i = {.code=I_CALL, .dst=dst};
    PUSH(i.args, data);
    for (int j = 0; j < args.len; j++)
        PUSH(i.args, args.v[j]);
    if (!virtual_call(f, &i, callee))
        error(f->at, "missing callable vtable method");
    emit(f, i);
}

void invoke_callable(Frame *f, Value source, Values args, Value dst, bool once) {
    Type *t = source.type;
    if (t->kind == T_ADT && lang(t->def, "owned_box")) {
        Type *inner = t->args.v[0];
        if (inner->kind == T_DYN) {
            for (int i = 0; i < inner->args.len; i++)
                once |= lang(inner->args.v[i]->def, "fn_once");
        } else if (inner->kind == T_CLOSURE) {
            once |= inner->def->sig->once;
        }
        if (once)
            source = move_out(f, source);
        Value ptr = part(source, 0, pointer(T_PTR, inner, true));
        if (inner->kind == T_DYN)
            dynamic(f, ptr, args, dst, inner, once);
        else
            invoke_callable(f, indirect(f, ptr, inner), args, dst, once);
        // call_once takes ownership of the environment. Only the
        // allocation and its allocator remain in the box.
        if (once)
            drop_record(f, source);
        return;
    }
    if (t->kind == T_REF && (t->base->kind != T_ADT || lang(t->base->def, "owned_box"))) {
        if (t->base->kind == T_DYN)
            dynamic(f, source, args, dst, t->base, false);
        else
            invoke_callable(f, indirect(f, source, t->base), args, dst, false);
        return;
    }
    Inst call = {.code=I_CALL, .dst=dst};
    if (t->kind == T_CLOSURE || t->kind == T_ITEM) {
        Type *inst = named_type(T_ITEM, t->def, t->args);
        if (t->kind == T_CLOSURE && t->def->sig->closure) {
            if (!t->def->sig->generator && (once || t->def->sig->once)) {
                source = move_out(f, source);
                inst->value = 1;
            }
            Value env = address(f, source, pointer(T_PTR, t, true));
            PUSH(call.args, env);
        }
        Function *fn = function(inst);
        call.a = (Value){.kind=ADDRESS, .symbol=&fn->sym, .type=fn->type};
    } else if (t->kind == T_FN) {
        call.a = source;
    } else if (t->kind == T_ADT || t->kind == T_REF) {
        Types fields = {0};
        for (int i = 0; i < args.len; i++)
            PUSH(fields, args.v[i].type);
        Type *tuple = intern_type(tuple_type(fields));
        Value packed = temp(f, tuple);
        Record record = layout(tuple)->fields;
        for (int i = 0; i < args.len; i++)
            copy(f, part(packed, record.fields[i].offset, fields.v[i]), args.v[i]);
        Item *trait = language_item(f->at, once ? "fn_once" : "fn_mut");
        Item *method = get(&trait->members->values, once ? "call_once" : "call_mut");
        Types params = {0};
        PUSH(params, t);
        PUSH(params, tuple);
        Function *fn = function(named_type(T_ITEM, method, params));
        call.a = (Value){.kind=ADDRESS, .symbol=&fn->sym, .type=fn->type};
        Value recv = once ? move_out(f, source) : address(f, source, fn->type->args.v[0]);
        PUSH(call.args, recv);
        PUSH(call.args, packed);
        emit(f, call);
        return;
    } else {
        error(f->at, "unsupported callable '%s'", type_name(t));
    }
    for (int j = 0; j < args.len; j++)
        PUSH(call.args, args.v[j]);
    emit(f, call);
}

Frame *lower_forward(Function *fn) {
    Item *item = fn->instance->def;
    Frame *f = NEW(Frame);
    f->fn = fn;
    f->at = item->at;
    f->result = temp(f, fn->type->base);
    for (int i = 0; i < fn->type->args.len; i++) {
        Value input = temp(f, fn->type->args.v[i]);
        PUSH(f->inputs, input);
    }
    if (item->parent) {
        Value source = indirect(f, f->inputs.v[0], item->sig->forward);
        Values rest = {.v=f->inputs.v+1, .len=f->inputs.len-1};
        invoke_callable(f, source, rest, f->result, lang(item->parent->parent, "fn_once"));
    } else {
        Value source = immediate(item->sig->forward, 0);
        invoke_callable(f, source, f->inputs, f->result, false);
    }
    emit(f, (Inst){.code=I_RETURN});
    return f;
}
