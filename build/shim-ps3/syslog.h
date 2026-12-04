/*
syslog.h - PS3 build compatibility stub (build/shim-ps3/)

src/log.cpp takes its unix branch on PS3 (not WIN32, not __APPLE__) and does

    #include <syslog.h>
    #define AC_USE_SYSLOG
    static const int facilities[] = { LOG_LOCAL0, ... };
    static const int levels[] = { LOG_DEBUG, LOG_DEBUG, LOG_INFO, LOG_WARNING, LOG_ERR };
    openlog(ident, LOG_NDELAY, facilities[facility]);
    syslog(levels[ll->level], "%s", l);
    closelog();

PSL1GHT/newlib has no <syslog.h>, and a console has no syslogd to talk to.  So
this stub supplies the constants and the three prototypes, and src/ps3platform.cpp
under -DACPS3_SYSLOG_STUBS supplies the (no-op) functions.  Consequences, which
are documented in docs/server-port.md:

  * the boot line still says "syslog(INFO)" because AC's log.cpp decides that
    from AC_USE_SYSLOG, but nothing is sent anywhere;
  * the first syslog() call logs one line to the console saying so, so nobody
    debugs a missing log for an hour;
  * console and file logging (the two targets that matter on a console) are
    unaffected.  Use -DACPS3_UDP_LOG_IP/... for a remote log sink.

Values are the Linux ones, so the same levels AC's Windows branch hard-codes
(7,7,6,4,3) come out of the same table.
*/
#ifndef ACPS3_SHIM_SYSLOG_H
#define ACPS3_SHIM_SYSLOG_H

/* priorities */
#define LOG_EMERG   0
#define LOG_ALERT   1
#define LOG_CRIT    2
#define LOG_ERR     3
#define LOG_WARNING 4
#define LOG_NOTICE  5
#define LOG_INFO    6
#define LOG_DEBUG   7

/* facilities */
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

/* openlog() options */
#define LOG_PID     0x01
#define LOG_CONS    0x02
#define LOG_ODELAY  0x04
#define LOG_NDELAY  0x08
#define LOG_NOWAIT  0x10
#define LOG_PERROR  0x20

#ifdef __cplusplus
extern "C" {
#endif

void openlog(const char *ident, int option, int facility);
void closelog(void);
void syslog(int priority, const char *format, ...);

#ifdef __cplusplus
}
#endif

#endif /* ACPS3_SHIM_SYSLOG_H */
