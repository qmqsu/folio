#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FOLIO_WR_NOTES_MAX 2048u
enum { FOLIO_WR_HIGHLIGHT = 1, FOLIO_WR_THOUGHT = 2 };
enum { FOLIO_WR_SYNCED, FOLIO_WR_PENDING, FOLIO_WR_UNCERTAIN, FOLIO_WR_CONFLICT };
enum { FOLIO_WR_NONE, FOLIO_WR_CREATE, FOLIO_WR_EDIT, FOLIO_WR_DELETE };

typedef struct {
    uint64_t key, revision, version, updated;
    uint32_t local_start, local_end; // Absolute UTF-8 offsets, end exclusive.
    char id[96], book_id[64], chapter_uid[64], range[48], quote[512], content[1024];
    uint8_t kind, state, op;
    uint8_t mapped, is_private;
    uint8_t owner[32]; // Account digest. Never a session credential.
    uint8_t reserved[3];
    uint64_t base_hash, source_hash;
    uint32_t source_size, source_kind;
} folio_wr_note_t;

// Each call locks storage internally. Use heap-backed rows on the device.
// list is zero-based, includes pending deletes, and yields min(cap,total-offset)
// rows for offset < total. A stale cached position is never marked mapped.
bool folio_wr_notes_list(const char* path, const uint8_t owner[32], size_t offset,
    folio_wr_note_t* out, size_t cap, size_t* total);
// Zero row first. Set kind and local_start/end, plus content for thoughts.
// Optional revision/quote must match if supplied. New thoughts are private.
bool folio_wr_notes_create(const char* path, const uint8_t owner[32], folio_wr_note_t* row);
// Pass a returned row with only content changed. Stale versions are refused.
bool folio_wr_notes_edit(const char* path, const uint8_t owner[32], folio_wr_note_t* row);
bool folio_wr_notes_delete(const char* path, const uint8_t owner[32], const folio_wr_note_t* row);
// Explicit local discard only. Allows CONFLICT or pending edit/delete.
// The next pull restores the current server record, if it still exists.
// An uncertain operation remains blocked until reconciled.
bool folio_wr_notes_discard_change(const char* path, const uint8_t owner[32],
    const folio_wr_note_t* row);
// Merge a page of personal records by (kind,id), never infer deletions from
// an absent page. Set book_id, chapter_uid, range ("start-end" UTF-16), quote,
// content, is_private and updated when available. op=DELETE means tombstone.
bool folio_wr_notes_merge(const char* path, const uint8_t owner[32],
    const folio_wr_note_t* page, size_t count);
// Only for a complete, successful, unfiltered enumeration of exactly one kind.
// A partial response or failed continuation must use merge, never snapshot.
bool folio_wr_notes_snapshot(const char* path, const uint8_t owner[32], uint8_t kind,
    const folio_wr_note_t* rows, size_t count);
typedef struct {
    uint64_t key;
    uint32_t start, end;
    uint8_t kind;
} folio_wr_span_t;
// Pass the revision of the open reader. A zero revision verifies on disk.
// On truncation total exceeds cap. Pending deletes never produce spans.
bool folio_wr_notes_spans(const char* path, const uint8_t owner[32], uint64_t revision,
    folio_wr_span_t* out, size_t cap, size_t* total);
bool folio_wr_notes_get(const char* path, const uint8_t owner[32], uint64_t key,
    folio_wr_note_t* row);
// Begin persists UNCERTAIN before sending. Never automatically repeat a POST.
bool folio_wr_notes_begin(const char* path, const uint8_t owner[32], folio_wr_note_t* row);
// Persist a new server id before requesting readback. This does not confirm
// the create. Only a matching remote record in merge/snapshot can confirm it.
bool folio_wr_notes_receipt(const char* path, const uint8_t owner[32], folio_wr_note_t* row,
    const char* remote_id);
// Finish a verified deletion or a definitive rejection without side effects.
// Successful creates and edits must instead merge their verified readback.
bool folio_wr_notes_finish(const char* path, const uint8_t owner[32], folio_wr_note_t* row,
    bool success, const char* remote_id);

#ifdef __cplusplus
}
#endif
