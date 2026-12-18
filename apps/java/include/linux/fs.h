/* The one request java.base asks of <linux/fs.h>: a block device's size
   (io_util_md.c, UnixFileDispatcherImpl.c), numbered as Linux numbers
   it. Asked only of a file that says it is a block device. */
#ifndef THREADOS_JAVA_LINUX_FS_H
#define THREADOS_JAVA_LINUX_FS_H

#include <stddef.h>
#include <sys/ioctl.h>

#define BLKGETSIZE64 _IOR(0x12, 114, size_t)

#endif
