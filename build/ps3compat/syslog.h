/*
 * build/ps3compat/syslog.h -- <syslog.h> for the PS3 client build.
 *
 * src/log.cpp is written for a desktop UNIX: on any non-Windows, non-Apple
 * platform it pulls <syslog.h> and, when AC uses syslog logging, calls
 * openlog()/syslog()/closelog().  PSL1GHT's newlib has no syslog at all and
 * there is no syslogd on a console, so this header provides the interface and
 * routes the messages to stderr (which is the TTY / debugnet stream).
 *
 * This directory is added LAST to the include path (build/config-client.mk),
 * so it can only fill gaps: it never shadows a header the SDK actually has.
 * Only the pieces src/log.cpp uses are here, which is deliberate -- a stub that
 * accepts everything would hide a future caller.
 */

#ifndef ACPS3_COMPAT_SYSLOG_H
#define ACPS3_COMPAT_SYSLOG_H

#include <stdio.h>
#include <stdarg.h>

/* priorities (the subset AC maps its log levels onto) */
#define LOG_EMERG   0
#define LOG_ALERT   1
#define LOG_CRIT    2
#define LOG_ERR     3
#define LOG_WARNING 4
#define LOG_NOTICE  5
#define LOG_INFO    6
#define LOG_DEBUG   7

/* facilities (AC exposes local0..local7) */
#define LOG_KERN     (0<<3)
#define LOG_USER     (1<<3)
#define LOG_MAIL     (2<<3)
#define LOG_DAEMON   (3<<3)
#define LOG_AUTH     (4<<3)
#define LOG_SYSLOG   (5<<3)
#define LOG_LPR      (6<<3)
#define LOG_NEWS     (7<<3)
#define LOG_UUCP     (8<<3)
#define LOG_CRON     (9<<3)
#define LOG_AUTHPRIV (10<<3)
#define LOG_FTP      (11<<3)
#define LOG_LOCAL0   (16<<3)
#define LOG_LOCAL1   (17<<3)
#define LOG_LOCAL2   (18<<3)
#define LOG_LOCAL3   (19<<3)
#define LOG_LOCAL4   (20<<3)
#define LOG_LOCAL5   (21<<3)
#define LOG_LOCAL6   (22<<3)
#define LOG_LOCAL7   (23<<3)

/* options */
#define LOG_PID     0x01
#define LOG_CONS    0x02
#define LOG_NDELAY  0x08
#define LOG_NOWAIT  0x10

#ifdef __cplusplus
extern "C" {
#endif

static char acps3_compat_syslog_ident[32] = "assaultcube";

static inline void openlog(const char *ident, int option, int facility)
{
    (void)option;
    (void)facility;
    if (!ident)
        return;
    {
        unsigned i = 0;
        for (; ident[i] && i < sizeof(acps3_compat_syslog_ident) - 1; i++)
            acps3_compat_syslog_ident[i] = ident[i];
        acps3_compat_syslog_ident[i] = '\0';
    }
}

static inline void closelog(void) {}

/* There is no syslog daemon on the console: the TTY is the sink. */
static inline void syslog(int priority, const char *fmt, ...)
{
    va_list args;

    fprintf(stderr, "[%s] ", acps3_compat_syslog_ident);
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
    (void)priority;
}

#ifdef __cplusplus
}
#endif

#endif /* ACPS3_COMPAT_SYSLOG_H */
