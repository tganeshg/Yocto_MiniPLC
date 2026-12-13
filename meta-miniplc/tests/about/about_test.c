/* flexidon_about on the PC: a folder as the device's root, see run_host_test.sh. */
#include "flexidon_about.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int passed, failed;
#define CHECK(c, what) do { if (c) { passed++; printf("  ok   %s\n", what); } else { failed++; printf("  FAIL %s\n", what); } } while (0)

static void put(const char *root, const char *rel, const char *text)
{
    char p[512];
    snprintf(p, sizeof(p), "%s%s", root, rel);
    FILE *f = fopen(p, "w");
    if (!f) { perror(p); exit(2); }
    fputs(text, f);
    fclose(f);
}

static const fxa_part_t *part(const fxa_info_t *a, const char *id)
{
    for (int i = 0; i < a->n_parts; i++) if (!strcmp(a->parts[i].id, id)) return &a->parts[i];
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "about_test ROOT PIDDIR\n"); return 2; }
    const char *R = argv[1], *P = argv[2];
    static fxa_info_t a;
    char t[512];

    puts("== as built (make_root.sh)");
    fxa_read(R, &a);
    CHECK(a.release && !strcmp(a.version, "1.2.0") && !strcmp(a.product, "FlexiDon iX"), "release file: FlexiDon iX 1.2.0");
    CHECK(!strcmp(a.build_time, "2026-12-13T05:12:00Z") && !strcmp(a.commit, "abc1234"), "build time and commit");
    CHECK(a.n_parts == 9 && a.n_differ == 0, "9 parts, none differs");
    CHECK(!strcmp(a.parts[0].id, "plc-firmware") && !strcmp(a.parts[8].id, "libmdcu-pool"), "in their order (firmware first, pool library last)");
    const fxa_part_t *fw = part(&a, "plc-firmware"), *mq = part(&a, "mqtt-publisher"), *web = part(&a, "mini-plc-web");
    CHECK(fw && !strcmp(fw->name, "Firmware (REST, tags)") && fw->build[0] == 'r' && !strcmp(fw->version, "1.2.0"), "a part: name, version, build");
    CHECK(mq && mq->n_pids == 2 && web && web->running == FXA_RUN_NONE, "MQTT has two services, the web pages none");
    CHECK(fw && fw->running == FXA_RUN_NO, "no pid file: not running");
    CHECK(a.kernel[0] && a.hostname[0], "kernel and host name from uname");
    CHECK(!strcmp(a.model_name, "FlexiDon iX-100") && !strcmp(a.model, "FX-100") && !strcmp(a.hw_rev, "R1"), "device file: product, model, revision");
    CHECK(!strcmp(a.manufacturer, "Your Company Ltd.") && !strcmp(a.support_email, "support@example.com")
          && !strcmp(a.source_email, "opensource@example.com"), "manufacturer, support, source offer");
    CHECK(!strcmp(a.release_date, "2026-12-13") && !strcmp(a.ip, "10.42.0.252"), "release date, IP address");
    CHECK(!a.serial[0], "no board serial yet: no product serial");

    puts("== hardware");
    put(R, "/proc/device-tree/model", "Raspberry Pi Model B Plus Rev 1.2");     /* the device's has a NUL, no newline */
    put(R, "/proc/cpuinfo", "processor\t: 0\nHardware\t: BCM2835\nSerial\t\t: 0000000012801acf\nModel\t\t: x\n");
    put(R, "/sys/class/net/eth0/address", "b8:27:eb:80:1a:cf\n");
    put(R, "/etc/os-release", "NAME=\"Poky\"\nPRETTY_NAME=\"Poky 4.0.25 (kirkstone)\"\n");
    fxa_read(R, &a);
    CHECK(!strcmp(a.board, "Raspberry Pi Model B Plus Rev 1.2") && !strcmp(a.board_serial, "0000000012801acf"), "board and its serial (Diagnostics)");
    CHECK(!strcmp(a.serial, "FX100-12801ACF"), "product serial: prefix and the board's last 8 digits");
    CHECK(!strcmp(a.mac, "B8:27:EB:80:1A:CF") && !strcmp(a.os, "Poky 4.0.25 (kirkstone)"), "MAC (upper case) and OS");
    snprintf(t, sizeof(t), "%s/etc/flexidon-device", R);
    char dev[2048] = "";
    FILE *df = fopen(t, "r");
    size_t dn = df ? fread(dev, 1, sizeof(dev) - 1, df) : 0;
    if (df) fclose(df);
    dev[dn] = '\0';
    put(R, "/etc/flexidon-device", "MODEL_NAME=\"Acme Box\"\nSERIAL=\"AB-000042\"\n");
    fxa_read(R, &a);
    CHECK(!strcmp(a.serial, "AB-000042") && !strcmp(a.model_name, "Acme Box") && !a.support_email[0], "a set serial wins; what is missing stays empty");
    snprintf(t, sizeof(t), "%s/etc/flexidon-device", R);
    unlink(t);
    fxa_read(R, &a);
    CHECK(!strcmp(a.model_name, "FlexiDon iX") && !strcmp(a.serial, "12801ACF"), "no device file: product name, the board's digits");
    put(R, "/etc/flexidon-device", dev);
    char ip[16];
    put(R, "/run/flexidon-ip", "");
    fxa_read_ip(R, ip);
    CHECK(!ip[0], "no address: empty");
    put(R, "/run/flexidon-ip", "10.42.0.252\n");

    puts("== running");
    snprintf(t, sizeof(t), "%d\n", (int)getpid());
    char pf[300], pf2[300], spec[700];
    snprintf(pf, sizeof(pf), "%s/a.pid", P);
    snprintf(pf2, sizeof(pf2), "%s/b.pid", P);
    put("", pf, t);
    put("", pf2, "999999\n");
    snprintf(spec, sizeof(spec), "name=MQTT JSON / Sparkplug B\nversion=1.2.0\nbuild=%s\norder=50\npidfiles=%s %s\n", mq->build, pf, pf2);
    put(R, "/usr/share/flexidon/parts/mqtt-publisher", spec);
    fxa_read(R, &a);
    mq = part(&a, "mqtt-publisher");
    CHECK(mq->running == FXA_RUN_SOME && mq->pid_running[0] && !mq->pid_running[1], "one of two services runs");
    snprintf(spec, sizeof(spec), "name=MQTT JSON / Sparkplug B\nversion=1.2.0\nbuild=%s\norder=50\npidfiles=%s\n", mq->build, pf);
    put(R, "/usr/share/flexidon/parts/mqtt-publisher", spec);
    fxa_read(R, &a);
    CHECK(part(&a, "mqtt-publisher")->running == FXA_RUN_YES && a.n_differ == 0, "running, still as built");

    puts("== a part replaced, one missing");
    put(R, "/usr/share/flexidon/parts/plc-runtime", "name=PLC runtime\nversion=1.2.0\nbuild=r99\norder=20\npidfiles=\n");
    fxa_read(R, &a);
    CHECK(a.n_differ == 1 && part(&a, "plc-runtime")->differs && !part(&a, "plc-firmware")->differs, "another build: that part differs");
    put(R, "/usr/share/flexidon/parts/plc-runtime", "name=PLC runtime\nversion=1.3.0\nbuild=r1\norder=20\npidfiles=\n");
    fxa_read(R, &a);
    CHECK(a.n_differ == 1 && part(&a, "plc-runtime")->differs, "same build, other version: differs");
    snprintf(t, sizeof(t), "%s/usr/share/flexidon/parts/dlms-poller", R);
    unlink(t);
    fxa_read(R, &a);
    CHECK(a.n_parts == 8 && a.n_differ == 2, "a part gone counts too");

    puts("== no release file (parts copied onto an older device)");
    snprintf(t, sizeof(t), "%s/etc/flexidon-release", R);
    unlink(t);
    fxa_read(R, &a);
    CHECK(!a.release && !strcmp(a.version, "1.2.0") && a.n_differ == 0 && !a.build_time[0], "version from the first part, nothing differs, no build time");

    puts("== nothing at all");
    fxa_read("/nonexistent-root", &a);
    CHECK(!a.release && !a.version[0] && a.n_parts == 0 && !strcmp(a.product, "FlexiDon iX") && a.kernel[0]
          && !strcmp(a.model_name, "FlexiDon iX") && !a.ip[0], "empty, no crash");

    printf("about: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
