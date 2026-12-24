#pragma once
/* There is no portable setjmp in WebAssembly 1.0. __try_call runs f(a, b) and
   returns 1 when something inside it called __throw. */
int __try_call(void (*f)(void *, void *), void *a, void *b);
void __throw(void);
typedef int jmp_buf[1];
