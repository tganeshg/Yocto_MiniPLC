#include "plc_io.h"
#include "plc_image.h"

#include <gpiod.h>
#include <json-c/json.h>

#include <stdio.h>
#include <string.h>

#define CFG "/etc/plc/config.json"
#define N PLC_DO_COUNT

static struct gpiod_line_bulk s_in, s_out;
static bool s_ok;

static void lines_from(struct json_object *gpio, const char *key, int out[N])
{
    struct json_object *a = NULL, *e;
    if (!gpio || !json_object_object_get_ex(gpio, key, &a) || !json_object_is_type(a, json_type_array) ||
        json_object_array_length(a) < N)
        return;
    int v[N];
    for (size_t i = 0; i < N; i++) {
        e = json_object_array_get_idx(a, i);
        if (!json_object_is_type(e, json_type_int)) return;
        v[i] = json_object_get_int(e);
    }
    memcpy(out, v, sizeof(v));
}

int plc_io_open(void)
{
    /* BCM lines; change them in /etc/plc/config.json */
    int di[N] = { 17, 18, 27, 22 }, dout[N] = { 23, 24, 25, 5 }, zero[N] = { 0 };
    char chip_name[128] = "/dev/gpiochip0";
    struct json_object *root = json_object_from_file(CFG), *gpio = NULL, *c = NULL;
    if (root && json_object_object_get_ex(root, "gpio", &gpio)) {
        if (json_object_object_get_ex(gpio, "chip", &c) && json_object_is_type(c, json_type_string))
            snprintf(chip_name, sizeof(chip_name), "%s", json_object_get_string(c));
        lines_from(gpio, "di_lines", di);
        lines_from(gpio, "do_lines", dout);
    }
    if (root) json_object_put(root);

    struct gpiod_chip *chip = gpiod_chip_open(chip_name);
    if (!chip) { perror("[PLC] gpio chip"); return -1; }
    gpiod_line_bulk_init(&s_in);
    gpiod_line_bulk_init(&s_out);
    for (int i = 0; i < (int)N; i++) {
        struct gpiod_line *a = gpiod_chip_get_line(chip, (unsigned)di[i]), *b = gpiod_chip_get_line(chip, (unsigned)dout[i]);
        if (!a || !b) { fprintf(stderr, "[PLC] GPIO line %d or %d does not exist\n", di[i], dout[i]); goto bad; }
        gpiod_line_bulk_add(&s_in, a);
        gpiod_line_bulk_add(&s_out, b);
    }
    if (gpiod_line_request_bulk_output(&s_out, "plc-runtime", zero) != 0 ||
        gpiod_line_request_bulk_input(&s_in, "plc-runtime") != 0) {
        perror("[PLC] GPIO lines");
        goto bad;
    }
    s_ok = true;
    return 0;
bad:
    gpiod_chip_close(chip);
    return -1;
}

int plc_io_read(uint32_t *di)
{
    int v[N];
    if (!s_ok || gpiod_line_get_value_bulk(&s_in, v) != 0) return -1;
    *di = 0;
    for (unsigned i = 0; i < N; i++) *di |= (v[i] ? 1u : 0u) << i;
    return 0;
}

int plc_io_write(uint32_t dout)
{
    int v[N];
    if (!s_ok) return -1;
    for (unsigned i = 0; i < N; i++) v[i] = (dout >> i) & 1u;
    return gpiod_line_set_value_bulk(&s_out, v);
}
