/* render2/web/r2_platform_web.c — render2's platform on the web (r2_platform.h): fetch and the browser's image decoder
 * (render2/web/r2_library.js) */
#include "../src/r2_platform.h"

#include <stdarg.h>
#include <stdio.h>

extern void r2js_fetch(const char *path, R2FetchDone done, void *user);
extern void r2js_image(const char *path, const uint8_t *bytes, size_t length, const char *mime, R2ImageCreate create, R2ImageDone done, void *user);
extern double r2js_now(void);

void r2_platform_log(const char *fmt, ...)
{
    char line[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    fprintf(stderr, "[render2] %s\n", line);
}

double r2_platform_time_ms(void) { return r2js_now(); }

void r2_platform_fetch(const char *path, R2FetchDone done, void *user) { r2js_fetch(path, done, user); }

void r2_platform_load_image(const char *path, R2ImageCreate create, R2ImageDone done, void *user)
{
    r2js_image(path, NULL, 0, NULL, create, done, user);
}

void r2_platform_decode_image(const uint8_t *bytes, size_t length, const char *mime, R2ImageCreate create, R2ImageDone done, void *user)
{
    r2js_image(NULL, bytes, length, mime, create, done, user);
}
