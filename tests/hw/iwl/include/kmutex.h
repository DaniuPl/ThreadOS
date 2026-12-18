/* One thread on the host: the model checks that a lock is not taken
   twice or let go untaken, which on the system would hang or corrupt */
#ifndef HW_IWL_KMUTEX_H
#define HW_IWL_KMUTEX_H
struct kmutex {
    int held;
    const char *name;
};
#define KMUTEX_INIT(n) { 0, (n) }
void kmutex_lock(struct kmutex *m);
void kmutex_unlock(struct kmutex *m);
#endif
