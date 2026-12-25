// A working ControlBehaviorManager::update like the one of 2.1.28, with one loop for full
// batches and one for the last batch. It calls FINISH for each batch. The other arguments
// are code for four places, right before the first comparison, before and behind the call
// in the loop for full batches and before the last finish.
#ifndef FA_TESTS_UPDATE_LOOP_H
#define FA_TESTS_UPDATE_LOOP_H

#define UPDATE_LOOP(FINISH, ENTRY, ARGS, AFTER, LAST) \
    "push %rbp\n mov %rsp, %rbp\n push %r15\n push %r14\n push %r13\n push %r12\n push %rbx\n" \
    "sub $24, %rsp\n" \
    "mov %esi, %eax\n" \
    "imul $56, %rax, %rbx\n" \
    "add 0x30(%rdi), %rbx\n" \
    "mov 0x28(%rdi), %r14\n" \
    "mov 0x10(%rdi), %r13\n" \
    "mov 0x18(%rdi), %rax\n" \
    "mov $8, %ecx\n" \
    "mov %rdi, -64(%rbp)\n" \
    "lock xadd %rcx, 0x80(%rdi)\n" \
    "sub %r13, %rax\n" \
    "sar $3, %rax\n" \
    "lea 8(%rcx), %r12\n" \
    "mov %rax, -56(%rbp)\n" \
    ENTRY "\n" \
    "cmp %rax, %r12\n" \
    "jb 5f\n" \
    /* The last batch ends at the number of behaviors */ \
    "1: mov -56(%rbp), %r12\n" \
    "mov %rcx, -48(%rbp)\n" \
    "cmp %r12, %rcx\n" \
    "jae 3f\n" \
    "mov -48(%rbp), %r15\n" \
    "2: mov (%r13,%r15,8), %rdi\n" \
    "mov (%rdi), %rax\n" \
    "mov %r14, %rsi\n" \
    "mov %rbx, %rdx\n" \
    "call *8(%rax)\n" \
    "inc %r15\n" \
    "cmp %r15, %r12\n" \
    "jne 2b\n" \
    "3: mov %rbx, %rdi\n" \
    "mov -48(%rbp), %rsi\n" \
    LAST "\n" \
    "add $24, %rsp\n" \
    "pop %rbx\n pop %r12\n pop %r13\n pop %r14\n pop %r15\n pop %rbp\n" \
    "jmp " FINISH "\n" \
    "4: mov %rbx, %rdi\n" \
    "mov -48(%rbp), %rsi\n" \
    "call " FINISH "\n" \
    "mov $8, %ecx\n" \
    "mov -64(%rbp), %rax\n" \
    "lock xadd %rcx, 0x80(%rax)\n" \
    "lea 8(%rcx), %r12\n" \
    "cmp -56(%rbp), %r12\n" \
    "jae 1b\n" \
    "5: mov %rcx, %r15\n" \
    "mov %rcx, -48(%rbp)\n" \
    "cmp %r12, %rcx\n" \
    "jae 4b\n" \
    "6: mov (%r13,%r15,8), %rdi\n" \
    "mov (%rdi), %rax\n" \
    "mov %r14, %rsi\n" \
    "mov %rbx, %rdx\n" \
    ARGS "\n" \
    "call *8(%rax)\n" \
    AFTER "\n" \
    "inc %r15\n" \
    "cmp %r15, %r12\n" \
    "jne 6b\n" \
    "jmp 4b\n"

#endif
