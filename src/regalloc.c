#include "x86.h"

// Calls, inline assembly and the fixed-register sequences below may
// overwrite argument registers. Reserve them throughout each sequence.
bool clobbers(Inst *i) {
    switch (i->code) {
    case I_CALL: case I_ASM: case I_MEMORY: case I_ATOMIC:
        return true;
    case I_COPY:
        return size_of(i->dst.type) > SMALL_COPY;
    case I_CAST:
        return size_of(i->a.type) == 16 || size_of(i->dst.type) == 16;
    case I_BINARY:
        return size_of(i->a.type) == 16 || (floating(i->a.type) && eq(i->op, "%"));
    case I_UNARY:
        return size_of(i->a.type) == 16 || eq(i->op, "ctpop");
    default:
        return false;
    }
}

static void spill(SSAValue *v) {
    v->reg = 0;
    v->slot->stack = true;
}

// Linear scan. A range crossing a clobber needs a callee-saved register.
// At a call boundary an argument may stay in its own ABI register.
// R10 is always available during argument setup.
unsigned allocate_regs(Frame *f, SSAValue **starts) {
    int n = f->code.len;
    int *next = ARRAY(int, n+1);
    next[n] = 2*n+1;
    for (int k = n-1; k >= 0; k--)
        next[k] = clobbers(&f->code.v[k]) ? 2*k+1 : next[k+1];

    SSAValue *active[NREG] = {0};
    unsigned saved = 0;
    for (int k = 0; k <= n; k++) {
        for (SSAValue *v = starts[k]; v; v = v->next) {
            int reg = 0;
            // The first free register wins. Under pressure, spill the
            // value whose last use is furthest away.
            SSAValue *last = v;
            for (int r = DI; r < NREG; r++) {
                if (r < BX && v->end > next[k])
                    continue;
                if (r < R10 && !k && r != v->incoming)
                    continue; // another input could still be in this register
                if (r < R10 && v->end == next[k] && r != v->outgoing)
                    continue;
                if (!active[r] || active[r]->end < v->start) {
                    reg = r;
                    break;
                }
                if (active[r]->end > last->end)
                    last = active[r];
            }
            if (!reg) {
                reg = last->reg;
                spill(last);
                if (!reg)
                    continue;
            }
            active[reg] = v;
            v->reg = reg;
            if (reg >= BX)
                saved |= 1u << reg;
        }
    }
    return saved;
}
