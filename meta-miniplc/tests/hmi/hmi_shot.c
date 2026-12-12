/* Draws tabs of the real HMI (menu.c) into picture files, no panel needed.
 * hmi_shot OUT_DIR SECONDS TAB...   tab numbers as in MAIN_MENU_ID, e.g. 4 = IoT */
#include "menu.c"

static uint32_t fb[800 * 480];

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) { (void)a; (void)px; lv_display_flush_ready(d); }
static uint32_t tick(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: hmi_shot OUT_DIR SECONDS TAB...\n"); return 2; }
    if (mdcu_pool_open() != 0) { perror("pool"); return 1; }
    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *d = lv_display_create(800, 480);
    lv_display_set_flush_cb(d, flush);
    lv_display_set_buffers(d, fb, NULL, sizeof(fb), LV_DISPLAY_RENDER_MODE_DIRECT);
    menu_create();
    sleep((unsigned)atoi(argv[2]));
    for (int i = 3; i < argc; i++) {
        int tab = atoi(argv[i]);
        if (tab < 0 || tab >= mm_count) continue;
        lv_tabview_set_active(tabview, (uint32_t)tab, LV_ANIM_OFF);
        iot_update();
        overview_update();
        for (int k = 0; k < 20; k++) { lv_timer_handler(); usleep(20000); }
        char path[512];
        snprintf(path, sizeof(path), "%s/hmi-tab%d.ppm", argv[1], tab);
        FILE *f = fopen(path, "w");
        if (!f) { perror(path); return 1; }
        fprintf(f, "P6 800 480 255\n");
        for (int p = 0; p < 800 * 480; p++) {
            unsigned char c[3] = { (unsigned char)(fb[p] >> 16), (unsigned char)(fb[p] >> 8), (unsigned char)fb[p] };
            fwrite(c, 1, 3, f);
        }
        fclose(f);
    }
    return 0;
}
