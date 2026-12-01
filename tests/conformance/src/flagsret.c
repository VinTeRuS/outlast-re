// Flags that outlive a call/ret: helpers return with flags set, the caller reads them (the CRT _CIsin pattern).
#include "t.h"

// eax = zf | cf<<1 | sf<<2 | of<<3 | pf<<4 of the flags at this point
#define GETFLAGS \
    "setz %al\n\tsetc %cl\n\tsets %dl\n\tseto %ch\n\tsetp %dh\n\t" \
    "movzbl %al,%eax\n\tpush %ebx\n\t" \
    "movzbl %cl,%ebx\n\tlea (%eax,%ebx,2),%eax\n\tmovzbl %dl,%ebx\n\tlea (%eax,%ebx,4),%eax\n\t" \
    "movzbl %ch,%ebx\n\tlea (%eax,%ebx,8),%eax\n\tmovzbl %dh,%ebx\n\tshl $4,%ebx\n\tadd %ebx,%eax\n\tpop %ebx\n\tret\n"

// helpers: all leave flags from their last flag-setting instruction
asm(".text\n"
    ".globl _h_cmp\n_h_cmp:\n\tmovl 4(%esp),%eax\n\tcmpl 8(%esp),%eax\n\tret\n"
    ".globl _h_cmp_pop\n_h_cmp_pop:\n\tpush %ebx\n\tpush %esi\n\tmovl 12(%esp),%eax\n\tmovl 16(%esp),%ebx\n\tcmpl %ebx,%eax\n"
    "\tpop %esi\n\tpop %ebx\n\tlea 0(%esi),%esi\n\tret\n"                     // pop/lea/mov keep the flags
    ".globl _h_std8\n_h_std8:\n\tmovl 4(%esp),%eax\n\tcmpl 8(%esp),%eax\n\tret $8\n"  // stdcall (ret 8)
    ".globl _h_tail\n_h_tail:\n\tmovl 4(%esp),%eax\n\tmovl 8(%esp),%edx\n\tjmp _h_cmp_edx\n"  // tail jump into the flag setter
    ".globl _h_cmp_edx\n_h_cmp_edx:\n\ttestl %edx,%eax\n\tret\n"
    ".globl _h_nested\n_h_nested:\n\tpush 8(%esp)\n\tpush 8(%esp)\n\tcall _h_cmp\n\tlea 8(%esp),%esp\n\tret\n"  // flags through two rets
    ".globl _h_nop\n_h_nop:\n\tpush %ebx\n\tmovl 8(%esp),%ebx\n\tmov %ebx,%eax\n\tpop %ebx\n\tret\n"      // touches no flags
    ".globl _h_range\n_h_range:\n\tfldl 4(%esp)\n\tfabs\n\tfldl _h_limit\n\tfucomip %st(1),%st\n\tfstp %st(0)\n\tret\n"  // fucomi flags (ZF PF CF)
    ".globl _h_fnstsw\n_h_fnstsw:\n\tfldl 4(%esp)\n\tfldl 12(%esp)\n\tfcomip %st(1),%st\n\tfstp %st(0)\n\tret\n"        // fcomip flags
    ".globl _h_adc\n_h_adc:\n\tmovl 4(%esp),%eax\n\taddl 8(%esp),%eax\n\tmovl $0,%edx\n\tadcl $0,%edx\n\tcmpl $1,%edx\n\tret\n"
    ".data\n_h_limit: .double 100.0\n.text\n");

#define CALLER(name, setup, call, post) \
    asm(".text\n.globl _" #name "\n_" #name ":\n\t" setup call post GETFLAGS);

// c_cmp(a, b): cdecl helper, caller pops with lea (no flags)
CALLER(c_cmp, "push 8(%esp)\n\tpush 8(%esp)\n\t", "call _h_cmp\n\t", "lea 8(%esp),%esp\n\t")
CALLER(c_pop, "push 8(%esp)\n\tpush 8(%esp)\n\t", "call _h_cmp_pop\n\t", "lea 8(%esp),%esp\n\t")
CALLER(c_std8, "push 8(%esp)\n\tpush 8(%esp)\n\t", "call _h_std8\n\t", "")
CALLER(c_tail, "push 8(%esp)\n\tpush 8(%esp)\n\t", "call _h_tail\n\t", "lea 8(%esp),%esp\n\t")
CALLER(c_nested, "push 8(%esp)\n\tpush 8(%esp)\n\t", "call _h_nested\n\t", "lea 8(%esp),%esp\n\t")
CALLER(c_ind, "push 8(%esp)\n\tpush 8(%esp)\n\tmov $_h_cmp,%edx\n\t", "call *%edx\n\t", "lea 8(%esp),%esp\n\t")
CALLER(c_mem, "push 8(%esp)\n\tpush 8(%esp)\n\t", "call *_p_cmp\n\t", "lea 8(%esp),%esp\n\t")
CALLER(c_adc, "push 8(%esp)\n\tpush 8(%esp)\n\t", "call _h_adc\n\t", "lea 8(%esp),%esp\n\t")
CALLER(c_range, "push 12(%esp)\n\tpush 12(%esp)\n\t", "call _h_range\n\t", "lea 8(%esp),%esp\n\t")
CALLER(c_fnstsw, "push 16(%esp)\n\tpush 16(%esp)\n\tpush 16(%esp)\n\tpush 16(%esp)\n\t", "call _h_fnstsw\n\t", "lea 16(%esp),%esp\n\t")
asm(".data\n_p_cmp: .long _h_cmp\n.text\n");

typedef unsigned (__cdecl *fn2)(unsigned, unsigned);
typedef unsigned (__cdecl *fnd)(double, double);
extern unsigned c_cmp(unsigned, unsigned), c_pop(unsigned, unsigned), c_std8(unsigned, unsigned), c_tail(unsigned, unsigned),
    c_nested(unsigned, unsigned), c_ind(unsigned, unsigned), c_mem(unsigned, unsigned),
    c_adc(unsigned, unsigned);
extern unsigned c_range(double), c_fnstsw(double, double);

static const unsigned V[] = {0, 1, 2, 0x7f, 0x80000000u, 0xffffffffu, 0x12345678, 0x7fffffff};
static const double D[] = {0.0, 1.5, -1.5, 99.0, 100.0, 101.0, -250.0, 1e300};
static unsigned nan_bits[2] = {0, 0x7ff80000};

void run(void) {
    static const struct { const char* n; fn2 f; } T[] = {
        {"cmp", c_cmp}, {"cmp_pop", c_pop}, {"std8", c_std8}, {"tail", c_tail}, {"nested", c_nested},
        {"indirect", c_ind}, {"mem", c_mem}, {"adc", c_adc}};
    for (int t = 0; t < 8; t++) {
        for (int i = 0; i < 8; i++) for (int j = 0; j < 8; j++) mix(T[t].f(V[i], V[j]));
        fin(T[t].n);
    }
    double nan = *(double*)nan_bits;
    for (int i = 0; i < 8; i++) mix(c_range(D[i]));
    mix(c_range(nan));
    fin("range");
    for (int i = 0; i < 8; i++) for (int j = 0; j < 8; j++) mix(c_fnstsw(D[i], D[j]));
    mix(c_fnstsw(nan, 1.0)); mix(c_fnstsw(1.0, nan));
    fin("fnstsw");
}
