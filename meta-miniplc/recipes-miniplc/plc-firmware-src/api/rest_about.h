#ifndef REST_ABOUT_H
#define REST_ABOUT_H

#include <stddef.h>

struct mg_context;
/* GET /api/system/about (customers), /api/system/diagnostics (service),
 * /api/system/licenses (open-source list and texts); all read only */
void rest_about_register(struct mg_context *ctx);

/* The product version ("1.2.0"), "unknown" if neither the release file nor a part says. */
const char *rest_about_version(char *buf, size_t n);

#endif
