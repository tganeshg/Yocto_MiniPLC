#ifndef REST_SCREENS_H
#define REST_SCREENS_H

struct mg_context;
/* Screens: user pages for the display (design 05 §4, §9). The checks are the HMI's
 * own (screens-common/screens_config.c), so what is saved here is what it draws.
 * The HMI sees a saved file by itself within a second; nothing is restarted.
 *   GET    /api/screens                    pages, "limits", "saved", "fileError" if the file is refused
 *   POST   /api/screens                    check, save (0644); 400 {"error": "pages[1].objects[2].max: ..."}
 *   GET    /api/screens/pictures           [ {name, width, height, bytes} ], usedBytes, limits
 *   GET    /api/screens/pictures/<name>    the file (application/octet-stream)
 *   POST   /api/screens/pictures/<name>    store a picture (body: the file, see screens_config.h)
 *   DELETE /api/screens/pictures/<name>    409 while a page uses it */
void rest_screens_register(struct mg_context *ctx);

#endif
