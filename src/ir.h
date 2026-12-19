#ifndef IR_H
#define IR_H
#include "layout.h"

// Operations for a single monomorphized function. Operands refer to places
// in its frame, integers, or addresses of named objects. Only the machine
// backend assigns SSA names. The constant evaluator uses the original places.
typedef struct Slot {
    Type *type;
    int offset;
    Symbol *storage;
    bool drop_flag, stack;
    int def, use;             // unique write and sole call/return read
    struct Slot *alias;
    struct Access *accesses;
} Slot;

typedef struct {
    int offset;
    Symbol *target;
} Reloc;

struct Symbol {
    const char *name;
    const char *section;
    Function *fn;
    char *bytes;
    size_t len;
    int align;
    VEC(Reloc) relocs;
    bool external, writable, evaluating, tls, weak;
    Symbol *promoted;
};

typedef enum { NONE, DIRECT, INDIRECT, IMM, ADDRESS } ValueKind;
typedef struct {
    ValueKind kind;
    int offset;
    Type *type;
    struct Owner *owner;
    struct SSAValue *ssa;      // for INDIRECT, the name of the pointer
    union { Slot *slot; U128 bits; Symbol *symbol; };
} Value;
typedef VEC(Value) Values;

typedef enum {
    I_COPY, I_ADDR, I_CAST, I_UNARY, I_BINARY, I_JUMP, I_JZ, I_JNZ, I_LABEL,
    I_CALL, I_RETURN, I_ABORT, I_MEMORY, I_ATOMIC, I_ASM, I_XGETBV, I_X86,
    I_STATE, I_DROP, I_XMM
} Opcode;
typedef struct {
    Opcode code;
    Tok *at;
    Value dst, a, b, count;
    const char *op;
    int label;
    Values args;
    union { Expr *expr; struct CallLayout *layout; };
} Inst;

struct Function {
    Type *instance;            // T_ITEM
    Type *type;                // T_FN
    Symbol sym;
    Function *caller;
    Function *shim;
    bool scheduled;
    struct Frame *prepared;
};

typedef struct Frame {
    Function *fn;
    Types params;
    VEC(Slot *) slots;
    Values inputs, locals;
    Values cleanups;
    Expr *initializer;
    Value result;
    Value caller;
    VEC(Inst) code;
    int labels, bad_pattern;
    Tok *at;
    struct Jump *jumps;
    struct BindingMove *moves;
    struct Choice *choice;
    struct Generator *gen;
} Frame;

typedef VEC(Symbol *) Symbols;
extern Symbols data_symbols;
Function *function(Type *instance);
Function *function_pointer(Type *instance);
const char *link_name(Item *item);
Symbol *global_object(Type *instance);
extern bool const_eval;
Value immediate(Type *t, U128 value);
Value part(Value v, int offset, Type *type);
Value member_place(Frame *f, Value obj, Member m);
Value temp(Frame *f, Type *t);
Value caller_location(Frame *f);
Value string_value(Frame *f, Tok *t, Type *type);
void emit(Frame *f, Inst inst);
void copy(Frame *f, Value dst, Value src);
Value address(Frame *f, Value place, Type *type);
Value indirect(Frame *f, Value ptr, Type *type);
Value operation(Frame *f, const char *op, Value a, Value b, Type *type);
Symbol *vtable(Tok *at, Type *source, Type *object);
Value track(Frame *f, Value v, bool temporary);
Value project(Value base, Value part, Item *variant, int index);
void initialized(Frame *f, Value v);
Value move_out(Frame *f, Value v);
void replace_value(Frame *f, Value lhs, Value rhs);
void extend_lifetime(Value v, Expr *initializer);
typedef enum { EXIT_PATH, END_STATEMENT, END_SCOPE } Cleanup;
void cleanup(Frame *f, int mark, Cleanup mode);
void elaborate_drops(Frame *f);
bool destructor(Type *type);
bool needs_drop(Type *t);
Function *drop_function(Tok *at, Type *t);
void drop_value(Frame *f, Value v);
void drop_record(Frame *f, Value obj);
void drop_glue(Frame *f, Value ptr);
Value discriminant(Frame *f, Value v, Type *type);
Value test_tag(Frame *f, Value v, Item *variant);
Frame *lower_forward(Function *fn);
void invoke_callable(Frame *f, Value source, Values args, Value dst, bool once);
bool virtual_call(Frame *f, Inst *call, Type *callee);
void target_intrinsic(Frame *f, const char *name, Values args, Value dst);
void vector_op(Frame *f, const char *name, Values args, Value dst);
U128 float_cast(Inst *i, U128 bits);
uint64_t float_binary(Inst *i, uint64_t a, uint64_t b);
void checked_arithmetic(Frame *f, const char *name, Value a, Value b, Value dst);
bool intrinsic(Frame *f, Type *fn, Values args, Value dst);
Value load_expr(Frame *f, Expr *e);
Frame *lower(Function *fn);
void generate(Crate *c, FILE *out);
void assembly(Frame *f, FILE *out);
void data_section(FILE *out);

#endif
