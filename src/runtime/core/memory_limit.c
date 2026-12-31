#include "memory_limit.h"
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <os/proc.h>
#include <stdint.h>

int HeatMemoryLimit(void) {
    static int limit;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        task_vm_info_data_t info = {0};
        mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
        uint64_t used = 0;
        if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) == KERN_SUCCESS) used = info.phys_footprint;
        limit = (int)((used + os_proc_available_memory()) >> 20);
    });
    return limit;
}
