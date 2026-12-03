/* render2/src/r2_platform.h — what render2 asks of its host platform: files and image decoding, both asynchronous.
 * The web's implementation (render2/web/r2_platform_web.c + r2_library.js) fetches over HTTP and decodes images with the browser
 * (createImageBitmap, copyExternalImageToTexture); a native host reads files and decodes with stb_image. */
#ifndef R2_PLATFORM_H
#define R2_PLATFORM_H

#include <stddef.h>
#include <stdint.h>
#include <webgpu/webgpu.h>

void r2_platform_log(const char *fmt, ...);
double r2_platform_time_ms(void);

/* a file's bytes (malloc'd: the callback owns them), or NULL on failure */
typedef void (*R2FetchDone)(void *user, uint8_t *bytes, size_t length);
void r2_platform_fetch(const char *path, R2FetchDone done, void *user);

/* an image decoded straight into a texture: once its size is known the platform asks for the texture (create: an RGBA8 2D texture
 * with COPY_DST and RENDER_ATTACHMENT usage, or NULL to drop the image), copies the image into its level 0, then calls done */
typedef WGPUTexture (*R2ImageCreate)(void *user, int width, int height);
typedef void (*R2ImageDone)(void *user, int ok);
void r2_platform_load_image(const char *path, R2ImageCreate create, R2ImageDone done, void *user);
void r2_platform_decode_image(const uint8_t *bytes, size_t length, const char *mime, R2ImageCreate create, R2ImageDone done, void *user);

#endif
