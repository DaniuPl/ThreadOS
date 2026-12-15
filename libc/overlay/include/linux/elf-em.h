#ifndef _LINUX_ELF_EM_H
#define _LINUX_ELF_EM_H

/* <linux/elf-em.h> for programs written for Linux: the machine numbers
   of an ELF header. musl's <elf.h> has all of them but the old 486 one,
   which Linux keeps here and HotSpot names when it explains why a
   library would not load. */
#include <elf.h>

#ifndef EM_486
#define EM_486 6
#endif

#endif
