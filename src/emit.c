#include "ir.h"
#include <ctype.h>

Symbols data_symbols;
static VEC(Function *) work;
static Function *current;

const char *link_name(Item *item) {
    const char *name = attr_string(item->attrs, "link_name");
    if (!name)
        name = attr_string(item->attrs, "export_name");
    if (!name)
        name = item->name;
    for (const char *p = name; *p; p++)
        if (!isalnum((unsigned char)*p) && !strchr("_.$", *p))
            error(item->at, "unsupported symbol name '%s'", name);
    return name;
}

static void schedule(Function *fn) {
    if (fn->scheduled || fn->sym.external || const_eval)
        return;
    fn->scheduled = true;
    Arena *saved = arena;
    arena = &permanent;
    PUSH(work, fn);
    arena = saved;
}

Function *function(Type *instance) {
    instance = intern_type(instance);
    instance = dispatch(instance);
    if (instance->function) {
        schedule(instance->function);
        return instance->function;
    }
    Arena *saved = arena;
    arena = &permanent;
    Function *fn = instance->function = NEW(Function);
    fn->instance = instance;
    fn->caller = current;
    Item *item = instance->def;
    Signature *sig = signature(item);
    Type *type = new_type(T_FN, mono(item->at, sig->result, instance->args));
    type->abi = item->abi;
    type->variadic = sig->variadic;
    for (int i = 0; i < sig->inputs.len; i++) {
        Type *arg = mono(item->at, sig->inputs.v[i], instance->args);
        PUSH(type->args, arg);
    }
    fn->type = intern_type(type);
    fn->sym.fn = fn;
    if (item->is_extern && attribute(item->attrs, "rustc_std_internal_symbol") &&
        !strncmp(item->name, "__rust_", 7)) {
        if (eq(item->name, "__rust_no_alloc_shim_is_unstable_v2")) {
            // This zero-argument allocator ABI marker has an empty body.
            fn->sym.name = ".Lallocator_marker";
        } else {
            const char *name = fmt("__rdl_%s", item->name+7);
            Item *def = get(&internal_symbols, name);
            if (!def || def->is_extern)
                error(item->at, "missing default allocator function '%s'", name);
            Function *impl = function(named_type(T_ITEM, def, (Types){0}));
            if (impl->type->args.len != type->args.len)
                error(item->at, "allocator argument count mismatch");
            for (int i = 0; i < type->args.len; i++)
                if (size_of(type->args.v[i]) != size_of(impl->type->args.v[i]))
                    error(item->at, "allocator argument size mismatch");
            arena = saved;
            return instance->function = impl;
        }
        fn->scheduled = true;
    } else if (item->is_extern) {
        fn->sym.name = link_name(item);
        fn->sym.external = true;
    } else {
        fn->sym.name = fmt(".Lfn%d", instance->id);
        if (attribute(item->attrs, "no_mangle") || attribute(item->attrs, "export_name"))
            fn->sym.name = link_name(item);
        schedule(fn);
    }
    arena = saved;
    return fn;
}

static void main_function(Crate *c, FILE *out) {
    TokenRefs attrs = c->root->attrs;
    for (int i = 0; i < attrs.len; i++) {
        Tok *a = attrs.v[i];
        if (is(a, "no_main"))
            error(a, "unsupported no_main entry point");
        if (is(a, "crate_type")) {
            Tok *value = a+1;
            expect(&value, "=");
            const char *kind = unquote(value, NULL);
            if (!eq(kind, "bin"))
                error(a, "unsupported output crate type '%s'", kind);
        }
    }
    Item *main = get(&c->root->members->values, "main");
    if (!main || main->kind != FN)
        error(c->root->at, "crate has no main function");
    Signature *sig = signature(main);
    Item *start = c->no_std ? NULL : get(&lang_items, "start");
    if (sig->env.args.len || sig->inputs.len ||
        (!start && sig->result != UNIT && sig->result != TY(NEVER)))
        error(main->at, "expected fn main() returning () or !");
    Function *entry = function_pointer(named_type(T_ITEM, main, (Types){0}));
    fprintf(out, ".text\n.globl main\n.type main,@function\nmain:\n"
                 "\tpushq %%rbp\n\tmovq %%rsp, %%rbp\n");
    if (start) {
        Types args = {0};
        PUSH(args, entry->type->base);
        Function *runtime = function(named_type(T_ITEM, start, args));
        fprintf(out, "\tmovq %%rsi, %%rdx\n\tmovslq %%edi, %%rsi\n"
                     "\tleaq %s(%%rip), %%rdi\n\txorl %%ecx, %%ecx\n\tcall %s\n",
                     entry->sym.name, runtime->sym.name);
    } else {
        fprintf(out, "\tcall %s\n\txorl %%eax, %%eax\n", entry->sym.name);
    }
    fprintf(out, "\tleave\n\tret\n.size main, .-main\n");
}

// Exports and #[used] statics (including std's argv initializer) are
// additional roots even if there are no references from Rust code.
static void exports(Scope *scope, Map *names) {
    for (int i = 0; i < scope->items.len; i++) {
        Item *def = scope->items.v[i];
        if (def->kind == MOD && def->members)
            exports(def->members, names);
        if (def->is_extern || (def->kind != FN && def->kind != STATIC))
            continue;
        bool exported = attribute(def->attrs, "no_mangle") || attribute(def->attrs, "export_name");
        if (def->kind == STATIC) {
            if (exported)
                error(def->at, "unsupported exported static");
            if (attribute(def->attrs, "used"))
                global_object(intern_type(named_type(T_ITEM, def, (Types){0})));
            continue;
        }
        if (!exported)
            continue;
        if (signature(def)->env.args.len)
            error(def->at, "unsupported generic exported function");
        const char *name = link_name(def);
        if (get(names, name))
            error(def->at, "duplicate exported symbol '%s'", name);
        put(names, name, def);
        function(named_type(T_ITEM, def, (Types){0}));
    }
}

void generate(Crate *c, FILE *out) {
    index_impls();
    if (c)
        main_function(c, out);
    else
        client_table(out);
    Map names = {0};
    put(&names, c ? "main" : "brc_clients", out);
    for (int i = 0; i < crates.cap; i++) {
        Crate *dep = crates.entries[i].value;
        if (dep && dep->root && dep->root->members)
            exports(dep->root->members, &names);
    }
    if (get(&internal_symbols, "__rust_no_alloc_shim_is_unstable_v2"))
        fprintf(out, ".Lallocator_marker:\n\tret\n");
    int scan = 0;
    for (int i = 0; i < work.len; i++) {
        current = work.v[i];
        Arena scratch = {0};
        arena = &scratch;
        if (verbose)
            fprintf(stderr, "emitting %s %s\n", current->sym.name, type_name(current->instance));
        Frame *f = lower(current);
        assembly(f, out);
        // Function addresses in promoted constants escape the evaluator.
        while (scan < data_symbols.len) {
            Symbol *s = data_symbols.v[scan++];
            for (int j = 0; j < s->relocs.len; j++) {
                Symbol *r = s->relocs.v[j].target;
                if (r->fn)
                    schedule(r->fn);
            }
        }
        arena = &permanent;
        release(&scratch);
    }
    data_section(out);
    fprintf(out, ".section .note.GNU-stack,\"\",@progbits\n");
    if (ferror(out))
        fatal("error writing assembly");
}

Value caller_location(Frame *f) {
    if (f->caller.kind)
        return f->caller;
    Tok *at = f->at;
    while (at->exp)
        at = at->exp->call;

    // Every instantiation of a generic call has the same source location.
    const char *key = fmt("%u", at->pos);
    Value *v = get(&at->file->locations, key);
    if (v)
        return *v;
    Arena *saved = arena;
    arena = &permanent;
    Item *loc = get(&lang_items, "panic_location");
    if (!loc)
        error(at, "missing panic location");
    Type *type = named_type(T_ADT, loc, (Types){0});
    Record fields = layout(type)->fields;
    if (fields.len < 3 || size_of(fields.fields[0].type) != 16)
        error(at, "unsupported Location representation");

    Symbol *file = at->file->path_symbol;
    if (!file) {
        file = at->file->path_symbol = NEW(Symbol);
        file->name = fmt(".Lfile%d", data_symbols.len);
        file->bytes = (char *)at->file->path;
        file->len = strlen(file->bytes)+1;
        PUSH(data_symbols, file);
    }

    int col;
    int line = line_number(at, &col);
    Symbol *s = NEW(Symbol);
    s->name = fmt(".Lloc%d", data_symbols.len);
    s->align = fields.align;
    s->len = fields.size;
    s->bytes = alloc(s->len);
    size_t n = file->len-1;
    PUSH(s->relocs, ((Reloc){fields.fields[0].offset, file}));
    memcpy(s->bytes + fields.fields[0].offset + 8, &n, 8);
    memcpy(s->bytes + fields.fields[1].offset, &line, 4);
    memcpy(s->bytes + fields.fields[2].offset, &col, 4);
    PUSH(data_symbols, s);
    Type *ref = intern_type(pointer(T_REF, type, false));
    v = NEW(Value);
    *v = (Value){.kind = ADDRESS, .symbol = s, .type = ref};
    put(&at->file->locations, str(key), v);
    arena = saved;
    return *v;
}
