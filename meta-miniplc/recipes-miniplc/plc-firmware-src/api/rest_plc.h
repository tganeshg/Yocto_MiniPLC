#ifndef REST_PLC_H
#define REST_PLC_H

struct mg_context;
/* Everything under /api/plc, see rest_plc.c. */
void rest_plc_register(struct mg_context *ctx);
void rest_plc_stop(void);

#endif
