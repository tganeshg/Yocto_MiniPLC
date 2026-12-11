#ifndef REST_NET_H
#define REST_NET_H

struct mg_context;
/* GET /api/system/network: interfaces, addresses, default route, DNS (read only) */
void rest_net_register(struct mg_context *ctx);

#endif
