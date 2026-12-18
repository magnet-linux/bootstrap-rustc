#include "layout.h"

static int max(int a, int b) {
    return a < b ? b : a;
}

int align_up(int n, int align) {
    if (n < 0 || n > INT_MAX - align)
        fatal("object too large");
    return (n + align-1) & -align;
}

int size_of(Type *t) {
    Layout *l = layout(t);
    if (l->unsized)
        fatal("cannot determine static size of '%s'", type_name(t));
    return l->size;
}

int align_of(Type *t) {
    return layout(t)->align;
}

Record *record(Type *t, Item *variant) {
    Layout *l = layout(t);
    return variant && variant->kind == VARIANT ? &l->variants[variant->index] : &l->fields;
}

typedef struct {
    int align, pack;
    bool c, transparent, simd;
    Type *tag;
} Repr;

static Repr repr(Item *item) {
    Repr r = {.align = 1};
    for (int i = 0; i < item->attrs.len; i++) {
        Tok *a = item->attrs.v[i];
        if (!is(a, "repr"))
            continue;
        Tok *p = a[1].inner;
        while (p->kind) {
            Tok *name = ident(&p);
            if (is(name, "C"))
                r.c = true;
            else if (is(name, "transparent"))
                r.transparent = true;
            else if (is(name, "simd"))
                r.simd = true;
            else if (is(name, "Rust"))
                r.c = false;
            else if (is(name, "align") || is(name, "packed")) {
                int n = 1;
                if (is(p, "("))
                    n = int_literal(p++->inner, NULL);
                if (n < 1 || (n & (n-1)))
                    error(name, "invalid alignment");
                if (is(name, "align"))
                    r.align = max(r.align, n);
                else
                    r.pack = n;
            } else {
                r.tag = builtin_type(name->text);
                if (!r.tag || !integer(r.tag))
                    error(name, "unsupported representation '%s'", name->text);
            }
            if (p->kind)
                expect(&p, ",");
        }
    }
    return r;
}

static Record fields(Type *t, Item *def, Repr r, int prefix) {
    bool is_union = def && def->kind == UNION;
    int n = def ? def->fields.len : t->args.len;
    Record rec = {.len = n, .size = prefix, .align = r.align};
    rec.fields = ARRAY(Member, n);
    for (int i = 0; i < n; i++) {
        Type *ft = field_type(t, def, i);
        Type *f = mono(def ? def->at : NULL, ft, (Types){0});
        Layout *sub = layout(f);
        int align = sub->align;
        if (r.pack && align > r.pack)
            align = r.pack;
        rec.align = max(rec.align, align);
        int off = is_union ? 0 : align_up(rec.size, align);
        rec.fields[i] = (Member){f, off};
        if (sub->size > INT_MAX-off)
            fatal("record too large");
        rec.size = max(rec.size, off + sub->size);
        if (sub->unsized) {
            if (i != n-1)
                fatal("unsized field must be last");
            rec.unsized = true;
        }
        if (!is_union && sub->niche.count > rec.niche.count) {
            rec.niche = sub->niche;
            rec.niche.offset += off;
        }
    }
    if (r.simd) {
        int align = 1;
        while (align < rec.size)
            align *= 2;
        rec.align = max(rec.align, align);
    }
    rec.size = align_up(rec.size, rec.align);
    return rec;
}

static void use_fields(Layout *l, Record rec) {
    l->size = rec.size;
    l->align = rec.align;
    l->unsized = rec.unsized;
    l->niche = rec.niche;
}

Type *discriminant_type(Type *t) {
    if (t->kind != T_ADT || t->def->kind != ENUM)
        return TY(U8);
    Repr r = repr(t->def);
    return r.tag ? r.tag : TY(ISIZE);
}

static void enum_layout(Layout *l, Type *t, Repr r) {
    Items variants = t->def->members->items;
    int n = variants.len;
    l->variants = ARRAY(Record, n);
    int64_t lo = 0, hi = 0;
    uint64_t next = 0;
    int align = 1;
    for (int i = 0; i < n; i++) {
        Item *v = variants.v[i];
        if (v->body) {
            Type *tag = r.tag ? r.tag : TY(ISIZE);
            next = eval_scalar(&signature(t->def)->env, parse_one(v->scope, v->body), tag);
        }
        Record rec = fields(t, v, (Repr){.align=1}, 0);
        rec.discriminant = next++;
        l->variants[i] = rec;
        if ((int64_t)rec.discriminant < lo) lo = rec.discriminant;
        if ((int64_t)rec.discriminant > hi) hi = rec.discriminant;
        align = max(align, rec.align);
    }
    l->align = r.align;
    l->data_variant = -1;
    if (!r.c && !r.tag) {
        if (n < 2) {
            if (n)
                use_fields(l, l->variants[0]);
            l->align = max(l->align, r.align);
            l->size = align_up(l->size, l->align);
            return;
        }
        if (n == 2) {
            for (int i = 0; i < n; i++) {
                Record data = l->variants[i];
                if (!data.niche.count || l->variants[1-i].size)
                    continue;
                use_fields(l, data);
                l->align = max(max(l->align, align), r.align);
                l->size = align_up(l->size, l->align);
                l->data_variant = i;
                l->tag_size = data.niche.size;
                l->tag_offset = data.niche.offset;
                l->niche_value = l->niche.first++;
                l->niche.count--;
                return;
            }
        }
    }
    int tag = r.c ? 4 : 1;
    bool sign = lo < 0;
    while (tag < 8) {
        int64_t limit = INT64_C(1) << (8*tag - sign);
        if (lo >= -limit && hi < limit)
            break;
        tag *= 2;
    }
    if (r.tag) {
        tag = size_of(r.tag);
        sign = signed_int(r.tag);
    }
    if (tag > 8)
        error(t->def->at, "unsupported enum tag width");
    l->tag_signed = sign;
    l->tag_size = tag;
    l->align = max(l->align, max(tag, align));
    l->size = tag;
    int prefix = r.c ? align_up(tag, align) : tag;
    for (int i = 0; i < n; i++) {
        uint64_t d = l->variants[i].discriminant;
        Record rec = fields(t, variants.v[i], (Repr){.align=1}, prefix);
        rec.discriminant = d;
        l->variants[i] = rec;
        l->size = max(l->size, rec.size);
    }
    l->size = align_up(l->size, l->align);
    if (!sign && tag < 8) {
        uint64_t first = hi + 1;
        l->niche = (Niche){0, tag, first, (UINT64_C(1) << (8*tag)) - first};
    }
}

// The last field of a dynamically sized struct determines its metadata.
Type *struct_tail(Type *t) {
    t = prune(t);
    while (t->kind == T_ADT && t->def->kind == STRUCT && t->def->fields.len)
        t = normalize(NULL, field_type(t, NULL, t->def->fields.len-1));
    return t;
}

bool wide(Type *base) {
    Type *tail = struct_tail(base);
    return tail->kind == T_SLICE || tail->kind == T_STR || tail->kind == T_DYN;
}

static void compute(Layout *l, Type *t) {
    l->align = 1;
    switch (t->kind) {
    case T_BOOL: l->niche = (Niche){0, 1, 2, 254}; l->size = 1; return;
    case T_CHAR: l->niche = (Niche){0, 4, 0x110000, 0xffef0000}; l->size = l->align = 4; return;
    case T_U8: case T_I8: l->size = 1; return;
    case T_U16: case T_I16: case T_F16: l->size = l->align = 2; return;
    case T_U32: case T_I32: case T_F32: l->size = l->align = 4; return;
    case T_U64: case T_I64: case T_USIZE: case T_ISIZE: case T_F64:
        l->size = l->align = 8; return;
    case T_U128: case T_I128: case T_F128: l->size = l->align = 16; return;
    case T_NEVER: case T_ITEM: return;
    case T_FN: case T_REF: case T_PTR:
        l->align = 8;
        l->size = t->kind != T_FN && wide(t->base) ? 16 : 8;
        if (t->kind != T_PTR)
            l->niche = (Niche){0, 8, 0, 1};
        return;
    case T_ARRAY: {
        uint64_t count = t->args.v[0]->value;
        int size = size_of(t->base);
        if (size && count > (uint64_t)(INT_MAX/size))
            fatal("array too large");
        l->size = size * count;
        l->align = align_of(t->base);
        if (count)
            l->niche = layout(t->base)->niche;
        return;
    }
    case T_PATTERN:
        *l = *layout(t->base);
        l->niche = (Niche){0, t->base->kind == T_PTR ? 8 : l->size, t->value, 1};
        return;
    case T_DYN: case T_STR: case T_SLICE:
        l->unsized = true;
        if (t->kind == T_SLICE)
            l->align = align_of(t->base);
        return;
    case T_TUPLE:
        l->fields = fields(t, NULL, (Repr){.align=1}, 0);
        use_fields(l, l->fields);
        return;
    case T_CLOSURE: {
        if (!signature(t->def)->closure)
            return;
        Type *captures = signature(t->def)->inputs.v[0]->base;
        *l = *layout(mono(t->def->at, captures, t->args));
        if (t->def->sig->generator)
            layout_generator(t, l);
        return;
    }
    case T_ADT: {
        Item *def = t->def;
        Repr r = repr(def);
        if (def->kind == ENUM) {
            enum_layout(l, t, r);
        } else {
            l->fields = fields(t, def, r, 0);
            use_fields(l, l->fields);
            Tok *start = attribute(def->attrs, "rustc_layout_scalar_valid_range_start");
            if (start) {
                uint64_t n = int_literal(start[1].inner, NULL);
                if (n)
                    l->niche = (Niche){0, l->size > 8 ? 8 : l->size, 0, n};
            }
        }
        return;
    }
    default:
        fatal("unsupported layout for '%s'", type_name(t));
    }
}

Layout *layout(Type *t) {
    t = intern_type(t);
    if (t->layout) {
        if (t->layout->building)
            fatal("recursive layout of '%s'", type_name(t));
        return t->layout;
    }
    Arena *saved = arena;
    arena = &permanent;
    Layout *l = t->layout = NEW(Layout);
    l->building = true;
    compute(l, t);
    l->building = false;
    arena = saved;
    return l;
}
