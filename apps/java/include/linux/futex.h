/* The futex operations HotSpot's wait barrier uses (waitBarrier_linux.cpp),
   as Linux numbers them - and as ThreadOS's musl overlay takes them
   (libc/overlay/src/threados/syscall.c, do_futex) */
#ifndef THREADOS_JAVA_LINUX_FUTEX_H
#define THREADOS_JAVA_LINUX_FUTEX_H

#define FUTEX_WAIT          0
#define FUTEX_WAKE          1
#define FUTEX_PRIVATE_FLAG  128
#define FUTEX_WAIT_PRIVATE  (FUTEX_WAIT | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_PRIVATE  (FUTEX_WAKE | FUTEX_PRIVATE_FLAG)

#endif
