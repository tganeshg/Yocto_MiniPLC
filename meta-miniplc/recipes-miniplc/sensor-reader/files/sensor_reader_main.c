/**
 * @file sensor_reader_main.c
 * FlexiDon iX sensor reader: the DHT11 temperature and humidity sensor on the
 * board, stored as the tags io.temp1 (0.1 °C) and io.rh1 (0.1 %RH).
 *
 * The kernel's dht11 driver does the reading (overlay dht11 in config.txt): it
 * times the sensor's pulses, a few microseconds each, which a program could not
 * do on this single core next to the real-time PLC. Here we only read its two
 * IIO files. This process runs at normal priority.
 *
 * A DHT11 often fails a read (on a Pi B+ about one in two: the USB interrupt
 * delays the driver's). That is not a fault: a failed read is tried again a
 * second later, and the tags turn bad only after FAIL_AFTER failed reads in a
 * row (about 30 s), keeping their last good value meanwhile.
 *
 * SENSOR_IIO_DIR and SENSOR_READ_MS change the IIO directory and the period,
 * for the tests on the PC.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <mdcu_pool.h>
#include <mdcu_tag.h>

#include "driver_main.h"

#define IIO_DIR     "/sys/bus/iio/devices"
#define READ_MS     2000    /* between good reads; the driver keeps a value 2 s */
                            /* a failed read is tried again after READ_MS / 2 (the DHT11 needs 1 s) */
#define FAIL_AFTER  25      /* failed reads in a row before the tags turn bad */
#define PATH_LEN    512     /* the device directory; file names in it are short */

typedef struct {
    const char     *id;     /* tag */
    const char     *file;   /* IIO attribute, in thousandths */
    long            min, max;
    mdcu_tag_ref_t  ref;
    bool            found;
} chan_t;

static chan_t g_ch[] = {
    { "io.temp1", "in_temp_input",             -40000,  80000, { 0 }, false },
    /* 0 %RH is not air: a DHT11 sometimes answers all zeros just after power-up */
    { "io.rh1",   "in_humidityrelative_input",    1000, 100000, { 0 }, false },
};
#define N_CH (sizeof(g_ch) / sizeof(g_ch[0]))

static const char *g_root = IIO_DIR;
static char        g_dev[PATH_LEN];     /* the sensor's IIO directory, "" = not found */
static uint32_t    g_gen;          /* tag table generation the handles are from */
static unsigned    g_fail;         /* failed reads in a row */
static bool        g_bad;          /* tags reported bad */
static bool        g_said_missing;
static unsigned    g_read_ms = READ_MS;
static uint64_t    g_next_ms;      /* when to read next, CLOCK_MONOTONIC */

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* Reads a whole small file. 0, or -1 with errno (EIO, ETIMEDOUT from the driver). */
static int read_text(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, n - 1);
    int e = errno;
    close(fd);
    if (r < 0) { errno = e; return -1; }
    buf[r] = '\0';
    return 0;
}

static bool is_dht11(const char *dir)
{
    char path[PATH_LEN + 64], name[64];
    snprintf(path, sizeof(path), "%s/name", dir);
    return read_text(path, name, sizeof(name)) == 0 && strncmp(name, "dht11", 5) == 0;
}

/* The first IIO device whose name starts with "dht11" ("dht11@4"). */
static bool find_device(void)
{
    DIR *d = opendir(g_root);
    g_dev[0] = '\0';
    if (!d) return false;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "iio:device", 10) != 0) continue;
        if (snprintf(g_dev, sizeof(g_dev), "%s/%s", g_root, e->d_name) >= (int)sizeof(g_dev)) continue;
        if (is_dht11(g_dev)) break;
        g_dev[0] = '\0';
    }
    closedir(d);
    return g_dev[0] != '\0';
}

static void find_tags(void)
{
    g_gen = mdcu_tag_generation();
    for (size_t i = 0; i < N_CH; i++)
        g_ch[i].found = mdcu_tag_find(g_ch[i].id, &g_ch[i].ref) == 0;
}

/* One value in thousandths. 0, or -1 with errno; ERANGE if the sensor's value is impossible. */
static int read_milli(const chan_t *c, long *out)
{
    char path[PATH_LEN + 64], buf[32], *end;
    snprintf(path, sizeof(path), "%s/%s", g_dev, c->file);
    if (read_text(path, buf, sizeof(buf)) != 0) return -1;
    errno = 0;
    long v = strtol(buf, &end, 10);
    if (end == buf || errno) { errno = EINVAL; return -1; }
    if (v < c->min || v > c->max) { errno = ERANGE; return -1; }
    *out = v;
    return 0;
}

static void store(chan_t *c, long milli)
{
    /* thousandths -> tenths, rounded */
    long tenths = (milli + (milli >= 0 ? 50 : -50)) / 100;
    uint16_t w = (uint16_t)(int16_t)tenths;
    if (!c->found) return;
    if (mdcu_tag_write(&c->ref, &w, 1) != 0 && errno == ESTALE) {
        c->found = mdcu_tag_find(c->id, &c->ref) == 0;
        if (c->found) mdcu_tag_write(&c->ref, &w, 1);
    }
}

static void failed(int err)
{
    if (++g_fail < FAIL_AFTER) return;
    if (!g_bad)
        fprintf(stderr, "[SENSOR] %u reads failed in a row (%s); tags bad until it reads again\n",
                g_fail, g_dev[0] ? strerror(err) : "no dht11 device");
    g_bad = true;
    for (size_t i = 0; i < N_CH; i++)
        if (g_ch[i].found)
            mdcu_tag_fail(&g_ch[i].ref, err == ERANGE ? MDCU_R_OUT_OF_RANGE : MDCU_R_NO_CONNECTION);
}

static void sensor_init(void)
{
    const char *r = getenv("SENSOR_IIO_DIR");
    if (r && *r) g_root = r;
    find_tags();
}

static void sensor_tick(void)
{
    /* Ticks come every READ_MS / 2: read after READ_MS when the last read was
     * good, at once (a tick later) when it failed. */
    if (now_ms() < g_next_ms)
        return;
    g_next_ms = 0;
    if (mdcu_tag_generation() != g_gen)
        find_tags();

    /* The number can change when the driver is loaded again; check it is still ours. */
    if (g_dev[0] && !is_dht11(g_dev))
        g_dev[0] = '\0';
    if (!g_dev[0] && !find_device()) {
        if (!g_said_missing)
            fprintf(stderr, "[SENSOR] no dht11 device in %s (overlay dht11 in config.txt?)\n", g_root);
        g_said_missing = true;
        failed(ENODEV);
        return;
    }
    if (g_said_missing) fprintf(stderr, "[SENSOR] found %s\n", g_dev);
    g_said_missing = false;

    long v[N_CH];
    for (size_t i = 0; i < N_CH; i++) {
        if (read_milli(&g_ch[i], &v[i]) != 0) {
            int e = errno;
            if (e == ENOENT || e == ENODEV) g_dev[0] = '\0';   /* gone: look again */
            failed(e);
            return;
        }
    }
    for (size_t i = 0; i < N_CH; i++)
        store(&g_ch[i], v[i]);
    if (g_bad)
        fprintf(stderr, "[SENSOR] reading again after %u failed reads\n", g_fail);
    g_fail = 0;
    g_bad = false;
    g_next_ms = now_ms() + g_read_ms - g_read_ms / 4;   /* the next tick after READ_MS */
}

static void sensor_deinit(void) { }

int main(void)
{
    const char *ms = getenv("SENSOR_READ_MS");
    if (ms && atoi(ms) > 0) g_read_ms = (unsigned)atoi(ms);
    driver_t drv = {
        .name    = "SENSOR",
        .init    = sensor_init,
        .tick    = sensor_tick,
        .deinit  = sensor_deinit,
        .tick_ms = g_read_ms / 2,
    };
    return driver_main(&drv);
}
