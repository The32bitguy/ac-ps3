/* tools/tests/ps3stub-audio/sysmodule/sysmodule.h - FAKE PSL1GHT header, syntax-check only.

   Shadows build/ps3stub/sysmodule/sysmodule.h when this directory comes first on
   the include path (it only knows SYSMODULE_NET, which the server needs; the
   audio layer needs SYSMODULE_AUDIO and the error code sysModuleLoad returns
   when the module is already loaded). See
   tools/tests/ps3stub-audio/audio/audio.h for the ground rules. */

#ifndef ACPS3_STUB_SYSMODULE_H
#define ACPS3_STUB_SYSMODULE_H

#include <ppu-types.h>

#define SYSMODULE_NET       0x0003
#define SYSMODULE_AUDIO     0x0005
#define SYSMODULE_FS        0x0008

/* lv2 error codes sysModuleLoad() can return; a second load of an already
   loaded module is an error that callers are expected to tolerate */
#define SYSMODULE_ERR_MODULE_ALREADY_LOADED 0x80012003
#define SYSMODULE_ERR_DUPLICATE             0x80012003

s32 sysModuleLoad(u32 module);
s32 sysModuleUnload(u32 module);

#endif /* ACPS3_STUB_SYSMODULE_H */
