/* The file system as kernel/wifinets.c uses it: one file in the
   model's memory (tests/hw/iwl_model.c), the disk of a boot and the
   next */
#ifndef HW_IWL_FS_H
#define HW_IWL_FS_H
#include <stdint.h>
int fs_ready(void);
int fs_read(const char *name, void *buf, uint32_t max);
int fs_write(const char *name, const void *data, uint32_t len);
#endif
