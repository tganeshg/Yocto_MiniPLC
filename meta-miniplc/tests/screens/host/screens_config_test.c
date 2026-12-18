/* Screens file: parser, checks, write back, load and save (design 05 §5, §6, step 1). */
#include "check.h"
#include "screens_config.h"

#include <json-c/json.h>

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char err[256];
static scr_config_t cfg;
static const char *dir;

static const char *js(struct json_object *o) { return json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN); }

static int parse(const char *text)
{
    struct json_object *d = json_tokener_parse(text);
    int rc = scr_parse(d, &cfg, err, sizeof(err));
    if (d) json_object_put(d);
    return rc;
}

/* One page with one object. */
static int obj(const char *o)
{
    char doc[2048];
    snprintf(doc, sizeof(doc), "{\"pages\":[{\"name\":\"P\",\"objects\":[%s]}]}", o);
    return parse(doc);
}

#define OK(expr) do { int _r = (expr); CHECK(_r == 0, "%s -> %s", #expr, err); } while (0)
#define BAD(expr, needle) do { int _r = (expr); CHECK(_r != 0 && strstr(err, needle) && cfg.n_pages == 0 && !cfg.objects, \
    "%s -> rc %d, '%s' (want '%s')", #expr, _r, err, needle); } while (0)

#define XY "\"x\":10,\"y\":20,\"w\":100,\"h\":40"

/* Every type, with every field it may have. */
static const char *FULL =
    "{\"version\":1,\"pages\":["
    " {\"name\":\"Pump station 1\",\"objects\":["
    "  {\"type\":\"text\"," XY ",\"text\":\"Pump station 1\",\"size\":24,\"color\":\"#E6E8EE\"},"
    "  {\"type\":\"number\"," XY ",\"tag\":\"modbus1.level\",\"label\":\"Tank level\",\"unit\":\"m\",\"decimals\":2,\"size\":32,\"color\":\"#3b9eff\"},"
    "  {\"type\":\"text_value\"," XY ",\"tag\":\"meter1.id\",\"label\":\"Meter\"},"
    "  {\"type\":\"lamp\"," XY ",\"tag\":\"io.do1\",\"label\":\"Pump 1 running\",\"onColor\":\"#00ff00\",\"offColor\":\"#333333\",\"limit\":0.5},"
    "  {\"type\":\"bar\"," XY ",\"tag\":\"modbus1.level\",\"label\":\"Tank\",\"unit\":\"m\",\"decimals\":1,\"min\":0,\"max\":5,\"color\":\"#3b9eff\"},"
    "  {\"type\":\"gauge\"," XY ",\"tag\":\"meter1.p_imp\",\"label\":\"Power\",\"unit\":\"kW\",\"decimals\":1,\"min\":0,\"max\":100,"
    "     \"bands\":[{\"from\":0,\"to\":80,\"color\":\"#4caf50\"},{\"from\":80,\"to\":100,\"color\":\"#e53935\"}]},"
    "  {\"type\":\"trend\"," XY ",\"tags\":[\"modbus1.level\",\"modbus1.flow\"],\"label\":\"Levels\",\"min\":-1.5,\"max\":5,\"minutes\":5},"
    "  {\"type\":\"picture\"," XY ",\"picture\":\"pump-1_a\"},"
    "  {\"type\":\"button\"," XY ",\"tag\":\"plc.start_p2\",\"label\":\"Start pump 2\",\"action\":\"set\",\"value\":1,\"color\":\"#3b9eff\"},"
    "  {\"type\":\"input\"," XY ",\"tag\":\"plc.setpoint\",\"label\":\"Set point\",\"unit\":\"m\",\"decimals\":2,\"min\":0,\"max\":5,\"size\":24}"
    " ]},"
    " {\"name\":\"Empty page\"},"
    " {\"name\":\"Pumps\",\"objects\":["
    "  {\"type\":\"button\",\"x\":0,\"y\":0,\"w\":716,\"h\":400,\"tag\":\"plc.p1\",\"label\":\"Toggle\",\"action\":\"toggle\"}"
    " ]}"
    "]}";

static void test_empty(void)
{
    OK(parse("{}"));
    CHECK(cfg.n_pages == 0 && cfg.n_objects == 0 && !cfg.objects, "no pages");
    OK(parse("{\"version\":1,\"pages\":[]}"));
    OK(parse("{\"pages\":[{\"name\":\"A\",\"objects\":[]}]}"));
    CHECK(cfg.n_pages == 1 && cfg.pages[0].count == 0 && !cfg.objects, "page without objects");
    BAD(parse("[]"), "document");
    BAD(scr_parse(NULL, &cfg, err, sizeof(err)), "document");
    BAD(parse("{\"version\":2}"), "version: must be 1");
    BAD(parse("{\"version\":\"1\"}"), "version: must be a whole number");
    BAD(parse("{\"pages\":{}}"), "pages: must be a list");
    BAD(parse("{\"pages\":[1]}"), "pages[0]: must be an object");
    BAD(parse("{\"pages\":[{}]}"), "pages[0].name: is required");
    BAD(parse("{\"pages\":[{\"name\":\"\"}]}"), "pages[0].name: is required");
    BAD(parse("{\"pages\":[{\"name\":\"123456789012345678901234567890123\"}]}"), "at most 32 bytes");
    BAD(parse("{\"pages\":[{\"name\":\"A\",\"objects\":{}}]}"), "pages[0].objects: must be a list");
}

static void test_full(void)
{
    OK(parse(FULL));
    CHECK(cfg.n_pages == 3 && cfg.n_objects == 11, "3 pages, 11 objects (%u, %u)", cfg.n_pages, cfg.n_objects);
    uint32_t n;
    const scr_object_t *o = scr_page_objects(&cfg, 0, &n);
    CHECK(o && n == 10 && !strcmp(cfg.pages[0].name, "Pump station 1"), "page 0");
    CHECK(!scr_page_objects(&cfg, 1, &n) && n == 0, "empty page");
    o = scr_page_objects(&cfg, 2, &n);
    CHECK(o && n == 1 && o->type == SCR_BUTTON && o->action == SCR_ACT_TOGGLE && o->w == 716 && o->h == 400, "page 2");
    CHECK(!scr_page_objects(&cfg, 3, &n) && n == 0, "no page 3");

    o = cfg.objects;
    CHECK(o[0].type == SCR_TEXT && !strcmp(o[0].text, "Pump station 1") && o[0].size == 24 && o[0].has_color && o[0].color == 0xE6E8EE, "text");
    CHECK(o[1].type == SCR_NUMBER && o[1].n_tags == 1 && !strcmp(o[1].tags[0], "modbus1.level") && o[1].decimals == 2 &&
          !strcmp(o[1].unit, "m") && o[1].size == 32, "number");
    CHECK(o[2].type == SCR_TEXT_VALUE && o[2].decimals == -1 && o[2].size == SCR_DEFAULT_SIZE && !o[2].has_color, "text_value defaults");
    CHECK(o[3].on_color == 0x00ff00 && o[3].off_color == 0x333333 && o[3].has_limit && o[3].limit == 0.5, "lamp");
    CHECK(o[4].min == 0 && o[4].max == 5 && o[4].decimals == 1 && !strcmp(o[4].unit, "m"), "bar");
    CHECK(o[5].n_bands == 2 && o[5].bands[1].from == 80 && o[5].bands[1].color == 0xe53935, "gauge bands");
    CHECK(o[6].n_tags == 2 && !strcmp(o[6].tags[1], "modbus1.flow") && o[6].minutes == 5 && o[6].min == -1.5, "trend");
    CHECK(!strcmp(o[7].picture, "pump-1_a"), "picture");
    CHECK(o[8].action == SCR_ACT_SET && o[8].value == 1 && scr_writes(&o[8]) && scr_writes(&o[9]) && !scr_writes(&o[1]), "writes");
    CHECK(!strcmp(scr_type_name(SCR_TEXT_VALUE), "text_value") && !scr_type_name(SCR_TYPE_COUNT), "type names");

    /* Defaults */
    OK(obj("{\"type\":\"lamp\"," XY ",\"tag\":\"io.do1\"}"));
    CHECK(cfg.objects[0].on_color == SCR_DEFAULT_ON && cfg.objects[0].off_color == SCR_DEFAULT_OFF && !cfg.objects[0].has_limit, "lamp defaults");
    OK(obj("{\"type\":\"trend\"," XY ",\"tags\":[\"a.b\"],\"min\":0,\"max\":1}"));
    CHECK(cfg.objects[0].minutes == SCR_TREND_MINUTES, "trend minutes default");
}

/* to_json, parse again, to_json: the same text; keys that do not apply are dropped. */
static void test_round_trip(void)
{
    OK(parse(FULL));
    struct json_object *a = scr_to_json(&cfg);
    char *ta = strdup(js(a));
    OK(scr_parse(a, &cfg, err, sizeof(err)));
    struct json_object *b = scr_to_json(&cfg);
    CHECK(!strcmp(ta, js(b)), "round trip\n%s\n%s", ta, js(b));
    CHECK(strstr(ta, "\"min\":-1.5") && strstr(ta, "\"value\":1,") == NULL && strstr(ta, "\"value\":1}"), "numbers short: %s", ta);
    CHECK(strstr(ta, "\"color\":\"#e6e8ee\""), "colors lower case");
    json_object_put(a);
    json_object_put(b);
    free(ta);

    OK(obj("{\"type\":\"text\"," XY ",\"text\":\"T\",\"tag\":\"io.do1\",\"min\":0,\"extra\":true}"));
    a = scr_to_json(&cfg);
    const char *t = js(a);
    CHECK(!strstr(t, "tag") && !strstr(t, "min") && !strstr(t, "extra"), "only the keys of the type: %s", t);
    json_object_put(a);

    OK(obj("{\"type\":\"input\"," XY ",\"tag\":\"plc.sp\",\"min\":0.1,\"max\":0.3}"));
    a = scr_to_json(&cfg);
    t = js(a);
    CHECK(strstr(t, "\"min\":0.1,") && strstr(t, "\"max\":0.3") && !strstr(t, "decimals") && !strstr(t, "unit"), "0.1 stays 0.1: %s", t);
    json_object_put(a);
}

static void test_position(void)
{
    BAD(obj("1"), "pages[0].objects[0]: must be an object");
    BAD(obj("{\"type\":\"text\",\"y\":20,\"w\":100,\"h\":40,\"text\":\"T\"}"), "pages[0].objects[0].x: is required");
    BAD(obj("{\"type\":\"text\",\"x\":-1,\"y\":20,\"w\":100,\"h\":40,\"text\":\"T\"}"), ".x: must be 0 to 708");
    BAD(obj("{\"type\":\"text\",\"x\":1.5,\"y\":20,\"w\":100,\"h\":40,\"text\":\"T\"}"), ".x: must be a whole number");
    BAD(obj("{\"type\":\"text\",\"x\":0,\"y\":0,\"w\":7,\"h\":40,\"text\":\"T\"}"), ".w: must be 8 to 716");
    BAD(obj("{\"type\":\"text\",\"x\":0,\"y\":0,\"w\":100,\"h\":401,\"text\":\"T\"}"), ".h: must be 8 to 400");
    BAD(obj("{\"type\":\"text\",\"x\":700,\"y\":0,\"w\":17,\"h\":40,\"text\":\"T\"}"), "past the right edge");
    BAD(obj("{\"type\":\"text\",\"x\":0,\"y\":380,\"w\":100,\"h\":21,\"text\":\"T\"}"), "past the bottom edge");
    OK(obj("{\"type\":\"text\",\"x\":700,\"y\":392,\"w\":16,\"h\":8,\"text\":\"T\"}"));
}

static void test_fields(void)
{
    BAD(obj("{\"type\":\"slider\"," XY "}"), ".type: 'slider' is not an object type");
    BAD(obj("{" XY "}"), ".type: is required");
    BAD(obj("{\"type\":\"text\"," XY "}"), ".text: is required");
    BAD(obj("{\"type\":\"text\"," XY ",\"text\":\"\"}"), ".text: is required");
    BAD(obj("{\"type\":\"text\"," XY ",\"text\":\"a\\u0007b\"}"), "character that is not allowed");
    BAD(obj("{\"type\":\"text\"," XY ",\"text\":\"a\\u0085b\"}"), "character that is not allowed");
    OK(obj("{\"type\":\"text\"," XY ",\"text\":\"25 \\u00b0C, 3 m\\u00b3, \\u20ac\"}"));
    BAD(obj("{\"type\":\"text\"," XY ",\"text\":\"T\",\"size\":20}"), ".size: must be 14, 16, 24, 32 or 48");
    BAD(obj("{\"type\":\"text\"," XY ",\"text\":\"T\",\"color\":\"red\"}"), ".color: must be a color");
    BAD(obj("{\"type\":\"text\"," XY ",\"text\":\"T\",\"color\":\"#12345g\"}"), ".color: must be a color");
    BAD(obj("{\"type\":\"number\"," XY "}"), ".tag: is required");
    BAD(obj("{\"type\":\"number\"," XY ",\"tag\":\"Modbus1.Level\"}"), "is not a tag name");
    BAD(obj("{\"type\":\"number\"," XY ",\"tag\":\"modbus1..level\"}"), "is not a tag name");
    BAD(obj("{\"type\":\"number\"," XY ",\"tag\":\"io.do1\",\"decimals\":7}"), ".decimals: must be 0 to 6");
    BAD(obj("{\"type\":\"number\"," XY ",\"tag\":\"io.do1\",\"label\":\"1234567890123456789012345678901234567890123456789\"}"), "at most 48 bytes");
    BAD(obj("{\"type\":\"number\"," XY ",\"tag\":\"io.do1\",\"unit\":7}"), ".unit: must be text");
    BAD(obj("{\"type\":\"lamp\"," XY ",\"tag\":\"io.do1\",\"limit\":\"x\"}"), ".limit: must be a number");
    BAD(obj("{\"type\":\"bar\"," XY ",\"tag\":\"a.b\",\"max\":5}"), ".min: is required");
    BAD(obj("{\"type\":\"bar\"," XY ",\"tag\":\"a.b\",\"min\":5}"), ".max: is required");
    BAD(obj("{\"type\":\"bar\"," XY ",\"tag\":\"a.b\",\"min\":5,\"max\":5}"), ".max: must be more than min");
    BAD(obj("{\"type\":\"gauge\"," XY ",\"tag\":\"a.b\",\"min\":0,\"max\":10,\"bands\":[{\"from\":5,\"to\":11,\"color\":\"#ffffff\"}]}"),
        ".bands[0]: must lie between");
    BAD(obj("{\"type\":\"gauge\"," XY ",\"tag\":\"a.b\",\"min\":0,\"max\":10,\"bands\":[{\"from\":5,\"to\":5,\"color\":\"#ffffff\"}]}"),
        ".bands[0].to: must be more than from");
    BAD(obj("{\"type\":\"gauge\"," XY ",\"tag\":\"a.b\",\"min\":0,\"max\":10,\"bands\":[{\"from\":1,\"to\":2,\"color\":\"#fff\"}]}"),
        "pages[0].objects[0].bands[0].color: must be a color");
    BAD(obj("{\"type\":\"gauge\"," XY ",\"tag\":\"a.b\",\"min\":0,\"max\":10,\"bands\":[{\"to\":2,\"color\":\"#ffffff\"}]}"), ".bands[0].from: is required");
    BAD(obj("{\"type\":\"gauge\"," XY ",\"tag\":\"a.b\",\"min\":0,\"max\":10,\"bands\":[{},{},{},{},{}]}"), ".bands: at most 4");
    BAD(obj("{\"type\":\"trend\"," XY ",\"min\":0,\"max\":1}"), ".tags: is required");
    BAD(obj("{\"type\":\"trend\"," XY ",\"tags\":[],\"min\":0,\"max\":1}"), ".tags: 1 to 4 tags");
    BAD(obj("{\"type\":\"trend\"," XY ",\"tags\":[\"a.b\",\"a.c\",\"a.d\",\"a.e\",\"a.f\"],\"min\":0,\"max\":1}"), ".tags: 1 to 4 tags");
    BAD(obj("{\"type\":\"trend\"," XY ",\"tags\":[\"a.b\",\"A\"],\"min\":0,\"max\":1}"), ".tags[1]: 'A' is not a tag name");
    BAD(obj("{\"type\":\"trend\"," XY ",\"tags\":[\"a.b\"],\"min\":0,\"max\":1,\"minutes\":11}"), ".minutes: must be 1 to 10");
    BAD(obj("{\"type\":\"picture\"," XY "}"), ".picture: is required");
    BAD(obj("{\"type\":\"picture\"," XY ",\"picture\":\"Pump.png\"}"), ".picture: use a-z, 0-9, _ and -");
}

/* Design 05 §7: the display changes PLC variables only. */
static void test_writes(void)
{
    BAD(obj("{\"type\":\"button\"," XY ",\"tag\":\"io.do1\",\"label\":\"B\",\"action\":\"toggle\"}"),
        ".tag: the display may only change PLC variables (plc.*), not 'io.do1'");
    BAD(obj("{\"type\":\"input\"," XY ",\"tag\":\"modbus1.level\",\"min\":0,\"max\":1}"), "may only change PLC variables");
    BAD(obj("{\"type\":\"input\"," XY ",\"tag\":\"plcx.a\",\"min\":0,\"max\":1}"), "may only change PLC variables");
    BAD(obj("{\"type\":\"button\"," XY ",\"tag\":\"plc.a\",\"action\":\"toggle\"}"), ".label: is required");
    BAD(obj("{\"type\":\"button\"," XY ",\"tag\":\"plc.a\",\"label\":\"B\"}"), ".action: is required");
    BAD(obj("{\"type\":\"button\"," XY ",\"tag\":\"plc.a\",\"label\":\"B\",\"action\":\"hold\"}"), ".action: must be set or toggle");
    BAD(obj("{\"type\":\"button\"," XY ",\"tag\":\"plc.a\",\"label\":\"B\",\"action\":\"set\"}"), ".value: is required for action set");
    OK(obj("{\"type\":\"button\"," XY ",\"tag\":\"plc.a\",\"label\":\"B\",\"action\":\"set\",\"value\":-2.5}"));
    BAD(obj("{\"type\":\"input\"," XY ",\"tag\":\"plc.a\"}"), ".min: is required");
    OK(obj("{\"type\":\"number\"," XY ",\"tag\":\"io.do1\"}"));      /* showing any tag is fine */
}

static void test_limits(void)
{
    /* 128 pages of 64 objects: allowed. 129 pages, or 65 objects: refused. */
    size_t cap = 4 * 1024 * 1024;
    char *doc = malloc(cap), *p = doc;
    p += sprintf(p, "{\"pages\":[");
    for (int i = 0; i < SCR_MAX_PAGES; i++) {
        p += sprintf(p, "%s{\"name\":\"Page %d\",\"objects\":[", i ? "," : "", i + 1);
        for (int k = 0; k < SCR_MAX_OBJECTS; k++)
            p += sprintf(p, "%s{\"type\":\"number\",\"x\":%d,\"y\":%d,\"w\":80,\"h\":40,\"tag\":\"io.t%d\"}",
                         k ? "," : "", (k % 8) * 89, (k / 8) * 48, k);
        p += sprintf(p, "]}");
    }
    sprintf(p, "]}");
    OK(parse(doc));
    CHECK(cfg.n_pages == SCR_MAX_PAGES && cfg.n_objects == SCR_MAX_PAGES * SCR_MAX_OBJECTS, "full: %u pages, %u objects", cfg.n_pages, cfg.n_objects);
    uint32_t n;
    const scr_object_t *o = scr_page_objects(&cfg, 127, &n);
    CHECK(n == 64 && o == &cfg.objects[127 * 64] && !strcmp(o[63].tags[0], "io.t63"), "last page");

    /* save and load a full file */
    char path[256];
    snprintf(path, sizeof(path), "%s/full.json", dir);
    OK(scr_save(path, &cfg, err, sizeof(err)));
    struct stat st;
    CHECK(stat(path, &st) == 0 && st.st_size < SCR_MAX_FILE, "full file %ld bytes, under %d", (long)st.st_size, SCR_MAX_FILE);
    OK(scr_load(path, &cfg, err, sizeof(err)));
    CHECK(cfg.n_objects == SCR_MAX_PAGES * SCR_MAX_OBJECTS, "full file loads");

    sprintf(p, ",{\"name\":\"one more\"}]}");
    BAD(parse(doc), "pages: at most 128 pages");

    p = doc + sprintf(doc, "{\"pages\":[{\"name\":\"A\",\"objects\":[");
    for (int k = 0; k <= SCR_MAX_OBJECTS; k++) p += sprintf(p, "%s{\"type\":\"text\"," XY ",\"text\":\"T\"}", k ? "," : "");
    sprintf(p, "]}]}");
    BAD(parse(doc), "pages[0].objects: at most 64 objects");
    free(doc);

    /* An error on a later page leaves nothing behind. */
    BAD(parse("{\"pages\":[{\"name\":\"A\",\"objects\":[{\"type\":\"text\"," XY ",\"text\":\"T\"}]},"
              "{\"name\":\"B\",\"objects\":[{\"type\":\"text\"," XY ",\"text\":\"T\"},{\"type\":\"bar\"," XY ",\"tag\":\"a.b\",\"min\":1,\"max\":0}]}]}"),
        "pages[1].objects[1].max: must be more than min");
}

static void test_files(void)
{
    char path[256], tmp[300];
    snprintf(path, sizeof(path), "%s/screens.json", dir);
    snprintf(tmp, sizeof(tmp), "%s.new", path);

    OK(parse(FULL));                         /* a missing file: no pages, no error */
    OK(scr_load(path, &cfg, err, sizeof(err)));
    CHECK(cfg.n_pages == 0 && !cfg.objects, "missing file: no pages");

    OK(parse(FULL));
    mode_t old = umask(077);
    OK(scr_save(path, &cfg, err, sizeof(err)));
    umask(old);
    struct stat st;
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0644, "mode 0644 (%o)", st.st_mode & 0777);
    CHECK(access(tmp, F_OK) != 0, "no .new left");

    scr_config_t back;
    scr_init(&back);
    OK(scr_load(path, &back, err, sizeof(err)));
    struct json_object *a = scr_to_json(&cfg), *b = scr_to_json(&back);
    CHECK(back.n_pages == 3 && !strcmp(js(a), js(b)), "saved and loaded the same");
    json_object_put(a);
    json_object_put(b);
    scr_free(&back);

    FILE *f = fopen(path, "w");
    fputs("{\"pages\":[", f);
    fclose(f);
    BAD(scr_load(path, &cfg, err, sizeof(err)), "not valid JSON");
    f = fopen(path, "w");
    fputs("{\"pages\":[{\"name\":\"A\",\"objects\":[{\"type\":\"bar\"}]}]}", f);
    fclose(f);
    BAD(scr_load(path, &cfg, err, sizeof(err)), "screens.json: pages[0].objects[0].x: is required");

    char nodir[300];
    snprintf(nodir, sizeof(nodir), "%s/missing/screens.json", dir);
    OK(parse(FULL));
    CHECK(scr_save(nodir, &cfg, err, sizeof(err)) != 0 && strstr(err, "could not write"), "save into a missing directory: %s", err);
}

int main(int argc, char **argv)
{
    dir = argc > 1 ? argv[1] : "/tmp";
    scr_init(&cfg);
    test_empty();
    test_full();
    test_round_trip();
    test_position();
    test_fields();
    test_writes();
    test_limits();
    test_files();
    scr_free(&cfg);
    return DONE("screens_config");
}
