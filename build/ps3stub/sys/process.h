/* build/ps3stub/sys/process.h - FAKE PSL1GHT header, syntax-check only.
   The real SYS_PROCESS_PARAM(prio, stacksize) emits a .sys_proc_param section
   (sys/process.h + lv2/process.h in the SDK); the arguments are (priority,
   stacksize) in that order -- see the SDK's sys/process.h.

   sysProcessExit(status) is the exit call: lv2/process.h declares it
   `void sysProcessExit(int) __attribute__((noreturn))`.  This stub used to
   declare `sys_process_exit()`, a name the real SDK does not have, which is how
   that name survived in src/ps3platform.cpp until the first real cross-build
   (W2-B) found it.  Keep the stub in step with /opt/ps3dev/ppu/include. */
#ifndef ACPS3_STUB_SYS_PROCESS_H
#define ACPS3_STUB_SYS_PROCESS_H
#define SYS_PROCESS_PARAM(prio, stacksize) \
    static const unsigned int acps3_sys_proc_param[2] __attribute__((unused)) = { (prio), (stacksize) };
void sysProcessExit(int status) __attribute__((noreturn));
#endif
