/* Draws tabs of the real HMI (menu.c) into picture files, no panel needed.
 * hmi_shot OUT_DIR SECONDS TAB...   page numbers as in MAIN_MENU_ID, e.g. 4 = IoT; 7 Protocols with DLMS; 8 Settings with
 * the Restart question;
 * the network screens (net_view.c): 10 list, 11 Ethernet, 12 Wi-Fi, 13 CAN, 14 device
 * name, 15 Ethernet with the keyboard open.
 * Screens (screens_view.c, design 05), each a picture hmi-<arg>.ppm: s<N> page N (after 4 s of
 * trend samples), sl the page list, st<I> tap object I, sk<TEXT> type into the keypad and press
 * OK, sy press Yes and wait for the PLC's answer, sw<FILE> put FILE in place of the pages file (as a
 * save from the web) and look for it. Pictures hmi-s<NN>.ppm, NN = the argument's position. What is
 * open is printed: "screens <NN> <arg> <state> <text>". */
#include "menu.c"
#include "net_view.c"   /* its statics, for the keyboard picture */
#include "screens_config.h"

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
        if (argv[i][0] == 's') {                   /* Screens */
            const char *a = argv[i];
            char msg[200];
            mmInst.current_mmId = mm_screens_id;
            lv_tabview_set_active(tabview, mm_screens_id, LV_ANIM_OFF);
            if (a[1] >= '0' && a[1] <= '9') {
                sv_show_page((uint32_t)atoi(a + 1));
                for (int k = 0; k < 40; k++) { sv_second(); lv_timer_handler(); usleep(100000); }
            } else if (a[1] == 'l') sv_list(true);
            else if (a[1] == 't') {
                int r = sv_test_tap((uint32_t)atoi(a + 2));
                if (r <= 0) printf("screens %s %s\n", a, r ? "no such button or input" : "is greyed out");
            }
            else if (a[1] == 'k') sv_test_keypad(a + 2);
            else if (a[1] == 'w') {
                char tmp[300];
                snprintf(tmp, sizeof(tmp), "%s.new", SCR_CONFIG_FILE);
                FILE *src = fopen(a + 2, "r"), *dst = fopen(tmp, "w");
                int ch;
                while (src && dst && (ch = fgetc(src)) != EOF) fputc(ch, dst);
                if (src) fclose(src);
                if (dst) fclose(dst);
                rename(tmp, SCR_CONFIG_FILE);
                sv_second();
            } else if (a[1] == 'y') {
                sv_test_yes();
                for (int k = 0; k < 100 && sv_test_state(NULL, 0) == 3; k++) { sv_update(); lv_timer_handler(); usleep(50000); }
            }
            sv_update();
            for (int k = 0; k < 20; k++) { lv_timer_handler(); usleep(20000); }
            int st = sv_test_state(msg, sizeof(msg));
            printf("screens %02d %s %d %s\n", i, a, st, msg);
            fflush(stdout);
            char path[512];
            snprintf(path, sizeof(path), "%s/hmi-s%02d.ppm", argv[1], i);
            FILE *f = fopen(path, "w");
            if (!f) { perror(path); return 1; }
            fprintf(f, "P6 800 480 255\n");
            for (int p = 0; p < 800 * 480; p++) {
                unsigned char c[3] = { (unsigned char)(fb[p] >> 16), (unsigned char)(fb[p] >> 8), (unsigned char)fb[p] };
                fwrite(c, 1, 3, f);
            }
            fclose(f);
            continue;
        }
        int tab = atoi(argv[i]);
        if (tab >= 10 && tab <= 15) {
            lv_tabview_set_active(tabview, mm_settings_id, LV_ANIM_OFF);
            network_open_cb(NULL);
            nv_open(NULL, tab == 15 ? NV_ETH : (nv_page_t)(tab - 10));
            if (tab == 15) {                       /* Fixed, keyboard on the gateway */
                lv_buttonmatrix_set_button_ctrl(mode_bm, 1, LV_BUTTONMATRIX_CTRL_CHECKED);
                mode_cb(NULL);
                kb_show(ip_ta[2]);
            }
            for (int k = 0; k < 40; k++) {         /* the worker answers: state, networks */
                if (k % 10 == 0) nv_update();
                lv_timer_handler();
                usleep(50000);
            }
        } else if (tab == 7) {                     /* Protocols, DLMS picked */
            proto_sel = 1;
            lv_dropdown_set_selected(pr_dd, 1);
            lv_dropdown_set_text(pr_dd, proto_name[1]);
            proto_show();
            mmInst.current_mmId = mm_protocols_id;
            lv_tabview_set_active(tabview, mm_protocols_id, LV_ANIM_OFF);
        } else if (tab == 8) {                     /* Settings, the Restart question open */
            mmInst.current_mmId = mm_settings_id;
            lv_tabview_set_active(tabview, mm_settings_id, LV_ANIM_OFF);
            reboot_ask_cb(NULL);
        } else if (tab < 0 || tab >= mm_count) continue;
        else {
            if (tab == mm_protocols_id) {
                proto_sel = 0;
                lv_dropdown_set_selected(pr_dd, 0);
                lv_dropdown_set_text(pr_dd, proto_name[0]);
                proto_show();
            }
            mmInst.current_mmId = (uint32_t)tab;
            lv_tabview_set_active(tabview, (uint32_t)tab, LV_ANIM_OFF);
        }
        update_active();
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
