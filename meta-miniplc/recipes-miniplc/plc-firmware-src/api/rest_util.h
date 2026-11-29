/* Helpers shared by the REST handler files. */
#ifndef REST_UTIL_H
#define REST_UTIL_H

struct mg_connection;
struct json_object;

/* 204 reply to a CORS preflight; returns 204 if it was one, else 0. */
int  rest_options(struct mg_connection *conn);
/* Sends and releases obj. */
void rest_reply_json(struct mg_connection *conn, int code, struct json_object *obj);
void rest_reply_error(struct mg_connection *conn, int code, const char *msg);
void rest_reply_empty(struct mg_connection *conn, int code);
/* Request body as a JSON object, or NULL after replying 400. */
struct json_object *rest_read_json(struct mg_connection *conn, long long max);

#endif
