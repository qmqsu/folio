#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint32_t generation, position, percent;
    uint64_t book_revision;
    uint8_t owner[32]; // SHA-256 account identifier; never a login secret.
} folio_weread_bookmark_t;
// Caller holds the shared storage lock. path must be a canonical SD .wrb path;
// every sidecar parent and existing target is checked before I/O.
// Read the position from legacy slots when there is no current bookmark.
bool folio_weread_bookmark_load(const char* path, folio_weread_bookmark_t* record);
// Rejects corrupted existing slots, stale generations and owner replacement.
bool folio_weread_bookmark_save(const char* path, folio_weread_bookmark_t* record);
bool folio_weread_bookmark_bind(folio_weread_bookmark_t* record, const uint8_t owner[32]);
#ifdef __cplusplus
}
#endif
