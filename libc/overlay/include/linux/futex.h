#ifndef _LINUX_FUTEX_H
#define _LINUX_FUTEX_H

/* <linux/futex.h> for programs written for Linux that call
   syscall(SYS_futex, ...) themselves - HotSpot's wait barrier is one.
   Only the operations src/threados/syscall.c answers are named here, so
   a program that tests for another with #ifdef takes its other way
   instead of getting ENOSYS at run time. */
#define FUTEX_WAIT              0
#define FUTEX_WAKE              1
#define FUTEX_REQUEUE           3
#define FUTEX_PRIVATE_FLAG      128
#define FUTEX_CLOCK_REALTIME    256
#define FUTEX_WAIT_PRIVATE      (FUTEX_WAIT | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_PRIVATE      (FUTEX_WAKE | FUTEX_PRIVATE_FLAG)
#define FUTEX_REQUEUE_PRIVATE   (FUTEX_REQUEUE | FUTEX_PRIVATE_FLAG)

#endif
