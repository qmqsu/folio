#pragma once
#include "folio_wr_notes.h"

// Internal bridge into the native WeRead cache. Hold storage throughout.
void* folio_wr_map_open(const char* path, uint64_t* revision);
void folio_wr_map_close(void* context);
bool folio_wr_map_anchor(void* context, folio_wr_note_t* row, bool local);
bool folio_wr_valid_text(const char* text, size_t capacity);
bool folio_wr_notes_continue(void);
uint64_t folio_wr_notes_room(const char* id);
