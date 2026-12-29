// Worker-only search state. No writing to the shelf index or automatic
// prefetch. A fresh login, shelf refresh, exit or local search discards it.
namespace {
constexpr size_t kStoreLimit = 120;
struct StoreSearch {
    char query[FOLIO_CATALOG_QUERY_CAP]{};
    unsigned scope = 0;
    size_t page = 0;
    SearchPage loaded;
};
static StoreSearch store;
static bool store_appending;
} // namespace
static void reset_store_search() {
    if (store.scope) {
        direct_book = false;
        selected = SIZE_MAX;
        active_book = {};
    }
    store = StoreSearch{};
    store_appending = false;
}
static void result_page(size_t page, const char* notice = nullptr) {
    if (!store.scope) {
        shelf_page(page, notice);
        return;
    }
    const auto& rows = store.loaded.rows;
    size_t last = rows.empty() ? 0 : (rows.size() - 1) / FOLIO_WR_PAGE_SIZE;
    store.page = std::min(page, last);
    auto items=std::make_unique<folio_weread_item_t[]>(FOLIO_WR_PAGE_SIZE);
    start_covers();
    size_t count = 0;
    for (size_t i = store.page * FOLIO_WR_PAGE_SIZE; i < rows.size() && count < FOLIO_WR_PAGE_SIZE; ++i) {
        const auto& row = rows[i];
        auto& item = items[count++];
        copy(item.title, row.book.title.c_str());
        queue_cover(row.book);
        std::string subtitle = row.sold_out ? "已下架 · " : "";
        if (row.publication == 1) subtitle += "出版 · ";
        if (row.publication == 2) subtitle += "网文 · ";
        subtitle += row.book.author.empty() ? "作者未知" : row.book.author;
        copy(item.subtitle, subtitle.c_str());
    }
    portENTER_CRITICAL(&status_mux);
    status.page = store.page;
    status.count = rows.size();
    status.item_count = count;
    status.search_scope = store.scope;
    status.search_more = store.loaded.more && rows.size() < kStoreLimit;
    status.can_read = false;
    status.local_path[0] = 0;
    status.cover_path[0] = 0;
    copy(status.query, store.query);
    copy(status.title, store.scope == 2 ? "出版书" : store.scope == 3 ? "网络小说" : "全站搜书");
    memcpy(status.items, items.get(), sizeof(status.items));
    portEXIT_CRITICAL(&status_mux);
    if (!notice && rows.empty()) notice = store.loaded.more ?
        "本批没有匹配书籍，可加载更多或切换到全站。" : "没有找到匹配书籍，请换个书名或作者。";
    if (!notice && rows.size() >= kStoreLimit && store.loaded.more)
        notice = "已显示前 120 本，可修改关键词缩小范围。";
    publish(FOLIO_WR_SHELF, notice ? notice : store.query);
}
static void retry_store() {
    if (!store.scope) { shelf_page(0); return; }
    retry_task = RetryTask::Search;
    if (!connected()) return;
    work(store_appending ? "正在加载更多书籍" : "正在搜索微信读书");
    SearchPage incoming;
    Error error;
    auto& loaded = store.loaded;
    if (!client.SearchBooks(store.query, store.scope, loaded.sid, loaded.max_idx, &incoming, &error)) {
        if (cancelled(nullptr)) return;
        if (store_appending && pause_reason(error) == AccessPause::None) {
            // Keep already displayed pages and the old cursor for an explicit retry.
            result_page(store.page, "加载失败，已保留结果。可再点「加载更多」。");
        } else fail(error);
        return;
    }
    if (cancelled(nullptr)) return;
    auto& rows = loaded.rows;
    size_t previous = rows.size();
    rows.reserve(std::min(kStoreLimit, previous + incoming.rows.size()));
    for (auto& next : incoming.rows) {
        if (rows.size() >= kStoreLimit) break;
        if (std::none_of(rows.begin(), rows.end(), [&](const SearchResult& row) {
                return row.book.id == next.book.id;
            })) rows.push_back(std::move(next));
    }
    loaded.sid = std::move(incoming.sid);
    loaded.max_idx = incoming.max_idx;
    loaded.more = incoming.more;
    if (store_appending && rows.size() == previous)
        result_page(store.page, loaded.more ? "本批没有新结果，可继续加载。" : "已到最后一批。");
    else result_page(previous / FOLIO_WR_PAGE_SIZE);
    store_appending = false;
    retry_task = RetryTask::Shelf;
}
static void search_store(const char* query, size_t scope) {
    if (!query || scope < 1 || scope > 3) { fail("请选择搜书范围。"); return; }
    while (*query == ' ') ++query;
    if (!*query) { search_shelf(""); return; }
    reset_store_search();
    store.scope = static_cast<unsigned>(scope);
    copy(store.query, query);
    size_t size = strlen(store.query);
    while (size && store.query[size-1] == ' ') store.query[--size] = 0;
    retry_store();
}
static void more_store() {
    if (!store.scope || !store.loaded.more || store.loaded.rows.size() >= kStoreLimit) {
        result_page(store.page);
        return;
    }
    store_appending = true;
    retry_store();
}
static void select_result(size_t index) {
    if (store.scope) {
        if (index >= store.loaded.rows.size()) { result_page(store.page); return; }
        const auto& row = store.loaded.rows[index];
        if (row.sold_out) { result_page(store.page, "这本书已下架，请选择其他书籍。"); return; }
        // Preserve the fetched book ID across TOC retry and sync preview.
        active_book = row.book;
        portENTER_CRITICAL(&status_mux);
        copy(status.book_author, row.book.author.c_str());
        copy(status.book_intro, row.intro.c_str());
        portEXIT_CRITICAL(&status_mux);
        direct_book = true;
    }
    choose_book(index);
}
