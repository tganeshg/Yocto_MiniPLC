/*
 * plc-compiler: check, build, test and simulate PLC projects. Started by
 * plc-firmware; has no access to I/O or to plc-runtime.
 *
 *   plc-compiler check       project on stdin, report on stdout
 *   plc-compiler test        check, then run the project's test cases
 *   plc-compiler build FILE  test, and write the program image if there are no errors
 *   plc-compiler sim         first line: project, reply: report; then commands
 *
 * Input: { "project": {...}, "tags": [...] }
 */
#define _GNU_SOURCE
#include "plc_compile.h"
#include "plc_sim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#define MAX_INPUT (2 * 1024 * 1024)

/* Whole input, or one line. Byte-wise on purpose: what follows the first line
 * belongs to the simulator. */
static char *read_input(bool one_line)
{
    size_t cap = 65536, n = 0;
    char *b = malloc(cap);
    while (b) {
        if (n + 2 >= cap) {
            if (cap >= MAX_INPUT) { free(b); return NULL; }
            char *nb = realloc(b, cap *= 2);
            if (!nb) { free(b); return NULL; }
            b = nb;
        }
        ssize_t k = read(0, b + n, one_line ? 1 : cap - n - 1);
        if (k <= 0) break;
        n += (size_t)k;
        if (one_line && b[n - 1] == '\n') break;
    }
    if (b) b[n] = '\0';
    return b;
}

static void out(struct json_object *o)
{
    printf("%s\n", json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
    fflush(stdout);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    bool sim = !strcmp(mode, "sim");
    if (strcmp(mode, "check") && strcmp(mode, "test") && !sim && !(argc == 3 && !strcmp(mode, "build"))) {
        fprintf(stderr, "usage: plc-compiler check | test | build FILE | sim\n");
        return 64;
    }
    /* A broken or hostile project must not take the device down. */
#ifndef __SANITIZE_ADDRESS__
    struct rlimit mem = { 96 << 20, 96 << 20 };
    setrlimit(RLIMIT_AS, &mem);
#endif
    struct rlimit cpu = { 30, 30 };
    if (!sim) setrlimit(RLIMIT_CPU, &cpu);
    if (nice(10) == -1) { /* not important */ }

    char *txt = read_input(sim);
    struct json_tokener *tok = json_tokener_new_ex(64);
    struct json_object *in = txt ? json_tokener_parse_ex(tok, txt, (int)strlen(txt) + 1) : NULL;
    json_tokener_free(tok);
    struct json_object *project = NULL, *tags = NULL;
    if (in && json_object_is_type(in, json_type_object)) {
        json_object_object_get_ex(in, "project", &project);
        json_object_object_get_ex(in, "tags", &tags);
    }
    plc_result_t r = plc_compile(project, tags);
    if (!strcmp(mode, "test") || !strcmp(mode, "build")) plc_run_tests(project, &r);
    if (!strcmp(mode, "build") && r.image) {
        FILE *f = fopen(argv[2], "wb");
        if (!f || fwrite(r.image, 1, r.image_len, f) != r.image_len || fflush(f) || fsync(fileno(f)) || fclose(f)) {
            fprintf(stderr, "cannot write %s\n", argv[2]);
            return 2;
        }
    }
    out(r.report);
    int rc = 0;
    if (sim && r.image) rc = plc_simulate(&r);
    plc_result_free(&r);
    if (in) json_object_put(in);
    free(txt);
    return rc;
}
