#pragma once

#include <stdint.h>

extern const uint16_t folio_gbk_hanzi[];
extern const uint16_t folio_gbk_symbols[];
extern const uint16_t folio_gbk_base[];
extern const uint8_t folio_gbk_delta[];
extern const uint16_t folio_gbk_literal[];

// Validated lead 0x81..0xfe, trail 0x40..0xfe excluding 0x7f. Zero means unassigned.
static inline uint16_t folio_gbk_lookup(unsigned lead, unsigned trail) {
    // Keep the common GB2312 rows directly indexed.
    if (lead >= 0xa1 && trail >= 0xa1) {
        if (lead - 0xb0u < 72) return folio_gbk_hanzi[(lead - 0xb0) * 94 + trail - 0xa1];
        if (lead <= 0xa9) return folio_gbk_symbols[(lead - 0xa1) * 94 + trail - 0xa1];
        return 0;
    }

    // Extension rows use all 190 columns through 0xa0, then the first 96.
    unsigned column = trail - 0x40 - (trail > 0x7f);
    unsigned index = lead < 0xa1 ? (lead - 0x81) * 190 + column
                                 : 32 * 190 + (lead - 0xa1) * 96 + column;
    unsigned base = folio_gbk_base[index >> 4];
    unsigned slot = index & 15;
    // A small base points to a literal block, including the shared empty block.
    if (base < 0x4000) return folio_gbk_literal[base + slot];
    unsigned packed = folio_gbk_delta[index >> 1];
    unsigned delta = (packed >> ((index & 1) * 4)) & 15;
    return (uint16_t)(base + 2 * slot + delta);
}
