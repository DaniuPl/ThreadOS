/* The fixed-width types Linux's headers name, for jdk.sctp's own copy
   of the SCTP structures (Sctp.h). ThreadOS has no SCTP: at run time
   the library behind the channels is not there, and they say the
   protocol is not supported, as on a Linux without lksctp. */
#ifndef THREADOS_JAVA_LINUX_TYPES_H
#define THREADOS_JAVA_LINUX_TYPES_H

#include <stdint.h>

typedef uint8_t  __u8;
typedef uint16_t __u16;
typedef uint32_t __u32;
typedef uint64_t __u64;
typedef int8_t   __s8;
typedef int16_t  __s16;
typedef int32_t  __s32;
typedef int64_t  __s64;

#endif
