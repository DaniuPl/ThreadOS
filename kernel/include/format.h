#ifndef THREADOS_FORMAT_H
#define THREADOS_FORMAT_H

/* A stick or a memory card erased, and one empty volume put on it
 * (kernel/format.c). kernel/media.c, whose volumes these are, decides
 * which medium that may be and lets go of what was on it. */

#define FORMAT_FAT32 0
#define FORMAT_EXFAT 1

/* Whether it can be done: 0, FS_EINVAL for a name such a volume cannot
   have, FS_ENOSPC for a medium the kind is not made for, FS_EROFS for
   one that cannot be written to. Changes nothing. */
int format_may(int disk, int kind, const char *name);

/* Does it: 0, or FS_EIO, and the medium has nothing on it then */
int format_medium(int disk, int kind, const char *name);

#endif
