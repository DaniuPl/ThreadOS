/* What OpenJDK takes from Linux's <linux/elf-em.h>, for a build against
   musl, which has no kernel headers of its own here: the machine numbers
   come from musl's <elf.h>, all but the one HotSpot still names that
   Linux keeps and elf.h dropped (os_linux.cpp, the table of machines a
   library may be built for). */
#ifndef THREADOS_JAVA_LINUX_ELF_EM_H
#define THREADOS_JAVA_LINUX_ELF_EM_H

#include <elf.h>

#ifndef EM_486
#define EM_486 6
#endif

#endif
