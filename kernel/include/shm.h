#ifndef THREADOS_SHM_H
#define THREADOS_SHM_H

#include <stdint.h>

/* Memory shared between processes, identified by a key. The first use
   of a key allocates physical frames; later ones (from any process)
   point at the same frames. */

/* Returns the physical base address of the region for a key
   (allocating 'pages' frames on first use), and in '*have' the pages
   the region has - fewer than asked for when an earlier call made it
   shorter; 0 on error. */
uint32_t shm_get(int key, uint32_t pages, uint32_t *have);

/* Does a given frame belong to a shared region (destroy does not free
   it while other processes may still be using it). */
int shm_is_shared(uint32_t frame);

/* For 'mem': regions in use, and calls that found their key made by
   another caller while their own allocation slept */
void shm_stats(uint32_t *regions_used, uint32_t *meanwhile);

#endif
