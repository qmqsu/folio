// Included inside folio::weread. Public web catalog, same-origin GET only.
// The cursor belongs to the unfiltered server page, including skipped rows.
namespace {
static std::string search_escape(const std::string& text) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string encoded;
    for (unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            encoded += static_cast<char>(c);
        } else {
            encoded += '%';
            encoded += hex[c >> 4];
            encoded += hex[c & 15];
        }
    }
    return encoded;
}
static bool search_text_valid(const std::string& s) {
    // Reject malformed UTF-8, overlong forms, surrogate code points and C0.
    size_t pos = 0;
    while (pos < s.size()) {
        unsigned char c = s[pos++];
        if (c < 32 || c == 127) return false;
        if (c < 0x80) continue;
        if (c < 0xc2 || c > 0xf4) return false;
        unsigned n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        if (n > s.size() - pos) return false;
        unsigned char lead = s[pos];
        if ((c == 0xe0 && lead < 0xa0) || (c == 0xed && lead > 0x9f) ||
            (c == 0xf0 && lead < 0x90) || (c == 0xf4 && lead > 0x8f)) return false;
        while (n--) if ((static_cast<unsigned char>(s[pos++]) & 0xc0) != 0x80) return false;
    }
    return true;
}
} // namespace
bool Client::SearchBooks(const std::string& query, unsigned scope, const std::string& sid,
                         uint32_t max_idx, SearchPage* out, Error* e) noexcept { try {
    clear(e);
    if (!out || !scope || scope > 3 || query.size() > 127 || query.find_first_not_of(' ') == std::string::npos ||
        !search_text_valid(query) || (sid.empty() != (max_idx == 0)) || (!sid.empty() && !safe_token(sid, 129)))
        return fail(e, ErrorCode::InvalidArgument, "请输入有效的书名或作者");
    if (!LoggedIn()) return fail(e, ErrorCode::NotLoggedIn, "请先扫码登录微信读书");
    std::string path = "/web/search/global?keyword=" + search_escape(query);
    if (max_idx) path += "&sid=" + search_escape(sid) + "&maxIdx=" + std::to_string(max_idx);
    auto r = Request("GET", path, {}, kHost, e);
    if (!response_ok(r, e)) return false;
    if (r.body.size() > 192 * 1024) return fail(e, ErrorCode::Limit, "搜索结果过大，请缩小范围");
    auto root = parse(r.body);
    if (!cJSON_IsObject(root.get())) return fail(e, ErrorCode::Malformed, "未能识别搜索结果");
    if (!server_ok(root.get(), e)) return false;
    cJSON* list = field(root.get(), "books");
    const auto more = ack_flag(field(root.get(), "hasMore"));
    if (!cJSON_IsArray(list) || more == AckFlag::Invalid)
        return fail(e, ErrorCode::Malformed, "搜索结果格式异常");
    if (cJSON_GetArraySize(list) > 60) return fail(e, ErrorCode::Limit, "单次搜索结果过多");
    SearchPage result;
    result.more = more == AckFlag::Yes;
    result.sid = string(root.get(), "sid", 128);
    result.max_idx = max_idx;
    cJSON* row;
    unsigned valid = 0;
    cJSON_ArrayForEach(row, list) {
        if (cancelled_()) return fail(e, ErrorCode::Cancelled, "搜索已取消");
        uint32_t idx;
        if (number(field(row, "searchIdx"), &idx)) result.max_idx = std::max(idx, result.max_idx);
        cJSON* info = field(row, "bookInfo");
        if (!cJSON_IsObject(info)) continue;
        SearchResult item;
        Book& book = item.book;
        book.id = string(info, "bookId", 63);
        book.title = string(info, "title", 512);
        book.author = string(info, "author", 512);
        if (!safe_id(book.id) || book.title.empty() || !search_text_valid(book.title) ||
            !search_text_valid(book.author)) continue;
        ++valid;
        uint32_t kind = 0;
        if (number(field(info, "ispub"), &kind) && kind <= 2) item.publication = static_cast<uint8_t>(kind);
        if (scope != 1 && item.publication != scope - 1) continue;
        item.sold_out = ack_flag(field(info, "soldout")) == AckFlag::Yes;
        // Keep only a bounded, displayable preview of the server's description.
        if (const char* intro = cJSON_GetStringValue(field(info, "intro"))) {
            size_t n = strnlen(intro, 381);
            if (n == 381) {
                n = 380;
                while (n && (static_cast<unsigned char>(intro[n]) & 0xc0) == 0x80) --n;
            }
            item.intro.assign(intro, n);
            for (char& c : item.intro) if (c == '\n' || c == '\t' || c == '\r') c = ' ';
            if (!search_text_valid(item.intro)) item.intro.clear();
            else if (intro[n]) item.intro += "...";
        }
        book.cover = cover_hint(info, 512);
        result.rows.push_back(std::move(item));
    }
    if (!valid && cJSON_GetArraySize(list)) return fail(e, ErrorCode::Malformed, "未识别到有效书目");
    if (result.more && (result.max_idx <= max_idx || !safe_token(result.sid, 129)))
        return fail(e, ErrorCode::Malformed, "未取得有效的下一页，请重新搜索");
    *out = std::move(result);
    return true;
} WR_CATCH_BOOL(e) }
