// EXPECT_R0: 1
// CFLAGS: -O0
// With branch folding off, a constant branch condition was loaded into r0,
// clobbering the live value there (cpu5, where f is inlined into main).
#include "h4_multibranch_const.c"
