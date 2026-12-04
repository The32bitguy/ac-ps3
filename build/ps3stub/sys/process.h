/* build/ps3stub/sys/process.h - FAKE PSL1GHT header, syntax-check only.
   The real SYS_PROCESS_PARAM(a,b) emits a .sys_proc_param section. */
#ifndef ACPS3_STUB_SYS_PROCESS_H
#define ACPS3_STUB_SYS_PROCESS_H
#define SYS_PROCESS_PARAM(stacksize, prio) \
    static const unsigned int acps3_sys_proc_param[2] __attribute__((unused)) = { (stacksize), (prio) };
void sys_process_exit(int status);
#endif
