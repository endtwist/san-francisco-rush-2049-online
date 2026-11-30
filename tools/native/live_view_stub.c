/* live_view_stub.c -- the globals harness/n64_live_view.c links against that the core tests (core_tests.sh) have no game unit for: the frame blocks
 * and vertex buffers, and the loader and code-image hooks (no resource is loaded in these tests). */
#include "native/layout.h"
#include "native/gfx3d.h"
#include "native/data_section.h"
#include "native/res.h"
FrameDl frame_dl[2];
FrameDlWide frame_dl_wide[2];
VtxRec vtx_buffer[2][GFX3D_VTX_COUNT];
void (*code_image_hook)(const GcResEntry *image, void *places, u32 size);
void (*res_offline_sink)(const void *dst, const void *src, u32 n);
void (*res_bank_hook)(const void *block, u32 n);
u32 (*n64_res_log_addr_of)(const void *p);
void (*res_typed_map_hook)(u32 origin, u32 size, void *host, u32 host_size, u32 elem_n64, u32 elem_host, const char *what);
void (*res_typed_unmap_hook)(const void *host);
