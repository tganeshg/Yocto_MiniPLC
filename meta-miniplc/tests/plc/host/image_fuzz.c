/* Damaged program images with a correct checksum must be refused or run safely.
 *   image_fuzz FILE ROUNDS     (built with sanitizers) */
#include "plc_exec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc < 3) return 64;
    FILE *f = fopen(argv[1], "rb");
    static uint8_t org[1 << 20], buf[1 << 20];
    size_t n = f ? fread(org, 1, sizeof(org), f) : 0;
    int loaded = 0, rounds = atoi(argv[2]);
    char err[128];
    if (!n) return 1;
    srand(1);
    for (int r = 0; r < rounds; r++) {
        memcpy(buf, org, n);
        size_t len = n;
        for (int k = rand() % 6; k >= 0; k--) buf[12 + (size_t)rand() % (n - 12)] = (uint8_t)rand();
        if (rand() % 20 == 0) len = (size_t)rand() % n;
        if (len >= 12) { uint32_t c = plc_crc32(buf + 12, len - 12); memcpy(buf + 8, &c, 4); }
        plc_image_t im;
        plc_exec_t x;
        if (plc_image_load(buf, len, &im, err, sizeof(err)) != 0) continue;
        loaded++;
        if (plc_exec_init(&x, &im) != 0) return 1;
        for (int s = 0; s < 5; s++) (void)plc_exec_scan(&x, s * 10);
        plc_exec_restart(&x);
        plc_exec_free(&x);
    }
    printf("image fuzz: %d rounds, %d accepted and run\n", rounds, loaded);
    return 0;
}
