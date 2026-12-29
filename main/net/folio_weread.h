#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FOLIO_WR_PAGE_SIZE 6
typedef enum {
    FOLIO_WR_OFF, FOLIO_WR_CONNECTING, FOLIO_WR_LOGIN, FOLIO_WR_OTP,
    FOLIO_WR_SHELF, FOLIO_WR_BOOK, FOLIO_WR_WORK, FOLIO_WR_SYNC,
    FOLIO_WR_ERROR, FOLIO_WR_DOWNLOAD_ERROR, FOLIO_WR_PAUSED
} folio_weread_state_t;
typedef struct {
    char title[128], subtitle[128];
    bool cached;
    char cover_path[192]; // Local, validated JPG/PNG only. Empty while unavailable.
} folio_weread_item_t;
typedef enum {FOLIO_WR_NOTICE_POSITION, FOLIO_WR_NOTICE_TIME, FOLIO_WR_NOTICE_NOTES} folio_wr_notice_t;
typedef struct {
    uint32_t revision;
    folio_weread_state_t state;
    bool running, busy, logged_in, can_read, sync_local, sync_cloud;
    bool login_required;
    bool time_available, time_enabled, time_ready, cloud_time_available;
    bool time_locked, time_recheck; // Session write lock; only a progress GET may clear it.
    folio_wr_notice_t sync_notice;
    uint32_t pending_seconds, uncertain_seconds, cloud_total_seconds;
    uint32_t completed, total;
    /* Whole-book cache state for the book page: present chapters and whether a
     * download was interrupted before every chapter was stored. */
    uint32_t downloaded;
    bool partial;
    unsigned search_scope;
    bool search_more;
    size_t page, count, item_count;
    char query[128];
    char book_author[128], book_intro[384];
    char title[128], message[192], qr_url[256], local_path[256];
    char cover_path[192];
    char local_position[128], cloud_position[128];
    folio_weread_item_t items[FOLIO_WR_PAGE_SIZE];
} folio_weread_status_t;
typedef enum {
    FOLIO_WR_REFRESH, FOLIO_WR_NEW_QR, FOLIO_WR_SUBMIT_OTP,
    FOLIO_WR_SELECT_BOOK, FOLIO_WR_PAGE, FOLIO_WR_DOWNLOAD_CHAPTER,
    FOLIO_WR_DOWNLOAD_ALL, FOLIO_WR_CHECK_SYNC, FOLIO_WR_USE_CLOUD,
    FOLIO_WR_UPLOAD_POSITION,
    FOLIO_WR_LOGOUT, FOLIO_WR_CANCEL,
    FOLIO_WR_RETRY_DOWNLOAD, FOLIO_WR_RETURN_TOC, FOLIO_WR_RELOGIN,
    FOLIO_WR_RETRY, FOLIO_WR_RETURN_SHELF, FOLIO_WR_SEARCH, FOLIO_WR_RESUME,
    FOLIO_WR_ENABLE_TIME, FOLIO_WR_DISABLE_TIME, FOLIO_WR_UPLOAD_TIME,
    FOLIO_WR_SEARCH_MORE, FOLIO_WR_PULL_NOTES, FOLIO_WR_PUSH_NOTE,
    FOLIO_WR_REPAIR_IMAGES
} folio_weread_action_t;

// UI-thread lifecycle. Async worker owns the protocol client and SD mutations.
// stop cancels cooperatively; false means the worker still owns I/O. Never
// unmount/format SD, start transfer, or shut down before stop returns true.
bool folio_weread_start(char* error, size_t capacity);
// Start from a downloaded WeRead EPUB after saving/closing the local reader.
bool folio_weread_start_sync(const char* path, char* error, size_t capacity);
bool folio_weread_stop(void);
// True while the worker owns the network or the SD card. Callers that do heavy
// card work (library rescan, cache migration) must skip it: the worker already
// holds the storage lock for its own export.
bool folio_weread_busy(void);
// Offline reader only. No network is started.
bool folio_weread_note_owner(uint8_t owner[32]);
void folio_weread_get_status(folio_weread_status_t* status);
// UPLOAD_TIME index: zero for one chunk, otherwise the confirmed batch in seconds.
bool folio_weread_command(folio_weread_action_t action, size_t index, const char* value);
// Called only with the worker stopped, after successfully saving/closing reader.
void folio_weread_record(const char* path, uint32_t byte_position, uint32_t percent);
// Feed only the positive delta measured by folio_activity while the reader is active.
void folio_weread_record_time(const char* path, uint64_t active_seconds);
bool folio_weread_flush(void);
// Called by the UI after all workers stop and their volume has been lost.
void folio_weread_forget_card(void);
bool folio_weread_io_cancelled(void);
// A confirmed cloud-to-local action requests an ordinary local reader seek.
bool folio_weread_take_open(char* path, size_t capacity, uint32_t* position);
bool folio_weread_local_position(const char* path, uint32_t* position);

#ifdef __cplusplus
}
#endif
