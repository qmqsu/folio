#pragma once

#include "folio_epub.h"

// Read the first, unencrypted MOBI rendition of a Palm database.
bool folio_mobi_metadata(const char* path, char* title, size_t title_cap, char* author, size_t author_cap);
uint8_t* folio_mobi_image(const char* path, const char* key, size_t* size);

bool folio_mobi_image_source(const char* path, const char* key, folio_image_source_t* source);

// The reader supplies a source fingerprint and a cache path. The resulting
// text, offsets and images use the same representation as reflowable EPUB.
bool folio_mobi_prepare(const char* path, folio_epub_t* result, char* error, size_t cap);
