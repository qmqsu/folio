#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
// One confirmed action may cover five minutes, but each write has its own receipt.
enum { FOLIO_WR_TIME_CHUNK = 30, FOLIO_WR_TIME_BATCH = 300 };
static inline uint32_t folio_weread_duration_chunk(uint64_t pending) {
    return pending > FOLIO_WR_TIME_CHUNK ? (uint32_t)FOLIO_WR_TIME_CHUNK : (uint32_t)pending;
}
static inline uint32_t folio_weread_duration_batch(uint64_t pending) {
    return pending > FOLIO_WR_TIME_BATCH ? (uint32_t)FOLIO_WR_TIME_BATCH : (uint32_t)pending;
}
typedef struct {
    uint32_t generation;
    uint64_t pending, confirmed, uncertain;
    uint32_t inflight;
    uint8_t owner[32]; // SHA-256 account identifier; never a login secret.
    bool enabled;
} folio_weread_duration_t;
// Caller holds the shared storage lock. Only canonical WeRead identities are valid.
// Never read legacy time.* files. Only fresh, explicitly enabled activity counts.
// Missing pair is empty; corrupt pair fails closed. Inflight is quarantined as
// uncertain after a restart and can never become an automatic retry.
bool folio_weread_duration_load(const char* path, folio_weread_duration_t* record);
// Rejects corrupted existing slots, stale generations and owner replacement.
bool folio_weread_duration_save(const char* path, folio_weread_duration_t* record);
bool folio_weread_duration_bind(folio_weread_duration_t* record, const uint8_t owner[32]);
void folio_weread_duration_add(folio_weread_duration_t* record, uint64_t seconds);
// Persist before sending. A failed save means no request may be sent.
bool folio_weread_duration_begin(const char* path, folio_weread_duration_t* record);
typedef enum { FOLIO_WR_TIME_ACCEPTED, FOLIO_WR_TIME_REJECTED, FOLIO_WR_TIME_UNKNOWN } folio_wr_time_result_t;
bool folio_weread_duration_finish(const char* path, folio_weread_duration_t* record,
                              folio_wr_time_result_t result);
// RAM only. Losing this receipt leaves the durable uncertain amount quarantined.
typedef struct {
    int64_t started_us;
    uint64_t confirmed, uncertain;
    uint32_t generation, baseline, seconds;
    uint8_t owner[32];
    bool eligible;
} folio_wr_time_receipt_t;
void folio_weread_duration_hold(folio_wr_time_receipt_t* receipt, const folio_weread_duration_t* record,
                               int64_t started_us, uint32_t baseline, uint32_t seconds,
                               bool acknowledged, bool unchanged);
bool folio_weread_duration_can_check(const folio_wr_time_receipt_t* receipt, int64_t now_us);
// Caller checks the original cloud position and counter source on every new GET.
// Returns the credited seconds only after the ledger update is durable.
uint32_t folio_weread_duration_reconcile(const char* path, const char* book_id, folio_weread_duration_t* record,
                                        folio_wr_time_receipt_t* receipt, int64_t now_us,
                                        bool same_context, uint32_t total);
#ifdef __cplusplus
}
#endif
