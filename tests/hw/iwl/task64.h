/* Whose rights a file is read and written with: the model records
   them (kernel64/task64.h has these and much more) */
#ifndef HW_IWL_TASK64_H
#define HW_IWL_TASK64_H
int task64_level(void);
void task64_set_level(int level);
int task64_uid(void);
void task64_set_uid(int uid);
#endif
