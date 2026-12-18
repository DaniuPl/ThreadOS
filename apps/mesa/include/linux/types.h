/* The Linux kernel's fixed-width type names, for Mesa's build.
 *
 * Mesa carries its own copy of the kernel's DRM interface
 * (include/drm-uapi/), and llvmpipe includes it for the pixel format
 * codes alone. On a Linux target that copy takes these names from the
 * kernel's headers, which musl does not have and ThreadOS, with no DRM,
 * has no use for: the names are all it wants of them. */
#ifndef _LINUX_TYPES_H
#define _LINUX_TYPES_H

#include <stddef.h>
#include <stdint.h>

typedef int8_t   __s8;
typedef uint8_t  __u8;
typedef int16_t  __s16;
typedef uint16_t __u16;
typedef int32_t  __s32;
typedef uint32_t __u32;
typedef int64_t  __s64;
typedef uint64_t __u64;
typedef __u16 __le16;
typedef __u16 __be16;
typedef __u32 __le32;
typedef __u32 __be32;
typedef __u64 __le64;
typedef __u64 __be64;
typedef size_t __kernel_size_t;

#endif
