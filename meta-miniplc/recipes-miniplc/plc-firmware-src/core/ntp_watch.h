#ifndef NTP_WATCH_H
#define NTP_WATCH_H

/* Start the background check that makes chronyd retry failed DNS lookups
 * promptly. Returns 0, or an errno value. */
int ntp_watch_start(void);

#endif
