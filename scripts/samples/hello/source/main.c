/* ac-ps3 hello world for PSL1GHT -- T02 toolchain smoke test.
 *
 * Proves: ppu-gcc can compile+link a PSL1GHT program, the PPU linker script
 * (lv2.ld) produces a valid LV2 ELF, and fself/sprxlinker can sign it.
 * Output goes to the LV2 TTY, which RPCS3 shows in its log pane.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <ppu-types.h>
#include <sys/process.h>
#include <sysutil/sysutil.h>

/* 64 MB of PPU RAM, priority 1001. Required for sysProcessExit() to work. */
SYS_PROCESS_PARAM(1001, 0x10000);

static volatile int g_exit;

static void sysutil_cb(u64 status, u64 param, void *userdata)
{
    (void)param;
    (void)userdata;

    switch (status) {
    case SYSUTIL_EXIT_GAME:
        g_exit = 1;
        break;
    default:
        /* SYSUTIL_DRAW_BEGIN/END, MENU_OPEN/CLOSE, ... -- nothing to do here. */
        break;
    }
}

int main(int argc, char **argv)
{
    int i;

    printf("=== AC-PS3 / PSL1GHT hello world ===\n");
    printf("argc=%d argv[0]=%s\n", argc, (argc > 0 && argv[0]) ? argv[0] : "(null)");

    sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, sysutil_cb, NULL);
    printf("sysutil callback registered; ^ that means librt/lv2/sysutil links\n");

    for (i = 0; i < 8 && !g_exit; i++) {
        printf("tick %d/8\n", i + 1);
        sysUtilCheckCallback();
        usleep(250 * 1000);
    }

    printf("=== goodbye (g_exit=%d) ===\n", g_exit);
    sysProcessExit(0);
    return 0;
}
