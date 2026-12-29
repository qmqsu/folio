#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Reuse the catalog's Unihan data rather than linking a second dictionary.
const char* folio_catalog_pinyin(uint32_t cp);

#define FOLIO_IME_CHOICES 6
typedef struct {
    char pending[7];
    uint16_t candidates[160];
    unsigned count, page;
    bool chinese, full;
} folio_ime_t;

void folio_ime_reset(folio_ime_t* ime, bool chinese);
void folio_ime_key(folio_ime_t* ime, char* text, size_t capacity, char key);
void folio_ime_pick(folio_ime_t* ime, char* text, size_t capacity, unsigned choice);
void folio_ime_turn(folio_ime_t* ime, int direction);
bool folio_ime_candidate(const folio_ime_t* ime, unsigned choice, char out[4]);
