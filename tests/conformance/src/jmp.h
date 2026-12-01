// Hand-written cdecl setjmp/longjmp (the recompiler is told their addresses through the symbol names).
#pragma once
typedef unsigned jb[6];  // ebx esi edi ebp esp eip
asm(".text\n"
    ".globl _my_setjmp\n_my_setjmp:\n\tmovl 4(%esp),%edx\n\tmovl %ebx,(%edx)\n\tmovl %esi,4(%edx)\n\tmovl %edi,8(%edx)\n\tmovl %ebp,12(%edx)\n"
    "\tleal 4(%esp),%eax\n\tmovl %eax,16(%edx)\n\tmovl (%esp),%eax\n\tmovl %eax,20(%edx)\n\txorl %eax,%eax\n\tret\n"
    ".globl _my_longjmp\n_my_longjmp:\n\tmovl 4(%esp),%edx\n\tmovl 8(%esp),%eax\n\ttestl %eax,%eax\n\tjnz 1f\n\tincl %eax\n"
    "1:\tmovl (%edx),%ebx\n\tmovl 4(%edx),%esi\n\tmovl 8(%edx),%edi\n\tmovl 12(%edx),%ebp\n\tmovl 16(%edx),%esp\n\tjmp *20(%edx)\n");
int __cdecl my_setjmp(jb) __attribute__((returns_twice));
void __cdecl my_longjmp(jb, int) __attribute__((noreturn));

