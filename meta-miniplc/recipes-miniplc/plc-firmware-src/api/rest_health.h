#ifndef REST_HEALTH_H
#define REST_HEALTH_H

struct mg_context;
/* GET /api/system/health: CPU load and memory use (read only) */
void rest_health_register(struct mg_context *ctx);

#endif
