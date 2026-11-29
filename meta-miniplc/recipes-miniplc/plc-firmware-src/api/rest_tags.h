#ifndef REST_TAGS_H
#define REST_TAGS_H

struct mg_context;
/* GET /api/tags, GET /api/tags/values, GET+POST /api/config/tags */
void rest_tags_register(struct mg_context *ctx);

#endif
