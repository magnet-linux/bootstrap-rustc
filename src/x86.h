#ifndef X86_H
#define X86_H
#include "ir.h"

// Each definition, including a block parameter, has its own name.
// Names connected by phi operands share a home for register allocation.
typedef struct SSAValue {
    Slot *slot;
    struct SSAValue *home, *next;
    Value *user;              // sole local read if uses == 1
    int start, end, uses, kill;
    int reg;                  // zero means memory
    int incoming, outgoing;   // ABI registers allowed at the boundaries
    bool elided;
} SSAValue;

// AX, CX, DX and R11 are scratch registers. BX and above are callee-saved.
enum { NOREG, AX, CX, DX, DI, SI, R8, R9, R10, BX, R12, R13, R14, R15, NREG };
enum { SMALL_COPY = 32 };     // Larger copies need the registers for rep movsb.

SSAValue **build_ssa(Frame *f);
bool clobbers(Inst *i);
unsigned allocate_regs(Frame *f, SSAValue **starts);

#endif
