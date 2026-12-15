#ifndef _LINUX_FS_H
#define _LINUX_FS_H

/* <linux/fs.h> for programs written for Linux. What they want of it is
   the size of a block device by ioctl (the JDK's file channels and
   streams ask it for a file that is one); ThreadOS has no block device
   files, so the question never comes, but the code that asks has to
   build. */
#include <sys/ioctl.h>
#include <stddef.h>

#define BLKGETSIZE      _IO(0x12, 96)
#define BLKSSZGET       _IO(0x12, 104)
#define BLKGETSIZE64    _IOR(0x12, 114, size_t)

#endif
