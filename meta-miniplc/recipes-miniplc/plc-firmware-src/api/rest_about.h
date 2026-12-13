#ifndef REST_ABOUT_H
#define REST_ABOUT_H

#include <stddef.h>

struct mg_context;
/* GET /api/system/about: what the About screens show (read only) */
void rest_about_register(struct mg_context *ctx);

/* The product version ("1.2.0"), "unknown" if neither the release file nor a part says. */
const char *rest_about_version(char *buf, size_t n);

#endif
