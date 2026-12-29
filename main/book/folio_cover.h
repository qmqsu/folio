#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "epdiy.h"

/* Draw an EPUB embedded cover, or a same-basename .jpg/.jpeg/.png sidecar.
 * Images retain their aspect ratio and are composited against white.
 * Returns false when absent, unsupported, corrupt, too large or out of memory.
 * Single UI task only. Positive/negative results are cached; source stat changes
 * invalidate a cache entry. Call clear after card reload/rescan and at shutdown. */
bool folio_cover_draw(const char* book_path, uint8_t* framebuffer, EpdRect rect);
typedef enum { FOLIO_COVER_UNCHECKED, FOLIO_COVER_ABSENT, FOLIO_COVER_DRAWN } folio_cover_result_t;
// Reuse entries validated since the latest library scan. No card access.
void folio_cover_begin_shelf(void);
folio_cover_result_t folio_cover_draw_cached(const char* path, uint8_t* framebuffer, EpdRect rect);
bool folio_cover_prepare(const char* path);
void folio_cover_clear_cache(void);
// Fully decodes a bounded PNG/JPEG file without changing the cover cache.
// Serialize with cover drawing (the transfer task holds the storage lock).
bool folio_cover_validate_file(const char* path);
// Read natural dimensions from a validated path, serialized with cover decoding.
// Only a fully decoded small PNG with zero alpha everywhere is transparent.
bool folio_cover_image_info(const char* path, unsigned* width, unsigned* height, bool* transparent);
// Draw a validated direct PNG/JPEG at display resolution, aspect-fit on white.
// UI task only; caller supplies a storage-validated path. No cover cache entry.
bool folio_cover_draw_image(const char* path, uint8_t* framebuffer, EpdRect rect);
bool folio_cover_draw_bytes(const uint8_t* bytes,size_t size,uint8_t* framebuffer,EpdRect rect);
bool folio_cover_draw_bytes_fit(const uint8_t* bytes,size_t size,uint8_t* framebuffer,EpdRect rect);
bool folio_cover_draw_image_fit(const char* path,uint8_t* framebuffer,EpdRect rect);
// Fit a local EPUB/MOBI picture without loading oversized members into RAM.
bool folio_cover_draw_illustration(const char* book, const char* key, uint8_t* framebuffer, EpdRect rect);
/* Compatibility only: original <=2 MiB/2 MP JPEG path, no expanded limits.
 * Returns an owned gray8 aspect-fit image; caller frees it with free().
 * This whole-file/stb path is NOT covered by the streaming wallpaper budget.
 * peak_bytes includes input, live decoder allocations and the result image.
 * cancelled, when supplied, is checked by the existing I/O/entropy/row hooks
 * and is reset before returning; ordinary covers never use this callback.
 * Serialize with all other cover and wallpaper operations. */
uint8_t* folio_cover_decode_legacy_jpeg_file(const char* path, unsigned max_w, unsigned max_h,
                                           unsigned* width, unsigned* height, size_t* peak_bytes,
                                           bool (*cancelled)(void*), void* cancel_context);

// Shared PNG backend. Hooks must remain valid through close on the same task.
struct _pngle_t;
typedef struct {
    void* (*allocate)(size_t count, size_t bytes);
    void (*release)(void* ptr);
    bool (*check_output)(size_t bytes);
    bool* inflate_done;
} folio_png_hooks_t;
typedef enum {
    FOLIO_PNG_STOP, FOLIO_PNG_MORE, FOLIO_PNG_BAD_STREAM, FOLIO_PNG_BAD_SIZE
} folio_png_drain_t;
struct _pngle_t* folio_png_open(const folio_png_hooks_t* hooks);
folio_png_drain_t folio_png_drain_step(struct _pngle_t* png);
void folio_png_close(struct _pngle_t* png);
