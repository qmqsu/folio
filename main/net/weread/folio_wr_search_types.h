#pragma once

#include "folio_weread_client.h"

namespace folio::weread {
// UI scopes are local filters on the mixed public Web results. They are
// independent of the enumeration used by other WeRead products.
struct SearchResult {
    Book book;
    uint8_t publication = 0; // Web bookInfo.ispub: 1 published, 2 serial.
    bool sold_out = false;
    std::string intro;
};
struct SearchPage {
    std::vector<SearchResult> rows;
    std::string sid;
    uint32_t max_idx = 0;
    bool more = false;
};
} // namespace folio::weread
