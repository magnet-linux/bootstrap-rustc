#include "ir.h"

// x86-64 System V. The stack pointer is fixed throughout a function.
// Outgoing stack arguments precede the local slots. rbp still addresses
// incoming stack arguments when an over-aligned local requires realignment.
static FILE *out;
static Frame *frame;

static void ins(const char *format, ...) PRINTF(1, 2);
static void ins(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    fputc('\t', out);
    vfprintf(out, format, ap);
    fputc('\n', out);
    va_end(ap);
}

static const char *regs[][4] = {
    {"%al", "%ax", "%eax", "%rax"}, {"%cl", "%cx", "%ecx", "%rcx"},
    {"%dl", "%dx", "%edx", "%rdx"}, {"%dil", "%di", "%edi", "%rdi"},
    {"%sil", "%si", "%esi", "%rsi"}, {"%r8b", "%r8w", "%r8d", "%r8"},
    {"%r9b", "%r9w", "%r9d", "%r9"}, {"%r10b", "%r10w", "%r10d", "%r10"}
};
enum { AX, CX, DX, DI, SI, R8, R9, R10 };
static const int params[] = {DI, SI, DX, CX, R8, R9};
static const char suffix[] = "bwlq";

static int width(int size) {
    switch (size) {
    case 1: return 0;
    case 2: return 1;
    case 4: return 2;
    case 8: return 3;
    default: error(frame->at, "unsupported scalar width %d", size);
    }
}

static const char *mem(Value v) {
    if (v.kind == DIRECT)
        return fmt("%d(%%rsp)", v.slot->offset + v.offset);
    if (v.kind == INDIRECT) {
        ins("movq %d(%%rsp), %%r11", v.slot->offset);
        return fmt("%d(%%r11)", v.offset);
    }
    error(frame->at, "expected addressable operand");
}

static void addr(Value v, const char *reg) {
    if (v.kind == INDIRECT && !v.offset)
        ins("movq %d(%%rsp), %s", v.slot->offset, reg);
    else
        ins("leaq %s, %s", mem(v), reg);
}

static void load(Value v, int reg) {
    const char *r = regs[reg][3];
    int size = size_of(v.type);
    if (size > 8)
        error(frame->at, "unsupported scalar load of '%s'", type_name(v.type));
    bool sign = signed_int(v.type);
    if (v.kind == ADDRESS) {
        if (v.symbol->tls) {
            ins("movq %%fs:0, %s", r);
            ins("addq $%s@TPOFF, %s", v.symbol->name, r);
        } else if (v.symbol->external)
            ins("movq %s@GOTPCREL(%%rip), %s", v.symbol->name, r);
        else
            ins("leaq %s(%%rip), %s", v.symbol->name, r);
    } else if (v.kind == IMM) {
        uint64_t bits = v.bits;
        if (size && size < 8) {
            int shift = 64-8*size;
            bits <<= shift;
            bits = sign ? (uint64_t)((int64_t)bits >> shift) : bits >> shift;
        }
        ins("movq $%" PRIu64 ", %s", bits, r);
    } else if (size == 8) {
        ins("movq %s, %s", mem(v), r);
    } else if (size == 4 && !sign) {
        ins("movl %s, %s", mem(v), regs[reg][2]);
    } else {
        ins("mov%c%cq %s, %s", sign ? 's' : 'z', suffix[width(size)], mem(v), r);
    }
}

static void store(Value v, int reg) {
    int w = width(size_of(v.type));
    ins("mov%c %s, %s", suffix[w], regs[reg][w], mem(v));
}

static bool wide_integer(Type *t) {
    return t->kind == T_U128 || t->kind == T_I128;
}

static Value half(Value v, int i) {
    if (v.kind == IMM)
        return immediate(TY(U64), v.bits >> (64*i));
    return part(v, 8*i, TY(U64));
}

static void load_wide(Value v, int lo, int hi) {
    if (wide_integer(v.type)) {
        load(half(v, 0), lo);
        load(half(v, 1), hi);
    } else {
        load(v, lo);
        if (signed_int(v.type)) {
            ins("movq %s, %s", regs[lo][3], regs[hi][3]);
            ins("sarq $63, %s", regs[hi][3]);
        } else {
            ins("xorl %s, %s", regs[hi][2], regs[hi][2]);
        }
    }
}

static void store_wide(Value dst) {
    store(half(dst, 0), AX);
    store(half(dst, 1), DX);
}

static void bit_count(Inst *i) {
    int n = size_of(i->a.type)*8;
    bool lead = i->op[2] == 'l';
    const char *scan = lead ? "bsrq" : "bsfq";
    if (n == 128) {
        load_wide(i->a, AX, DX);
        if (lead)
            ins("xchgq %%rax, %%rdx");
        ins("movq $%d, %%r8", lead ? -1 : 64);
        ins("%s %%rdx, %%rcx", scan);
        ins("cmovzq %%r8, %%rcx");
        ins("addq $%d, %%rcx", lead ? -64 : 64);
    } else {
        load(i->a, AX);
        if (n < 64) {
            ins("shlq $%d, %%rax", 64-n);
            ins("shrq $%d, %%rax", 64-n);
        }
        ins("movq $%d, %%rcx", lead ? -1 : n);
    }
    ins("%s %%rax, %%rax", scan);
    ins("cmovzq %%rcx, %%rax");
    if (lead) {
        ins("negq %%rax");
        ins("addq $%d, %%rax", n == 128 ? 63 : n-1);
    }
    store(i->dst, AX);
}

static void emit_wide(Inst *i) {
    const char *op = i->op;
    bool sign = signed_int(i->a.type);
    load_wide(i->a, AX, DX);
    if (i->code == I_UNARY) {
        if (eq(op, "-")) {
            ins("negq %%rax");
            ins("adcq $0, %%rdx");
            ins("negq %%rdx");
        } else {
            ins("notq %%rax");
            ins("notq %%rdx");
        }
        store_wide(i->dst);
        return;
    }
    load_wide(i->b, CX, R8);
    if (eq(op, "<<") || eq(op, ">>")) {
        if (eq(op, "<<")) {
            ins("shldq %%cl, %%rax, %%rdx");
            ins("shlq %%cl, %%rax");
            ins("xorl %%r9d, %%r9d");
            ins("testb $64, %%cl");
            ins("cmovnz %%rax, %%rdx");
            ins("cmovnz %%r9, %%rax");
        } else {
            ins("shrdq %%cl, %%rdx, %%rax");
            ins("%sq %%cl, %%rdx", sign ? "sar" : "shr");
            if (sign) {
                ins("movq %%rdx, %%r9");
                ins("sarq $63, %%r9");
            } else {
                ins("xorl %%r9d, %%r9d");
            }
            ins("testb $64, %%cl");
            ins("cmovnz %%rdx, %%rax");
            ins("cmovnz %%r9, %%rdx");
        }
    } else if (eq(op, "+") || eq(op, "-")) {
        ins("%sq %%rcx, %%rax", *op == '+' ? "add" : "sub");
        ins("%sq %%r8, %%rdx", *op == '+' ? "adc" : "sbb");
    } else if (eq(op, "*")) {
        ins("imulq %%rax, %%r8");
        ins("imulq %%rcx, %%rdx");
        ins("addq %%rdx, %%r8");
        ins("mulq %%rcx");
        ins("addq %%r8, %%rdx");
    } else if (eq(op, "/") || eq(op, "%")) {
        ins("movq %%rax, %%rdi");
        ins("movq %%rdx, %%rsi");
        ins("movq %%rcx, %%rdx");
        ins("movq %%r8, %%rcx");
        ins("call __%s%sti3@PLT", sign ? "" : "u", *op == '/' ? "div" : "mod");
    } else if (eq(op, "&") || eq(op, "|") || eq(op, "^")) {
        const char *mn = *op == '&' ? "and" : *op == '|' ? "or" : "xor";
        ins("%sq %%rcx, %%rax", mn);
        ins("%sq %%r8, %%rdx", mn);
    } else {
        if (eq(op, "==") || eq(op, "!=")) {
            ins("xorq %%rcx, %%rax");
            ins("xorq %%r8, %%rdx");
            ins("orq %%rdx, %%rax");
            ins("set%s %%al", eq(op, "==") ? "e" : "ne");
        } else {
            if (eq(op, ">") || eq(op, "<=")) {
                ins("cmpq %%rax, %%rcx");
                ins("sbbq %%rdx, %%r8");
            } else {
                ins("cmpq %%rcx, %%rax");
                ins("sbbq %%r8, %%rdx");
            }
            const char *cc = op[1] == '=' ? (sign ? "ge" : "ae") : (sign ? "l" : "b");
            ins("set%s %%al", cc);
        }
        store(i->dst, AX);
        return;
    }
    store_wide(i->dst);
}

static void move_bytes(const char *dst, const char *src, int n) {
    ins("leaq %s, %%rdi", dst);
    ins("leaq %s, %%rsi", src);
    ins("movl $%d, %%ecx", n);
    ins("rep movsb");
}

static void emit_copy(Value dst, Value src) {
    int n = size_of(dst.type);
    if (!n)
        return;
    // A store to memory can encode a signed 32-bit immediate at most.
    if (src.kind == IMM && (n < 8 || (n == 8 && (int64_t)src.bits == (int32_t)src.bits))) {
        uint64_t bits = src.bits & (UINT64_MAX >> (64 - 8*n));
        ins("mov%c $%" PRIu64 ", %s", suffix[width(n)], bits, mem(dst));
        return;
    }
    if (src.kind == IMM || src.kind == ADDRESS) {
        if (wide_integer(src.type)) {
            load_wide(src, AX, DX);
            store_wide(dst);
            return;
        }
        load(src, AX);
        store(dst, AX);
        return;
    }
    if (n > 32) {
        addr(dst, "%rdi");
        addr(src, "%rsi");
        ins("movl $%d, %%ecx", n);
        ins("rep movsb");
        return;
    }
    for (int off = 0; off < n;) {
        int size = 8;
        while (size > n-off)
            size /= 2;
        int w = width(size);
        Value a = src, b = dst;
        a.offset += off;
        b.offset += off;
        ins("mov%c %s, %s", suffix[w], mem(a), regs[AX][w]);
        ins("mov%c %s, %s", suffix[w], regs[AX][w], mem(b));
        off += size;
    }
}

static const char *fp_suffix(Type *t) {
    if (t == TY(F32)) return "ss";
    if (t == TY(F64)) return "sd";
    error(frame->at, "unsupported floating-point operation on '%s'", type_name(t));
}

static void fp_load(Value v, int xmm) {
    load(v, AX);
    ins("movq %%rax, %%xmm%d", xmm);
}

static void fp_binary(Inst *i) {
    const char *s = fp_suffix(i->a.type);
    const char *op = i->op;
    fp_load(i->a, 0);
    fp_load(i->b, 1);
    if (eq(op, "+")) ins("add%s %%xmm1, %%xmm0", s);
    else if (eq(op, "-")) ins("sub%s %%xmm1, %%xmm0", s);
    else if (eq(op, "*")) ins("mul%s %%xmm1, %%xmm0", s);
    else if (eq(op, "/")) ins("div%s %%xmm1, %%xmm0", s);
    else if (eq(op, "%")) ins("call %s@PLT", i->a.type == TY(F32) ? "fmodf" : "fmod");
    else {
        // Unordered comparisons set CF, ZF and PF. Test 'above' for
        // both directions so that neither ordering holds for NaNs.
        if (*op == '<')
            ins("ucomi%s %%xmm0, %%xmm1", s);
        else
            ins("ucomi%s %%xmm1, %%xmm0", s);
        if (eq(op, "==") || eq(op, "!=")) {
            ins("setnp %%cl");
            ins("sete %%al");
            ins("andb %%cl, %%al");
            if (*op == '!')
                ins("xorb $1, %%al");
        } else if (*op == '<' || *op == '>') {
            ins("set%s %%al", op[1] ? "ae" : "a");
        } else {
            error(i->at, "unsupported float operator '%s'", op);
        }
        store(i->dst, AX);
        return;
    }
    ins("mov%s %%xmm0, %s", s, mem(i->dst));
}

static void fp_limit(double x) {
    uint64_t bits;
    memcpy(&bits, &x, 8);
    ins("movq $%" PRIu64 ", %%rcx", bits);
    ins("movq %%rcx, %%xmm1");
}

static void fp_cast(Inst *i) {
    Type *from = i->a.type, *to = i->dst.type;
    if (from == to) {
        emit_copy(i->dst, i->a);
        return;
    }
    if (floating(from)) {
        fp_load(i->a, 0);
        const char *s = fp_suffix(from);
        if (floating(to)) {
            const char *d = fp_suffix(to);
            ins("cvt%s2%s %%xmm0, %%xmm0", s, d);
            ins("mov%s %%xmm0, %s", d, mem(i->dst));
            return;
        }
        if (!integer(to))
            error(i->at, "unsupported conversion from float");
        if (from == TY(F32))
            ins("cvtss2sd %%xmm0, %%xmm0");
        bool sign = signed_int(to);
        int n = 8*size_of(to);
        U128 max = ~(U128)0 >> (128 - n + sign);
        U128 min = sign ? ~max : 0;
        ins("xorl %%eax, %%eax");
        if (n == 128)
            ins("xorl %%edx, %%edx");
        ins("ucomisd %%xmm0, %%xmm0");
        ins("jp 3f");
        fp_limit((double)(I128)min);
        ins("movq $%" PRIu64 ", %%rax", (uint64_t)min);
        if (n == 128)
            ins("movq $%" PRIu64 ", %%rdx", (uint64_t)(min >> 64));
        ins("ucomisd %%xmm1, %%xmm0");
        ins("jbe 3f");
        fp_limit((double)max + 1.0);
        ins("movq $%" PRIu64 ", %%rax", (uint64_t)max);
        if (n == 128)
            ins("movq $%" PRIu64 ", %%rdx", (uint64_t)(max >> 64));
        ins("ucomisd %%xmm1, %%xmm0");
        ins("jae 3f");
        if (n == 128) {
            ins("call __fix%sdfti@PLT", sign ? "" : "uns");
            ins("3:");
            store_wide(i->dst);
            return;
        }
        if (n == 64 && !sign) {
            fp_limit(0x1p63);
            ins("ucomisd %%xmm1, %%xmm0");
            ins("jb 2f");
            ins("subsd %%xmm1, %%xmm0");
            ins("cvttsd2siq %%xmm0, %%rax");
            ins("btsq $63, %%rax");
            ins("jmp 3f");
            ins("2:");
        }
        ins("cvttsd2siq %%xmm0, %%rax");
        ins("3:");
        store(i->dst, AX);
        return;
    }
    const char *s = fp_suffix(to);
    if (!integer(from))
        error(i->at, "unsupported conversion to float");
    if (size_of(from) == 16) {
        load_wide(i->a, DI, SI);
        ins("call __float%sti%sf@PLT", signed_int(from) ? "" : "un", to == TY(F64) ? "d" : "s");
        ins("mov%s %%xmm0, %s", s, mem(i->dst));
        return;
    }
    load(i->a, AX);
    if (!signed_int(from) && size_of(from) == 8) {
        // Shift a large u64 into the signed range, preserving the
        // discarded sticky bit for round-to-nearest-even.
        ins("testq %%rax, %%rax");
        ins("jns 1f");
        ins("movq %%rax, %%rcx");
        ins("shrq %%rax");
        ins("andl $1, %%ecx");
        ins("orq %%rcx, %%rax");
        ins("cvtsi2%sq %%rax, %%xmm0", s);
        ins("add%s %%xmm0, %%xmm0", s);
        ins("jmp 2f");
        ins("1:");
    }
    ins("cvtsi2%sq %%rax, %%xmm0", s);
    ins("2:");
    ins("mov%s %%xmm0, %s", s, mem(i->dst));
}

// All stores and read-modify-write operations have sequentially
// consistent ordering. On x86-64 aligned scalar loads need only mov.
static void atomic_op(Inst *i) {
    const char *op = i->op;
    if (eq(op, "fence") || eq(op, "singlethreadfence")) {
        ins("mfence");
        return;
    }
    if (i->args.len < 2)
        error(i->at, "invalid atomic operation");
    Value ptr = i->args.v[0], src = i->args.v[1];
    Type *type = ptr.type->base;
    int w = width(size_of(type));
    char s = suffix[w];
    const char *ax = regs[AX][w], *cx = regs[CX][w], *dx = regs[DX][w];
    load(ptr, DI);
    if (eq(op, "cxchg") || eq(op, "cxchgweak")) {
        load(src, AX);
        load(i->args.v[2], CX);
        ins("lock cmpxchg%c %s, (%%rdi)", s, cx);
        ins("sete %%cl");
        Record rec = layout(i->dst.type)->fields;
        store(part(i->dst, rec.fields[0].offset, type), AX);
        store(part(i->dst, rec.fields[1].offset, TY(BOOL)), CX);
        return;
    }
    load(src, CX);
    if (eq(op, "store") || eq(op, "xchg")) {
        ins("xchg%c %s, (%%rdi)", s, cx);
        if (eq(op, "xchg"))
            store(i->dst, CX);
    } else if (eq(op, "xadd") || eq(op, "xsub")) {
        if (eq(op, "xsub"))
            ins("neg%c %s", s, cx);
        ins("lock xadd%c %s, (%%rdi)", s, cx);
        store(i->dst, CX);
    } else {
        ins("mov%c (%%rdi), %s", s, ax);
        ins("1:");
        ins("mov%c %s, %s", s, ax, dx);
        if (eq(op, "and") || eq(op, "or") || eq(op, "xor")) {
            ins("%s%c %s, %s", op, s, cx, dx);
        } else if (eq(op, "nand")) {
            ins("and%c %s, %s", s, cx, dx);
            ins("not%c %s", s, dx);
        } else {
            const char *cc = eq(op, "max") ? "ge" : eq(op, "min") ? "le" :
                             eq(op, "umax") ? "ae" : eq(op, "umin") ? "be" : NULL;
            if (!cc)
                error(i->at, "unsupported atomic operation '%s'", op);
            ins("cmp%c %s, %s", s, cx, ax);
            ins("j%s 2f", cc);
            ins("mov%c %s, %s", s, cx, dx);
            ins("2:");
        }
        ins("lock cmpxchg%c %s, (%%rdi)", s, dx);
        ins("jne 1b");
        store(i->dst, AX);
    }
}

static void inline_asm(Inst *inst) {
    Expr *e = inst->expr;
    int *reg = ARRAY(int, e->args.len);
    bool used[R10+1] = {0};
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < e->args.len; i++) {
            Tok *at = e->args.v[i]->at;
            if ((at->kind == STRING) == pass)
                continue;
            int r = -1;
            if (!pass) {
                const char *name = unquote(at, NULL);
                for (int j = 0; j <= R10; j++)
                    for (int w = 0; w < 4; w++)
                        if (eq(regs[j][w]+1, name))
                            r = j;
            } else if (is(at, "reg") || is(at, "reg_byte")) {
                for (int j = R10; j >= 0; j--)
                    if (!used[j]) {
                        r = j;
                        break;
                    }
            }
            if (r < 0 || used[r])
                error(at, "unsupported or conflicting assembly register '%s'", at->text);
            used[r] = true;
            reg[i] = r;
        }
    }
    for (int i = 0; i < e->args.len; i++) {
        Value v = inst->args.v[2*i];
        if (v.kind)
            load(v, reg[i]);
    }
    if (!e->name)
        ins(".intel_syntax noprefix");
    const char *p = e->op;
    while (*p) {
        if ((*p == '{' || *p == '}') && p[1] == *p) {
            fputc(*p, out);
            p += 2;
        } else if (*p == '{') {
            char *end;
            long n = strtol(++p, &end, 10);
            if (end == p) {
                end += strcspn(p, ":}");
                n = 0;
                while (n < e->args.len) {
                    Tok *name = e->args.v[n]->name;
                    if (name && strlen(name->text) == (size_t)(end-p) &&
                        !strncmp(p, name->text, end-p))
                        break;
                    n++;
                }
            }
            if (n < 0 || n >= e->args.len)
                error(e->at, "unsupported assembly placeholder");
            p = end;
            int w = is(e->args.v[n]->at, "reg_byte") ? 0 : 3;
            if (*p == ':') {
                const char *mod = "lxer";
                const char *pos = p[1] ? strchr(mod, p[1]) : NULL;
                if (!pos)
                    error(e->at, "unsupported assembly register modifier");
                w = pos-mod;
                p += 2;
            }
            if (*p++ != '}')
                error(e->at, "unterminated assembly placeholder");
            fputs(regs[reg[n]][w] + !e->name, out);
        } else {
            fputc(*p++, out);
        }
    }
    ins(".att_syntax prefix");
    for (int i = 0; i < e->args.len; i++) {
        Value v = inst->args.v[2*i+1];
        if (v.kind)
            store(v, reg[i]);
    }
}

static void emit_binary(Inst *i) {
    Type *t = i->a.type;
    bool sign = signed_int(t);
    const char *op = i->op;
    load(i->a, AX);
    load(i->b, CX);
    if (eq(op, "+")) ins("addq %%rcx, %%rax");
    else if (eq(op, "-")) ins("subq %%rcx, %%rax");
    else if (eq(op, "*")) ins("imulq %%rcx, %%rax");
    else if (eq(op, "&")) ins("andq %%rcx, %%rax");
    else if (eq(op, "|")) ins("orq %%rcx, %%rax");
    else if (eq(op, "^")) ins("xorq %%rcx, %%rax");
    else if (eq(op, "<<") || eq(op, ">>")) {
        if (size_of(t) < 8)
            ins("andl $%d, %%ecx", 8*size_of(t)-1);
        ins("%sq %%cl, %%rax", eq(op, "<<") ? "shl" : sign ? "sar" : "shr");
    } else if (eq(op, "/") || eq(op, "%")) {
        if (sign) {
            ins("cqto");
            ins("idivq %%rcx");
        } else {
            ins("xorl %%edx, %%edx");
            ins("divq %%rcx");
        }
        if (eq(op, "%"))
            ins("movq %%rdx, %%rax");
    } else {
        const char *cc;
        if (eq(op, "==")) cc = "e";
        else if (eq(op, "!=")) cc = "ne";
        else if (eq(op, "<")) cc = sign ? "l" : "b";
        else if (eq(op, "<=")) cc = sign ? "le" : "be";
        else if (eq(op, ">")) cc = sign ? "g" : "a";
        else if (eq(op, ">=")) cc = sign ? "ge" : "ae";
        else error(i->at, "unsupported binary operation '%s'", op);
        ins("cmpq %%rcx, %%rax");
        ins("set%s %%al", cc);
    }
    store(i->dst, AX);
}

// System V classifies an aggregate one eightbyte at a time. Integer
// fields take precedence when they share an eightbyte with a float.
typedef struct {
    int reg[2], words, stack; // 0..5 are integer registers, 6..13 are SSE
} Arg;
typedef struct {
    int used, sse, bytes, align;
    bool sret;
} Abi;
typedef enum { NO_CLASS, SSE, INTEGER_CLASS } Class;

static bool classify(Class cls[2], Type *t, int off) {
    int size = size_of(t);
    if (!size)
        return true;
    if (off + size > 16 || off % align_of(t))
        return false;
    if (t->kind == T_ARRAY) {
        for (int i = 0; i < (int)t->args.v[0]->value; i++)
            if (!classify(cls, t->base, off+i*size_of(t->base)))
                return false;
        return true;
    }
    if (t->kind == T_ADT || t->kind == T_TUPLE || t->kind == T_CLOSURE) {
        Record r = layout(t)->fields;
        if (r.len) {
            for (int i = 0; i < r.len; i++)
                if (!classify(cls, r.fields[i].type, off+r.fields[i].offset))
                    return false;
            return true;
        }
    }
    if (t == TY(F16) || t == TY(F128))
        error(frame->at, "unsupported ABI for '%s'", type_name(t));
    for (int i = off/8; i <= (off+size-1)/8; i++)
        if (cls[i] != INTEGER_CLASS)
            cls[i] = floating(t) ? SSE : INTEGER_CLASS;
    return true;
}

static Abi abi(Type *result) {
    Class cls[2] = {0};
    bool sret = !classify(cls, result, 0);
    return (Abi){.used = sret, .sret = sret};
}

// Stack displacements and the immediate for subq are signed 32-bit values.
static int stack_offset(int base, int bytes) {
    if (bytes > INT_MAX - base)
        error(frame->at, "stack frame too large");
    return base + bytes;
}

static Arg arg(Abi *a, Type *type) {
    int bytes = align_up(size_of(type), 8);
    int words = bytes/8;
    Class cls[2] = {0};
    if (classify(cls, type, 0)) {
        Arg result = {.words=words, .stack=-1};
        int used = a->used, sse = a->sse;
        for (int i = 0; i < words; i++)
            result.reg[i] = cls[i] == SSE ? 6+sse++ : used++;
        if (used <= 6 && sse <= 8) {
            a->used = used;
            a->sse = sse;
            return result;
        }
    }
    if (align_of(type) > a->align)
        a->align = align_of(type);
    int off = align_up(a->bytes, align_of(type));
    a->bytes = stack_offset(off, bytes);
    return (Arg){.words=words, .stack=off};
}

static const char *abi_reg(int index, bool result) {
    if (index >= 6)
        return fmt("%%xmm%d", index-6);
    if (result)
        return index ? "%rdx" : "%rax";
    return regs[params[index]][3];
}

static void transfer_result(Value v, bool returning) {
    // Avoid reading uninitialized padding above a narrow return value.
    if (size_of(v.type) < 8 && (integer(v.type) || v.type == TY(BOOL) || v.type == TY(CHAR))) {
        if (returning)
            load(v, AX);
        else
            store(v, AX);
        return;
    }
    Abi a = {0};
    Arg loc = arg(&a, v.type);
    for (int j = 0; j < loc.words; j++) {
        const char *reg = abi_reg(loc.reg[j], true);
        const char *place = mem(part(v, j*8, TY(U64)));
        ins("movq %s, %s", returning ? place : reg, returning ? reg : place);
    }
}

static void emit_call(Inst *call) {
    Abi a = abi(call->dst.type);
    Values args = call->args;
    Arg *locs = ARRAY(Arg, args.len);
    for (int i = 0; i < args.len; i++) {
        Value v = args.v[i];
        Arg loc = locs[i] = arg(&a, v.type);
        if (loc.stack < 0)
            continue;
        if (v.kind == IMM && wide_integer(v.type)) {
            load_wide(v, AX, DX);
            ins("movq %%rax, %d(%%rsp)", loc.stack);
            ins("movq %%rdx, %d(%%rsp)", loc.stack+8);
        } else if (size_of(v.type) <= 8 && v.kind != DIRECT) {
            load(v, AX);
            ins("movq %%rax, %d(%%rsp)", loc.stack);
        } else {
            move_bytes(fmt("%d(%%rsp)", loc.stack), mem(v), size_of(v.type));
        }
    }
    if (a.sret)
        addr(call->dst, "%rdi");
    for (int i = 0; i < args.len; i++) {
        Arg loc = locs[i];
        if (loc.stack >= 0 || !loc.words)
            continue;
        Value v = args.v[i];
        if (v.kind == IMM && wide_integer(v.type)) {
            load_wide(v, params[loc.reg[0]], params[loc.reg[1]]);
        } else if (v.kind == DIRECT && loc.reg[0] < 6 && size_of(v.type) < 8 &&
                   (integer(v.type) || v.type == TY(BOOL) || v.type == TY(CHAR))) {
            load(v, params[loc.reg[0]]);
        } else if (v.kind == DIRECT) {
            for (int j = 0; j < loc.words; j++)
                ins("movq %d(%%rsp), %s", v.slot->offset + v.offset + j*8,
                    abi_reg(loc.reg[j], false));
        } else if (loc.reg[0] >= 6) {
            fp_load(v, loc.reg[0]-6);
        } else {
            load(v, params[loc.reg[0]]);
        }
    }
    if (call->a.type->variadic)
        ins("movl $%d, %%eax", a.sse);
    if (call->a.kind == ADDRESS) {
        Symbol *sym = call->a.symbol;
        ins("call %s%s", sym->name, sym->external ? "@PLT" : "");
    } else {
        ins("call *%s", mem(call->a));
    }
    if (!a.sret)
        transfer_result(call->dst, false);
}

// Use 1 for inputs and k+2 for instruction k. A second write or taking
// the address rules out sharing (-1). Drop flags are written on entry.
static void record_write(Value v, int at) {
    if (v.kind == DIRECT) {
        Slot *s = v.slot;
        s->def = s->def || s->drop_flag ? -1 : at;
    }
}

static void share_slots(Frame *f) {
    for (int k = 0; k < f->inputs.len; k++)
        record_write(f->inputs.v[k], 1);
    for (int k = 0; k < f->code.len; k++) {
        Inst *i = &f->code.v[k];
        record_write(i->dst, k+2);
        if (i->code == I_ADDR)
            record_write(i->a, -1);
        if (i->code == I_ASM)
            return; // Inline assembly can also write its arguments.
    }

    // Share a whole slot with an unchanged argument or the preceding
    // instruction's result. In the latter case no branch can skip the
    // copy between iterations of a loop.
    for (int k = 0; k < f->code.len; k++) {
        Inst *i = &f->code.v[k];
        if (i->code != I_COPY || i->dst.kind != DIRECT || i->a.kind != DIRECT)
            continue;
        Slot *dst = i->dst.slot, *src = i->a.slot;
        if (dst->def != k+2 || dst->type != src->type || i->dst.offset ||
            i->a.offset || size_of(i->dst.type) != size_of(dst->type))
            continue;
        if (src->def == 1 || src->def == k+1)
            dst->alias = src->alias ? src->alias : src;
    }
}

static int sret_offset, frame_size;

static void prologue(Frame *f) {
    int size = 0, align = 16;
    for (int i = 0; i < f->code.len; i++) {
        Inst *call = &f->code.v[i];
        if (call->code != I_CALL)
            continue;
        Abi a = abi(call->dst.type);
        for (int j = 0; j < call->args.len; j++)
            arg(&a, call->args.v[j].type);
        if (a.align > align)
            align = a.align;
        if (a.bytes > size)
            size = a.bytes;
    }
    Abi a = abi(f->result.type);
    if (a.sret) {
        sret_offset = size;
        size = stack_offset(size, 8);
    }
    for (int i = 0; i < f->slots.len; i++) {
        Slot *slot = f->slots.v[i];
        if (slot->alias)
            continue;
        int n = align_of(slot->type);
        if (n > align)
            align = n;
        slot->offset = align_up(size, n);
        size = stack_offset(slot->offset, align_up(size_of(slot->type), 8));
    }
    for (int i = 0; i < f->slots.len; i++) {
        Slot *slot = f->slots.v[i];
        if (slot->alias)
            slot->offset = slot->alias->offset;
    }
    // The return address already occupies eight bytes. Only dynamic
    // realignment needs a frame pointer to recover the incoming stack.
    if (align > 16) {
        ins("pushq %%rbp");
        ins("movq %%rsp, %%rbp");
        ins("andq $-%d, %%rsp", align);
        ins("subq $%d, %%rsp", align_up(size, align));
        frame_size = 0;
    } else {
        frame_size = align_up(stack_offset(size, 8), 16)-8;
        ins("subq $%d, %%rsp", frame_size);
    }
    if (a.sret)
        ins("movq %%rdi, %d(%%rsp)", sret_offset);
    for (int i = 0; i < f->slots.len; i++)
        if (f->slots.v[i]->drop_flag)
            ins("movb $0, %d(%%rsp)", f->slots.v[i]->offset);
    Arg *locs = ARRAY(Arg, f->inputs.len);
    for (int i = 0; i < f->inputs.len; i++) {
        Value v = f->inputs.v[i];
        Arg loc = locs[i] = arg(&a, v.type);
        if (loc.stack < 0)
            for (int j = 0; j < loc.words; j++)
                ins("movq %s, %d(%%rsp)", abi_reg(loc.reg[j], false), v.slot->offset + j*8);
    }
    for (int i = 0; i < f->inputs.len; i++) {
        Arg loc = locs[i];
        Value v = f->inputs.v[i];
        if (loc.stack >= 0) {
            int base = frame_size ? frame_size+8 : 16;
            const char *src = fmt("%d(%s)", stack_offset(base, loc.stack),
                                  frame_size ? "%rsp" : "%rbp");
            move_bytes(mem(v), src, size_of(v.type));
        }
    }
}

static void epilogue(Value v) {
    int n = size_of(v.type);
    if (abi(v.type).sret) {
        ins("movq %d(%%rsp), %%rax", sret_offset);
        move_bytes("(%rax)", mem(v), n);
    } else {
        transfer_result(v, true);
    }
    if (frame_size)
        ins("addq $%d, %%rsp", frame_size);
    else
        ins("leave");
    ins("ret");
}

void assembly(Frame *f, FILE *stream) {
    frame = f;
    out = stream;
    unsigned id = f->fn->instance->id;
    const char *name = f->fn->sym.name;
    if (*name != '.')
        fprintf(out, ".globl %s\n", name);
    fprintf(out, "\n# %s\n.type %s,@function\n%s:\n", f->fn->instance->def->name, name, name);
    share_slots(f);
    prologue(f);
    for (int n = 0; n < f->code.len; n++) {
        Inst *i = &f->code.v[n];
        f->at = i->at;
        switch (i->code) {
        case I_COPY:
            if (i->dst.kind != DIRECT || !i->dst.slot->alias)
                emit_copy(i->dst, i->a);
            break;
        case I_ADDR:
            addr(i->a, "%rax");
            store(i->dst, AX);
            break;
        case I_CAST:
            if (floating(i->a.type) || floating(i->dst.type))
                fp_cast(i);
            else if (wide_integer(i->dst.type)) {
                load_wide(i->a, AX, DX);
                store_wide(i->dst);
            } else {
                load(wide_integer(i->a.type) ? half(i->a, 0) : i->a, AX);
                store(i->dst, AX);
            }
            break;
        case I_UNARY:
            if (floating(i->a.type)) {
                fp_suffix(i->a.type);
                load(i->a, AX);
                ins("btcq $%d, %%rax", size_of(i->a.type)*8 - 1);
                store(i->dst, AX);
                break;
            }
            if (!strncmp(i->op, "ctlz", 4) || !strncmp(i->op, "cttz", 4)) {
                bit_count(i);
                break;
            }
            if (eq(i->op, "bswap")) {
                if (wide_integer(i->a.type)) {
                    load_wide(i->a, DX, AX);
                    ins("bswapq %%rax");
                    ins("bswapq %%rdx");
                    store_wide(i->dst);
                } else {
                    load(i->a, AX);
                    ins("bswapq %%rax");
                    ins("shrq $%d, %%rax", 64-8*size_of(i->a.type));
                    store(i->dst, AX);
                }
                break;
            }
            if (eq(i->op, "ctpop")) {
                if (wide_integer(i->a.type)) {
                    load_wide(i->a, DI, SI);
                    ins("call __popcountti2@PLT");
                } else {
                    load(i->a, DI);
                    int shift = 64-8*size_of(i->a.type);
                    if (shift) {
                        ins("shlq $%d, %%rdi", shift);
                        ins("shrq $%d, %%rdi", shift);
                    }
                    ins("call __popcountdi2@PLT");
                }
                store(i->dst, AX);
                break;
            }
            if (wide_integer(i->a.type)) {
                emit_wide(i);
                break;
            }
            load(i->a, AX);
            if (eq(i->op, "-")) ins("negq %%rax");
            else if (i->a.type == TY(BOOL)) ins("xorq $1, %%rax");
            else ins("notq %%rax");
            store(i->dst, AX);
            break;
        case I_BINARY:
            if (floating(i->a.type))
                fp_binary(i);
            else if (wide_integer(i->a.type))
                emit_wide(i);
            else
                emit_binary(i);
            break;
        case I_LABEL:
            fprintf(out, ".L%u_%d:\n", id, i->label);
            break;
        case I_JUMP:
            ins("jmp .L%u_%d", id, i->label);
            break;
        case I_JZ: case I_JNZ:
            if (i->a.kind == DIRECT || i->a.kind == INDIRECT)
                ins("cmp%c $0, %s", suffix[width(size_of(i->a.type))], mem(i->a));
            else {
                load(i->a, AX);
                ins("testq %%rax, %%rax");
            }
            ins("%s .L%u_%d", i->code == I_JZ ? "jz" : "jnz", id, i->label);
            break;
        case I_STATE: case I_DROP: fatal("unexpanded cleanup");
        case I_ASM: inline_asm(i); break;
        case I_X86: ins("%s", i->op); break;
        case I_XMM:
            ins("movdqu %s, %%xmm0", mem(i->a));
            if (!i->b.kind) {
                ins("pmovmskb %%xmm0, %%eax");
                store(i->dst, AX);
                break;
            }
            ins("movdqu %s, %%xmm1", mem(i->b));
            if (!i->count.kind)
                ins("%s %%xmm1, %%xmm0", i->op);
            else
                ins("pclmulqdq $%u, %%xmm1, %%xmm0", (unsigned)i->count.bits & 255);
            ins("movdqu %%xmm0, %s", mem(i->dst));
            break;
        case I_XGETBV:
            load(i->a, CX);
            ins("xgetbv");
            ins("shlq $32, %%rdx");
            ins("orq %%rdx, %%rax");
            store(i->dst, AX);
            break;
        case I_ATOMIC: atomic_op(i); break;
        case I_MEMORY:
            load(i->a, DI);
            load(i->b, SI);
            load(i->count, DX);
            ins("call %s@PLT", i->op);
            if (i->dst.kind)
                store(i->dst, AX);
            break;
        case I_CALL: emit_call(i); break;
        case I_RETURN: epilogue(f->result); break;
        case I_ABORT: ins("ud2"); break;
        }
    }
    fprintf(out, ".size %s, .-%s\n", name, name);
}

static int by_offset(const void *a, const void *b) {
    return ((const Reloc *)a)->offset - ((const Reloc *)b)->offset;
}

void data_section(FILE *stream) {
    for (int i = 0; i < data_symbols.len; i++) {
        Symbol *s = data_symbols.v[i];
        if (s->section)
            fprintf(stream, ".section %s,\"aw\",@init_array\n", s->section);
        else if (s->tls)
            fprintf(stream, ".section .tdata,\"awT\",@progbits\n");
        else if (s->writable)
            fprintf(stream, ".data\n");
        else if (s->relocs.len)
            fprintf(stream, ".section .data.rel.ro.local,\"aw\",@progbits\n");
        else
            fprintf(stream, ".section .rodata\n");
        if (s->align > 1)
            fprintf(stream, ".balign %d\n", s->align);
        fprintf(stream, "%s:\n", s->name);
        if (s->relocs.len > 1)
            qsort(s->relocs.v, s->relocs.len, sizeof(Reloc), by_offset);
        int r = 0;
        for (size_t j = 0; j < s->len;) {
            size_t next = r < s->relocs.len ? (size_t)s->relocs.v[r].offset : s->len;
            if (j == next) {
                int64_t addend;
                if (s->relocs.v[r].target->weak)
                    fprintf(stream, ".weak %s\n", s->relocs.v[r].target->name);
                memcpy(&addend, s->bytes+j, 8);
                fprintf(stream, "\t.quad %s%+" PRId64 "\n", s->relocs.v[r++].target->name, addend);
                j += 8;
            } else {
                size_t end = j+16 < next ? j+16 : next;
                fprintf(stream, "\t.byte ");
                while (j < end) {
                    fprintf(stream, "%u", (unsigned char)s->bytes[j++]);
                    fputc(j == end ? '\n' : ',', stream);
                }
            }
        }
    }
}
