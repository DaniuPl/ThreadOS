/* ACPICA's host configuration for the ThreadOS kernel
 *
 * ACPICA (third_party/acpica-unix-*.tar.gz) asks each system it runs in
 * for a header like this one: the machine's width, the integer types,
 * what its locks and semaphores are. Ours is the kernel's own - no C
 * library, x86-64, threads that sleep - and the patch in
 * kernel/acpica/patches/ is the one line in ACPICA's acenv.h that
 * names it.
 *
 * ACPICA's own string and memory functions are used (utclib.c), under
 * names of their own: the build maps memcpy to acpi_memcpy and so on,
 * so they do not meet the kernel's.
 */

#ifndef __ACTHREADOS_H__
#define __ACTHREADOS_H__

#include <stdint.h>
#include <stdarg.h>

#define ACPI_MACHINE_WIDTH          64
#define COMPILER_DEPENDENT_INT64    int64_t
#define COMPILER_DEPENDENT_UINT64   uint64_t

/* 64-bit division is one instruction here, and ACPICA's caches are
   as good as any we would write */
#define ACPI_USE_NATIVE_DIVIDE
#define ACPI_USE_NATIVE_MATH64
#define ACPI_USE_LOCAL_CACHE
#define ACPI_CACHE_T                ACPI_MEMORY_LIST
#define ACPI_USE_DO_WHILE_0

/* Locks spin with interrupts off; semaphores - and the mutexes made of
   them - make the waiting thread sleep (kernel/acpios.c) */
#define ACPI_SPINLOCK               void *
#define ACPI_CPU_FLAGS              unsigned long
#define ACPI_SEMAPHORE              void *
#define ACPI_MUTEX_TYPE             ACPI_BINARY_SEMAPHORE

/* The lock shared with the firmware's own code, which runs behind the
   system's back (SMM): a word in a table, by the protocol of ACPI's
   chapter 5.2.10.1. Bit 1 = held, bit 0 = somebody waits. ACPICA takes a
   system that defines nothing here for one where it is always free, and
   then an embedded controller may be asked two things at once. */
static inline int acpi_global_lock_take(volatile uint32_t *lock)
{
    uint32_t old = *lock, now;
    do {
        now = (old & ~3u) | 2 | (old >> 1 & 1);
    } while (!__atomic_compare_exchange_n(lock, &old, now, 0,
                                          __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
    return !(now & 1);
}

static inline int acpi_global_lock_give(volatile uint32_t *lock)
{
    return __atomic_fetch_and(lock, ~3u, __ATOMIC_SEQ_CST) & 1;
}

#define ACPI_ACQUIRE_GLOBAL_LOCK(facs, acquired) \
    ((acquired) = !(facs) || acpi_global_lock_take(&(facs)->GlobalLock))
#define ACPI_RELEASE_GLOBAL_LOCK(facs, pending) \
    ((pending) = (facs) && acpi_global_lock_give(&(facs)->GlobalLock))

#define ACPI_FLUSH_CPU_CACHE()      __asm__ volatile("wbinvd" ::: "memory")

#endif
