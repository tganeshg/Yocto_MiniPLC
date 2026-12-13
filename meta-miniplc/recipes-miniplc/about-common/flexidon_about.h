/*
 * flexidon_about --- what the About screens show (web and display, the same data).
 *
 * Read from files, so both screens agree and no process has to ask another:
 *   ROOT/etc/flexidon-device            the product as the customer sees it: name, model,
 *                                       serial, manufacturer, support (set at the factory)
 *   ROOT/etc/flexidon-release           product version, build time, commit, the parts
 *                                       as built (scripts/flexidon-release.sh)
 *   ROOT/usr/share/flexidon/parts/<id>  one per part: name, version, build, pid files
 *                                       (classes/flexidon-part.bbclass)
 *   ROOT/proc/device-tree/model, ROOT/proc/cpuinfo (Serial), ROOT/sys/class/net/eth0/address,
 *   uname(), eth0: kernel, board, board serial, MAC, IP address
 * Customer screens show the product part only (fxa_info_t first block); the rest is for
 * Diagnostics.
 * ROOT is "" on the device; tests use a folder of their own (FLEXIDON_ROOT). Pid files
 * listed in the parts are always the real ones.
 */
#ifndef FLEXIDON_ABOUT_H
#define FLEXIDON_ABOUT_H

#include <stdbool.h>

#define FXA_MAX_PARTS 16
#define FXA_MAX_PIDS  4

typedef enum { FXA_RUN_NONE = 0, FXA_RUN_YES, FXA_RUN_NO, FXA_RUN_SOME } fxa_run_t;

typedef struct {
    char      id[32];               /* package name, e.g. plc-firmware */
    char      name[48];             /* e.g. "Firmware (REST, tags)" */
    char      version[16];
    char      build[16];            /* e.g. r18 */
    int       order;
    int       n_pids;
    bool      pid_running[FXA_MAX_PIDS];
    fxa_run_t running;              /* NONE: not a service */
    bool      differs;              /* not the build listed in the release file */
} fxa_part_t;

typedef struct {
    /* --- for customers (About) --- */
    char       model_name[48];      /* "FlexiDon iX-100"; "FlexiDon iX" without a device file */
    char       model[24];
    char       hw_rev[16];
    char       tagline[64];
    char       manufacturer[64];
    char       support_email[64];
    char       support_web[64];
    char       source_email[64];    /* where to ask for GPL / LGPL source */
    char       serial[40];          /* product serial: SERIAL, else SERIAL_PREFIX-<board serial> */
    char       release_date[16];    /* "2026-12-13", from the build time */
    char       ip[16];              /* eth0 IPv4, "" if none */
    char       mac[24];             /* eth0 */
    /* --- for service (Diagnostics) --- */
    bool       release;             /* the release file was there */
    char       product[32];
    char       version[16];         /* product version; from the parts if no release file */
    char       build_time[32];      /* ISO UTC as written, "" if unknown */
    char       commit[32];
    char       kernel[65];          /* uname -r */
    bool       realtime;            /* PREEMPT_RT */
    char       os[64];              /* PRETTY_NAME of os-release, "" if none */
    char       board[64];           /* device tree model, e.g. Raspberry Pi Model B Plus Rev 1.2 */
    char       board_serial[24];
    char       hostname[65];
    int        n_parts;
    int        n_differ;            /* parts not as built (another build, or missing) */
    fxa_part_t parts[FXA_MAX_PARTS];   /* by order */
} fxa_info_t;

/* Fills `a`. Never fails: what is not there stays empty. */
void fxa_read(const char *root, fxa_info_t *a);

/* ROOT for fxa_read: $FLEXIDON_ROOT (tests), else "" (the device). */
const char *fxa_root(void);

/* eth0's IPv4 address into ip[16] ("" if none); fxa_read does the same. For screens
 * that keep showing it (DHCP can come later). */
void fxa_read_ip(const char *root, char ip[16]);

#endif
