/*
ps3platform_test.cpp - off-console checks for src/ps3platform.cpp.

The PS3 platform layer cannot be run on this machine, but its filesystem
contract can: the root mapping, the "./"-stripping, the absolute/zip://
passthrough and the path-translating wrappers are plain C++ plus libc, and
src/ps3platform.cpp compiles in host-check mode (-DACPS3_HOSTCHECK) with the
same code paths.  This test drives them against a real temporary directory, so
fopen()/mkdir()/stat()/opendir() through the wrappers are checked for real, and
compares the mapping against the manually derived expected strings.

Build and run:
    make -f build/Makefile.host check
*/

#define ACPS3_HOSTCHECK 1

#include "../src/ps3platform.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifdef _WIN32
    #include <direct.h>
    #define TESTROOT "C:/acps3_platform_test"
#else
    #include <sys/stat.h>
    #define TESTROOT "/tmp/acps3_platform_test"
#endif

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what, const char *got)
{
    checks++;
    if(ok) printf("  PASS  %s\n", what);
    else
    {
        failures++;
        printf("  FAIL  %s  (got \"%s\")\n", what, got ? got : "(null)");
    }
}

static void check_string(const char *input, const char *expected, const char *what)
{
    char buf[ACPS3_MAXPATH];
    acps3_resolve_path(input, buf, sizeof(buf));
    check(strcmp(buf, expected) == 0, what, buf);
}

int main()
{
    char buf[ACPS3_MAXPATH];

    printf("ps3platform host check (%s)\n", acps3_platform_name());

    /* ---- 1. platform init/teardown is idempotent and leaves a usable root -- */
    printf("[init]\n");
    check(acps3_platform_init(), "acps3_platform_init() succeeds", "");
    check(acps3_platform_ready(), "platform reports ready", "");
    check(acps3_platform_init(), "second init is a no-op success", "");
    {
        const char *root = acps3_root();
        int len = (int)strlen(root);
        check(root != NULL && len > 1, "root is non-empty", root);
        check(root[len - 1] == '/', "root ends with a separator", root);
        /* neither /dev_hdd0 nor /app_home exist here, so the documented default
           must be what the probe falls back to */
        check(strncmp(root, ACPS3_DEFAULT_ROOT, strlen(ACPS3_DEFAULT_ROOT)) == 0,
              "probe falls back to ACPS3_DEFAULT_ROOT off-console", root);
    }

    /* ---- 2. path mapping, against a root we control ------------------------ */
    printf("[root mapping]\n");
    acps3_set_root(TESTROOT);
    check_string("packages/maps/ac_desert.cgz", TESTROOT "/packages/maps/ac_desert.cgz",
                 "relative path is rooted");
    check_string("./packages/maps/ac_desert.cgz", TESTROOT "/packages/maps/ac_desert.cgz",
                 "\"./\" prefix is stripped");
    check_string("config\\maps.cfg", TESTROOT "/config/maps.cfg",
                 "backslashes become separators");
    check_string("/dev_hdd0/game/X/USRDIR/config/maps.cfg",
                 "/dev_hdd0/game/X/USRDIR/config/maps.cfg",
                 "absolute path passes through");
    check_string("zip://pkg.zip|config/maps.cfg", "zip://pkg.zip|config/maps.cfg",
                 "zip:// pseudo-path passes through");
    check_string("logs/serverlog.txt", TESTROOT "/logs/serverlog.txt",
                 "log path is rooted");

    acps3_set_root(TESTROOT "/");           /* trailing slash given by caller */
    check_string("config", TESTROOT "/config", "trailing slash is not doubled");

    /* overflow: a name longer than ACPS3_MAXPATH must be truncated, not overflow */
    {
        char huge[ACPS3_MAXPATH * 2];
        memset(huge, 'a', sizeof(huge) - 1);
        huge[sizeof(huge) - 1] = '\0';
        acps3_resolve_path(huge, buf, sizeof(buf));
        check((int)strlen(buf) == ACPS3_MAXPATH - 1, "over-long path is truncated to the buffer", buf);
        check(buf[ACPS3_MAXPATH - 1] == '\0', "truncated path stays NUL-terminated", "");
    }

    /* ---- 3. the wrappers really hit the filesystem ------------------------- */
    printf("[wrapped libc calls]\n");
    {
        FILE *fp;
        DIR *d;
        struct stat st;
        struct dirent *entry;
        int found = 0;

#ifdef _WIN32
        _mkdir(TESTROOT);
#else
        mkdir(TESTROOT, 0777);
#endif
        check(acps3_mkdir("wrapped", 0777) == 0 || acps3_file_exists("wrapped") ||
              (acps3_stat("wrapped", &st) == 0 && S_ISDIR(st.st_mode)),
              "acps3_mkdir creates <root>/wrapped", "");

        fp = acps3_fopen("wrapped/probe.txt", "w");
        check(fp != NULL, "acps3_fopen(\"wrapped/probe.txt\", \"w\") writes under the root", "");
        if(fp)
        {
            fputs("acps3\n", fp);
            fclose(fp);
        }
        check(acps3_file_exists("wrapped/probe.txt"), "acps3_file_exists finds it", "");
        check(acps3_stat("wrapped/probe.txt", &st) == 0 && S_ISREG(st.st_mode),
              "acps3_stat reports a regular file", "");

        d = acps3_opendir("wrapped");
        check(d != NULL, "acps3_opendir lists the rooted directory", "");
        if(d)
        {
            while((entry = readdir(d)) != NULL)
                if(strcmp(entry->d_name, "probe.txt") == 0) found = 1;
            closedir(d);
        }
        check(found == 1, "readdir shows the file written through the wrapper", "");

        check(acps3_rename("wrapped/probe.txt", "wrapped/probe2.txt") == 0 &&
              acps3_file_exists("wrapped/probe2.txt"),
              "acps3_rename works across the rooted paths", "");
        check(acps3_remove("wrapped/probe2.txt") == 0, "acps3_remove deletes it", "");
        check(!acps3_file_exists("wrapped/probe2.txt"), "the file is gone", "");
    }

    /* ---- 4. timing -------------------------------------------------------- */
    printf("[time]\n");
    {
        unsigned long long before = acps3_microseconds();
        unsigned int ms_before = acps3_millis();
        acps3_sleep(50);
        {
            unsigned long long after = acps3_microseconds();
            unsigned int ms_after = acps3_millis();
            check(after > before, "microseconds advance", "");
            check((after - before) >= 40000ULL, "50 ms sleep took at least 40 ms", "");
            check(ms_after >= ms_before, "millis do not go backwards", "");
        }
    }

    /* ---- 5. logging / fatal paths do not crash --------------------------- */
    printf("[logging]\n");
    acps3_log("this line is the platform layer's own log format");
    acps3_diag_log("(diagnostic line: suppressed unless diag logging is enabled)");
    check(true, "acps3_log / acps3_diag_log return", "");

    /* ---- 6. teardown ----------------------------------------------------- */
    printf("[shutdown]\n");
    acps3_platform_shutdown();
    check(!acps3_platform_ready(), "platform is no longer ready", "");
    acps3_platform_shutdown();
    check(true, "second shutdown is harmless", "");

    printf("\n%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
