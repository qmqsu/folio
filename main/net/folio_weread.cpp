#include "folio_weread.h"
#include "folio_weread_bookmark.h"
#include "folio_weread_duration.h"
#include "../book/folio_weread_paths.h"
#include "weread/folio_weread_client.h"
#include "weread/folio_wr_search_types.h"
#include "weread/folio_weread_crypto.h"
#include "weread/folio_weread_session.h"
extern "C" {
#include "folio_network.h"
#include "folio_storage.h"
#include "folio_catalog.h"
#include "folio_weread_cache.h"
#include "folio_zip.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "psa/crypto.h"
#ifdef ESP_PLATFORM
#include "../book/folio_cover.h"
#else
bool folio_cover_validate_file(const char* path);
#endif
}
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <new>
#include <string>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#ifdef ESP_PLATFORM
#include <esp_log.h>
#include "esp_heap_caps.h"
#endif
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace folio::weread;
/* Account-bound navigation metadata. These caches are hints only; readable
 * content retains its independent checksums and is verified when opened. */
#define SHELF_MAGIC 0x31464c53u
#define SHELF_FILE FOLIO_SD_ROOT "/.folio/weread/shelf.bin"

struct StorageLock {
    bool held=folio_storage_lock(2000);
    ~StorageLock(){if(held)folio_storage_unlock();}
};
typedef struct { uint32_t magic, version, count, checksum; uint8_t owner[32]; } shelf_header_t;
typedef struct { char id[64], title[160], author[96], cover[192]; } shelf_entry_t;
static_assert(sizeof(shelf_entry_t)==512,"shelf entry must stay compact");
template<size_t N> void copy(char (&out)[N],const char* input);
static bool owner_digest(uint8_t out[32]);
static uint32_t shelf_checksum(uint32_t value,const void* bytes,size_t n) {
    const uint8_t* p=static_cast<const uint8_t*>(bytes);
    while(n--)value=(value^*p++)*16777619u;
    return value;
}
using File = std::unique_ptr<FILE, decltype(&fclose)>;
static File open_file(const char* path, const char* mode) { return File(fopen(path, mode), fclose); }

// picolibc defaults to tiny file buffers. The caller owns this optional
// buffer until after fclose, including all exception/early-return paths.
static void buffer_shelf(FILE* file, std::unique_ptr<char[]>& buffer) {
    buffer.reset(new(std::nothrow) char[8192]);
    if (buffer) (void)setvbuf(file, buffer.get(), _IOFBF, 8192);
}

// Offsets are in file order. Only the two small integer indexes stay resident.
struct ShelfIndex {
    std::vector<uint32_t> offsets;
    std::vector<uint16_t> order;
    bool legacy = false;
};
static ShelfIndex shelf;
static Book active_book;
static bool direct_book;
static std::vector<uint16_t> matches;
static char shelf_query[FOLIO_CATALOG_QUERY_CAP];
static size_t unfiltered_shelf_page;

static bool read_record(FILE* file, bool legacy, Book* book, uint32_t* sum) {
    auto read = [&](void* data, size_t n) {
        if (fread(data, 1, n, file) != n) return false;
        if (sum) *sum = shelf_checksum(*sum, data, n);
        return true;
    };
    if (legacy) {
        shelf_entry_t entry;
        if (!read(&entry, sizeof(entry)) || !entry.id[0] || !memchr(entry.id, 0, sizeof(entry.id)) ||
            !memchr(entry.title, 0, sizeof(entry.title)) || !memchr(entry.author, 0, sizeof(entry.author)) ||
            !memchr(entry.cover, 0, sizeof(entry.cover))) return false;
        book->id = entry.id; book->title = entry.title; book->author = entry.author; book->cover = entry.cover;
        return true;
    }
    uint16_t sizes[4];
    if (!read(sizes, sizeof(sizes)) || !sizes[0] || sizes[0] > 63 ||
        sizes[1] > 512 || sizes[2] > 512 || sizes[3] > 2054) return false;
    std::string* fields[] = {&book->id, &book->title, &book->author, &book->cover};
    for (unsigned i = 0; i < 4; ++i) {
        fields[i]->resize(sizes[i]);
        if (!read(fields[i]->data(), sizes[i]) || fields[i]->find('\0') != std::string::npos) return false;
    }
    return true;
}
static bool shelf_load(ShelfIndex* out) {
    StorageLock lock;
    uint8_t owner[32];
    if (!lock.held || !owner_digest(owner)) return false;
    unlink(SHELF_FILE ".tmp");
    if (access(SHELF_FILE, F_OK) != 0 && errno == ENOENT)
        rename(SHELF_FILE ".bak", SHELF_FILE);
    std::unique_ptr<char[]> buffer;
    File f = open_file(SHELF_FILE, "rb");
    if (f) buffer_shelf(f.get(), buffer);
    shelf_header_t h{};
    if (!f || fread(&h, sizeof(h), 1, f.get()) != 1 || h.magic != SHELF_MAGIC ||
        (h.version != 2 && h.version != 3) || h.count > kMaxShelfBooks || memcmp(h.owner, owner, 32)) return false;
    uint32_t expected = h.checksum;
    h.checksum = 0;
    ShelfIndex next;
    next.legacy = h.version == 2;
    uint32_t sum = next.legacy ? shelf_checksum(2166136261u, &h, sizeof(h)) : 2166136261u;
    next.offsets.reserve(h.count);
    next.order.resize(h.count);
    Book row;
    for (uint32_t i = 0; i < h.count; ++i) {
        if (folio_weread_io_cancelled()) return false;
        long offset = ftell(f.get());
        if (offset < 0 || !read_record(f.get(), next.legacy, &row, &sum)) return false;
        next.offsets.push_back(offset);
        next.order[i] = i;
    }
    if (!next.legacy) {
        size_t bytes = next.order.size() * sizeof(uint16_t);
        if (bytes && fread(next.order.data(), 1, bytes, f.get()) != bytes) return false;
        sum = shelf_checksum(sum, next.order.data(), bytes);
        sum = shelf_checksum(sum, &h, sizeof(h));
        std::vector<bool> seen(h.count);
        for (uint16_t slot : next.order) {
            if (slot >= h.count || seen[slot]) return false;
            seen[slot] = true;
        }
    }
    if (sum != expected || fgetc(f.get()) != EOF || ferror(f.get())) return false;
    *out = std::move(next);
    return true;
}

class ShelfWriter final : public ShelfSink {
    std::unique_ptr<char[]> buffer;
    File file{nullptr, fclose};
    ShelfIndex next;
    bool staged = false;
    uint32_t offset = sizeof(shelf_header_t);
    uint32_t sum = 2166136261u;
    shelf_header_t header{SHELF_MAGIC, 3, 0, 0, {}};
    bool put(const void* data, size_t n) {
        if (!n) return true;
        sum = shelf_checksum(sum, data, n);
        return fwrite(data, 1, n, file.get()) == n;
    }
public:
    bool begin() {
        if (!owner_digest(header.owner)) return false;
        mkdir(FOLIO_SD_ROOT "/.folio", 0777);
        mkdir(FOLIO_SD_ROOT "/.folio/weread", 0777);
        file = open_file(SHELF_FILE ".tmp", "wb");
        staged = bool(file);
        if (file) buffer_shelf(file.get(), buffer);
        return file && fwrite(&header, sizeof(header), 1, file.get()) == 1;
    }
    ~ShelfWriter() { file.reset(); if (staged) unlink(SHELF_FILE ".tmp"); }
    bool append(const Book& book) override {
        next.offsets.push_back(offset);
        const uint16_t sizes[] = {(uint16_t)book.id.size(), (uint16_t)book.title.size(),
                                  (uint16_t)book.author.size(), (uint16_t)book.cover.size()};
        offset += sizeof(sizes) + sizes[0] + sizes[1] + sizes[2] + sizes[3];
        return put(sizes, sizeof(sizes)) && put(book.id.data(), sizes[0]) && put(book.title.data(), sizes[1]) &&
               put(book.author.data(), sizes[2]) && put(book.cover.data(), sizes[3]);
    }
    bool commit(std::vector<uint16_t>& order) {
        if (order.size() != next.offsets.size() || !put(order.data(), order.size() * sizeof(uint16_t))) return false;
        header.count = order.size();
        header.checksum = shelf_checksum(sum, &header, sizeof(header));
        if (fseek(file.get(), 0, SEEK_SET) || fwrite(&header, sizeof(header), 1, file.get()) != 1 ||
            fflush(file.get()) || fsync(fileno(file.get())) || fclose(file.release())) return false;
        // FAT rename cannot replace a file. Recover the previous complete index
        // at next open if power is lost between these two renames.
        if (unlink(SHELF_FILE ".bak") != 0 && errno != ENOENT) return false;
        bool had_previous = rename(SHELF_FILE, SHELF_FILE ".bak") == 0;
        if (!had_previous && errno != ENOENT) return false;
        if (rename(SHELF_FILE ".tmp", SHELF_FILE) != 0) {
            if (had_previous) rename(SHELF_FILE ".bak", SHELF_FILE);
            return false;
        }
        staged = false;
        if (had_previous) unlink(SHELF_FILE ".bak");
        next.order = std::move(order);
        shelf = std::move(next);
        return true;
    }
};
static void reset_store_search();
// Worker only. Never expose download URLs to the UI or retain an offscreen queue.
struct CoverJob {
    std::string id, url, path;
    bool retry=false;
};
static std::vector<CoverJob> cover_jobs;
static size_t cover_cursor;
static bool cover_book_page;
static void start_covers(bool book=false) {
    cover_jobs.clear();
    cover_cursor=0;
    cover_book_page=book;
}
static void queue_cover(const Book& book) {
    cover_jobs.push_back({book.id,book.cover,{}});
}
static void reset_shelf() {
    start_covers();
    reset_store_search();
    shelf = {}; matches = {}; shelf_query[0] = 0;
    unfiltered_shelf_page=0;
    direct_book = false; active_book = {};
}
static const std::vector<uint16_t>& visible_books() {
    return *shelf_query ? matches : shelf.order;
}
static bool read_slot(FILE* file, size_t slot, Book* book) {
    return slot < shelf.offsets.size() && !fseek(file, shelf.offsets[slot], SEEK_SET) &&
           read_record(file, shelf.legacy, book, nullptr);
}
struct Command {
    folio_weread_action_t action;
    size_t index;
    char value[192];
    bool restarted_station = false;
};
struct StageTimer {
    const char* name;
    int64_t started=esp_timer_get_time();
    explicit StageTimer(const char* stage):name(stage){}
    ~StageTimer(){
#ifdef ESP_PLATFORM
        ESP_LOGI("folio_wr_stage","%s ms=%llu",name,(unsigned long long)((esp_timer_get_time()-started)/1000));
#endif
    }
};
static portMUX_TYPE status_mux=portMUX_INITIALIZER_UNLOCKED;
static folio_weread_status_t status;
static std::atomic<bool> stopping{false}, worker_alive{false}, finishing{false};
static std::atomic<TaskHandle_t> worker_task{nullptr};
static QueueHandle_t commands;
static Client client(EspTransport, nullptr, SaveSession);
static QrSession qr;
static int64_t qr_started;

static std::vector<Chapter> chapters;
static size_t selected=SIZE_MAX;
static size_t download_first;
static folio_weread_action_t download_action;
static Progress cloud;
static folio_weread_position_t local_anchor{},cloud_anchor{};
static int local_percent;
static uint32_t cloud_byte;
static char book_path[256],open_path[256],requested_sync_path[256];
static bool login_required, shelf_cached;
static AccessPause access_pause = AccessPause::None;
static uint32_t retry_after_utc;
static std::string chapters_book, chapters_owner;
static int64_t chapters_fetched;
enum class RetryTask { Shelf, Book, Sync, Login, Search };
static RetryTask retry_task=RetryTask::Shelf;
static size_t retry_book=SIZE_MAX;
static bool retry_sync_only;
static std::atomic<bool> relogin_requested{false};
static uint32_t open_byte;
// UI-thread-only reading position. The worker starts only after flushing it.
static char record_path[256];
static folio_weread_bookmark_t record;
static bool record_loaded,record_dirty,record_error;
// The UI owns this cache only until the worker starts. All session changes
// happen under the worker, so cached authorization never survives a login.
struct DurationCache {
    char source[256], identity[256];
    folio_weread_duration_t value;
    bool active, dirty;
};
static DurationCache duration_cache;
// Only the worker mutates these while running. Survive returning to the local
// reader, never a logout, replacement login, card change or restart.
struct TimeReceipt {
    Progress initial;
    folio_wr_time_receipt_t hold;
};
static std::vector<TimeReceipt> time_receipts;
static void clear_time_receipts() {
    std::vector<TimeReceipt>().swap(time_receipts);
}
static void clear_time_status_locked() {
    status.time_available=status.time_enabled=status.time_ready=status.cloud_time_available=false;
    status.time_locked=status.time_recheck=false;
    status.pending_seconds=status.uncertain_seconds=status.cloud_total_seconds=0;
}
template<size_t N> void copy(char (&out)[N],const char* input) {
    if(!input)input="";
    size_t n=strlen(input);if(n>=N){n=N-1;while(n && ((unsigned char)input[n]&0xc0)==0x80)--n;}
    memcpy(out,input,n);out[n]=0;
}
static void publish(folio_weread_state_t state,const char* message,bool busy=false,
                    folio_wr_notice_t notice=FOLIO_WR_NOTICE_POSITION) {
    portENTER_CRITICAL(&status_mux);status.state=state;status.busy=busy;status.sync_notice=notice;
    if(state!=FOLIO_WR_SYNC && state!=FOLIO_WR_WORK)clear_time_status_locked();
    status.logged_in=client.LoggedIn() && !login_required;status.login_required=login_required;copy(status.message,message);++status.revision;portEXIT_CRITICAL(&status_mux);
}
static void fail(const char* message){publish(FOLIO_WR_ERROR,message && *message?message:"操作未完成，请重试。");}
static AccessPause pause_reason(const Error& error) {
    if (error.http_status == 401 || error.code == ErrorCode::SessionExpired) return AccessPause::Expired;
    if (error.http_status == 429) return AccessPause::RateLimited;
    if (error.http_status == 403 || error.code == ErrorCode::AccessDenied ||
        (error.code == ErrorCode::Permission && error.server_code)) return AccessPause::Denied;
    return AccessPause::None;
}
static void show_access_pause(bool saved = true) {
    login_required = access_pause == AccessPause::Expired;
    portENTER_CRITICAL(&status_mux);
    status.sync_local = status.sync_cloud = false;
    status.qr_url[0] = open_path[0] = 0;
    portEXIT_CRITICAL(&status_mux);
    const char* message = login_required ? "微信读书未接受这台设备的网页登录。请重新扫码授权。" :
        access_pause == AccessPause::RateLimited ? "微信读书已限制请求频率。请等待平台解除限制，再手动恢复。" :
        "微信读书已拒绝访问。请在官方客户端核查账号状态及本书权限。";
    publish(FOLIO_WR_PAUSED, saved ? message : "本次访问已暂停，但未能保存暂停状态。请先在官方客户端核查账号。");
}
static void fail(const Error& error, bool account_request = true){
#ifdef ESP_PLATFORM
    // Codes only: never print request URLs, cookies, OTPs or account details.
    ESP_LOGW("folio_weread","Request failed: kind=%d http=%d server=%d",(int)error.code,error.http_status,error.server_code);
#endif
    AccessPause reason = pause_reason(error);
    // A rejected resource URL or provisional QR cannot revoke an unrelated
    // confirmed web session. Still stop and require manual acknowledgement.
    if (!account_request && reason == AccessPause::Expired) reason = AccessPause::Denied;
    if (reason != AccessPause::None) {
        access_pause = reason;
        retry_after_utc = error.retry_after_utc;
        client.Disconnect();
        show_access_pause(SaveAccessPause(reason, retry_after_utc));
    } else fail(error.message);
}
static void work(const char* message) {
    portENTER_CRITICAL(&status_mux);status.completed=status.total=0;portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_WORK,message,true);
}
static bool cancelled(void*){return stopping.load() || relogin_requested.load();}
static bool account_digest(const char* account,uint8_t out[32]) {
    if(psa_crypto_init()!=PSA_SUCCESS)return false;
    size_t size=0;
    return psa_hash_compute(PSA_ALG_SHA_256,(const uint8_t*)account,strlen(account),out,32,&size)==PSA_SUCCESS && size==32;
}
static bool owner_digest(uint8_t out[32]) {
    return client.LoggedIn() && account_digest(client.AccountId(),out);
}
static bool load_bookmark(folio_weread_bookmark_t* out,bool require_owner) {
    StorageLock lock;if(!lock.held || !folio_weread_bookmark_load(book_path,out))return false;
    if(require_owner){uint8_t digest[32];if(!owner_digest(digest) || !folio_weread_bookmark_bind(out,digest))return false;}
    return true;
}
static void shelf_page(size_t page, const char* notice = nullptr) {
    const auto& visible = visible_books();
    size_t pages = (visible.size() + FOLIO_WR_PAGE_SIZE - 1) / FOLIO_WR_PAGE_SIZE;
    if (page >= pages) page = pages ? pages - 1 : 0;
    auto items=std::make_unique<folio_weread_item_t[]>(FOLIO_WR_PAGE_SIZE);
    start_covers();
    size_t count = 0;
    StorageLock lock;
    File f = lock.held ? open_file(SHELF_FILE, "rb") : File(nullptr, fclose);
    Book row;
    for (size_t i = page * FOLIO_WR_PAGE_SIZE; i < visible.size() && count < FOLIO_WR_PAGE_SIZE; ++i, ++count) {
        if (!f || !read_slot(f.get(), visible[i], &row)) { fail("书架读取失败，请检查 TF 卡并刷新书架。"); return; }
        copy(items[count].title, row.title.c_str()); copy(items[count].subtitle, row.author.c_str());
        queue_cover(row);
    }
    if(!*shelf_query)unfiltered_shelf_page=page;
    portENTER_CRITICAL(&status_mux);status.search_scope=0;status.search_more=false;status.page=page;status.count=visible.size();status.item_count=count;copy(status.query,shelf_query);
    memcpy(status.items,items.get(),sizeof(status.items));status.can_read=false;status.local_path[0]=status.cover_path[0]=0;
    copy(status.title,"微信读书");portEXIT_CRITICAL(&status_mux);
    char filtered[192];
    if (!notice && *shelf_query) {
        snprintf(filtered, sizeof(filtered), visible.empty() ? "没有找到 %s，可修改搜索" : "搜索结果 · %s", shelf_query);
        notice = filtered;
    }
    if (!notice) {
        if (visible.empty()) notice = "书架为空，可先在微信读书添加书籍。";
        else notice = shelf_cached ? "上次同步的书架 · 可点刷新获取最新内容" : "最近阅读优先 · 选书后可下载";
    }
    publish(FOLIO_WR_SHELF, notice);
}
static void search_shelf(const char* query) {
    reset_store_search();
    std::vector<uint16_t> found;
    if (*query) {
        work("正在查找书籍");
        StorageLock lock;
        std::unique_ptr<char[]> buffer;
        File f = lock.held ? open_file(SHELF_FILE, "rb") : File(nullptr, fclose);
        if (f) buffer_shelf(f.get(), buffer);
        if (!f || fseek(f.get(), sizeof(shelf_header_t), SEEK_SET)) { fail("无法读取书架，请刷新。"); return; }
        std::vector<bool> matched(shelf.offsets.size());
        Book book;
        for (size_t i = 0; i < matched.size(); ++i) {
            if (cancelled(nullptr)) return;
            if (!read_record(f.get(), shelf.legacy, &book, nullptr)) { fail("无法读取书架，请刷新。"); return; }
            matched[i] = folio_catalog_matches_book(book.title.c_str(), book.author.c_str(), query);
        }
        for (uint16_t i : shelf.order) if (matched[i]) found.push_back(i);
    }
    matches.swap(found); copy(shelf_query, query);
    shelf_page(*shelf_query?0:unfiltered_shelf_page);
}
static void book_page(size_t page,const char* message=nullptr) {
    StageTimer timing("book-page");
    if(selected==SIZE_MAX)return;
    size_t pages=(chapters.size()+FOLIO_WR_PAGE_SIZE-1)/FOLIO_WR_PAGE_SIZE;
    if(page>=pages)page=pages?pages-1:0;
    auto items=std::make_unique<folio_weread_item_t[]>(FOLIO_WR_PAGE_SIZE);
    size_t count=0;
    std::string known_cover;
    for(const auto& visible:cover_jobs)
        if(visible.id==active_book.id && visible.url==active_book.cover)known_cover=visible.path;
    start_covers(true);
    queue_cover(active_book);
    const char* uids[FOLIO_WR_PAGE_SIZE]{};bool present[FOLIO_WR_PAGE_SIZE]{};
    for(size_t i=page*FOLIO_WR_PAGE_SIZE;i<chapters.size() && count<FOLIO_WR_PAGE_SIZE;++i)uids[count++]=chapters[i].uid.c_str();
    bool readable=book_path[0] && folio_weread_cache_presence(book_path,uids,count,present);
    count=0;
    for(size_t i=page*FOLIO_WR_PAGE_SIZE;i<chapters.size() && count<FOLIO_WR_PAGE_SIZE;++i,++count){
        copy(items[count].title,chapters[i].title.c_str());
        items[count].cached=present[count];
        copy(items[count].subtitle,items[count].cached?"正文已保存 · 点击重新下载":"点击下载本章");
    }
    size_t have=book_path[0]?folio_weread_cache_chapter_count(book_path):0;
    char default_message[128];
    if(have&&have<chapters.size())
        snprintf(default_message,sizeof(default_message),"已下载 %u / %u 章。\n可单独补取已下载章节的插图。",(unsigned)have,(unsigned)chapters.size());
    else copy(default_message,"已下载章节可从本地书架打开。");
    portENTER_CRITICAL(&status_mux);status.page=page;status.count=chapters.size();status.item_count=count;
    status.downloaded=(uint32_t)have;status.partial=have&&have<chapters.size();
    memcpy(status.items,items.get(),sizeof(status.items));copy(status.title,active_book.title.c_str());
    copy(status.cover_path,known_cover.c_str());
    status.can_read=readable;copy(status.local_path,readable?book_path:"");portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_BOOK,message?message:default_message);
}
static bool session_loaded;
static bool persist_login(){
    Session saved;if(!client.ExportSession(&saved))return true;
    if(SaveSession(saved))return true;
    fail("登录状态未能保存，请重试；当前登录仍可使用。");return false;
}
static bool restore_login(){
    if(session_loaded && client.LoggedIn())return true;
    // Discard any abandoned QR transaction before restoring the last confirmed account.
    client.Logout();
    Session saved;SessionLoad result=LoadSession(&saved);
    if(result==SessionLoad::Failed){fail("无法读取已保存的登录，请重试。");return false;}
    if(result==SessionLoad::Invalid){
        if(!EraseSession()){fail("登录记录无法清除，请重试。");return false;}
        session_loaded=true;fail("保存的登录记录无效，请重新扫码。");return false;
    }
    if(result==SessionLoad::Loaded&&!client.RestoreSession(saved)){fail("登录记录无效，请重新扫码。");return false;}
    session_loaded=true;return true;
}
// UI thread only. Offline reading may start before the first Wi-Fi session.
static bool reader_owner_digest(uint8_t out[32]) {
    if(worker_alive || login_required || access_pause==AccessPause::Expired)return false;
    if(client.LoggedIn())return owner_digest(out);
    if(session_loaded)return false;
    AccessPause saved_pause;
    uint32_t retry_after;
    Session saved;
    return LoadAccessPause(&saved_pause,&retry_after) && saved_pause!=AccessPause::Expired &&
        LoadSession(&saved)==SessionLoad::Loaded && account_digest(saved.vid,out);
}
static bool transient_read_error(ErrorCode code){
    return code==ErrorCode::Transport||code==ErrorCode::Timeout||code==ErrorCode::NameResolution||code==ErrorCode::Connection;
}
static bool connected(bool downloading = false, bool quiet = false) {
    folio_network_status_t net;folio_network_get_status(&net);
    if(!net.connected && net.connecting){
        work("正在连接 Wi-Fi");
        int64_t deadline=esp_timer_get_time()+INT64_C(30000000);
        while(!cancelled(nullptr) && net.connecting && !net.connected && esp_timer_get_time()<deadline){
            vTaskDelay(pdMS_TO_TICKS(100));folio_network_get_status(&net);
        }
    }
    if(cancelled(nullptr))return false;
    if (!net.connected || !net.clock_valid) {
        if (quiet) return false;
        publish(downloading ? FOLIO_WR_DOWNLOAD_ERROR : FOLIO_WR_ERROR,
                !net.connected ? "Wi-Fi 已断开，请重试或检查网络设置。" : "请先在日期与时间页面校准时间。");
        return false;
    }
    return true;
}
static void forget_shelf_files() {
    StorageLock lock;
    if (!lock.held) return;
    unlink(SHELF_FILE); unlink(SHELF_FILE ".bak"); unlink(SHELF_FILE ".tmp");
}
static void begin_login() {
    retry_task=RetryTask::Login;
    if(!connected())return;
    // A voluntary replacement is committed only after QR confirmation. Cancelling
    // or powering down here must leave the previously confirmed login on flash.
    session_loaded=false;login_required=false;shelf_cached=false;reset_shelf();chapters.clear();chapters_book.clear();chapters_owner.clear();selected=SIZE_MAX;book_path[0]=0;
    portENTER_CRITICAL(&status_mux);status.item_count=status.count=0;status.can_read=status.sync_local=status.sync_cloud=false;
    status.local_path[0]=open_path[0]=0;portEXIT_CRITICAL(&status_mux);
    work("正在获取登录二维码");Error error;
    if(!client.BeginQrLogin(&qr,&error)){fail(error,false);return;}
    qr_started=esp_timer_get_time();
    portENTER_CRITICAL(&status_mux);copy(status.qr_url,qr.url.c_str());copy(status.title,"扫码登录");portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_LOGIN,"请用微信扫码，并在手机上确认登录。");
}
static void fetch_shelf() {
    reset_store_search();
    StageTimer timing("shelf");
    retry_task=RetryTask::Shelf;
    if(!connected())return;
    // No hidden background request: busy accurately describes ownership.
    work("正在同步微信读书书架");
    Error error;
    auto refresh = [&]() {
        StorageLock lock;
        ShelfWriter writer;
        std::vector<uint16_t> order;
        if (lock.held && writer.begin()) {
            if (!client.FetchShelf(writer, &order, &error)) return false;
            if (!cancelled(nullptr) && writer.commit(order)) return true;
        }
        error.code = ErrorCode::Storage;
        copy(error.message, "书架保存失败，请检查 TF 卡空间后重试。");
        return false;
    };
    const bool fetched=refresh();
    if(!fetched){
        if(pause_reason(error)!=AccessPause::None)fail(error);
        else if (!shelf.order.empty() && (transient_read_error(error.code) || error.code == ErrorCode::Limit ||
                 error.code == ErrorCode::Storage || error.code == ErrorCode::NoMemory || error.code == ErrorCode::Malformed)) {
            shelf_cached = true;
            char notice[192];
            snprintf(notice, sizeof(notice), "保留上次书架 · %s", error.message);
            shelf_page(0, notice);
        }
        else fail(error);
        return;
    }
    login_required=false;
    shelf_query[0]=0;matches.clear();direct_book=false;shelf_cached=false;selected=SIZE_MAX;book_path[0]=0;
    if(persist_login())shelf_page(0);
}
static void open_requested_sync();
static void poll_login(const char* otp) {
    if(stopping)return;
    const int64_t remaining_us=qr_started+INT64_C(1000)*kQrWindowMs-esp_timer_get_time();
    if(remaining_us<=0){fail("二维码已过期，请重新获取后扫码。");return;}
    QrState state;Error error;
    if(!client.PollQrLogin(qr,otp?otp:"",&state,&error,(uint32_t)((remaining_us+999)/1000))) {
        if(error.code==ErrorCode::Cancelled && cancelled(nullptr))return;
        if(error.code==ErrorCode::Timeout && esp_timer_get_time()-qr_started>=INT64_C(1000)*kQrWindowMs){
            fail("二维码已过期，请重新获取后扫码。");return;
        }
        fail(error,false);return;
    }
    if(state==QrState::Complete){
        clear_time_receipts();
        Session confirmed;
        if(!client.ExportSession(&confirmed) || !SaveSession(confirmed)){
            client.Logout();fail("新登录未能保存，请重新扫码。");return;
        }
        session_loaded=true;
        forget_shelf_files();
        portENTER_CRITICAL(&status_mux);status.qr_url[0]=0;portEXIT_CRITICAL(&status_mux);
        if(requested_sync_path[0])open_requested_sync();else fetch_shelf();
    }
    else if(state==QrState::NeedOtp || state==QrState::OtpMismatch)publish(FOLIO_WR_OTP,state==QrState::OtpMismatch?"验证码不匹配，请重新输入。":"请按手机提示输入登录验证码。");
    else if(state==QrState::Expired)fail("二维码已过期，请重新获取后扫码。");
    else if(state==QrState::Pending) {
        portENTER_CRITICAL(&status_mux);bool busy=status.busy;portEXIT_CRITICAL(&status_mux);
        if(busy)publish(FOLIO_WR_LOGIN,"请继续在手机上确认登录。");
    }
}
static bool fetch_cover(const Book& book,bool* changed=nullptr,bool online=true);
static void choose_book(size_t index,bool sync_only=false) {
    StageTimer timing("choose-book");
    retry_task=RetryTask::Book;retry_book=index;retry_sync_only=sync_only;
    if (!connected()) return;
    if (!direct_book) {
        const auto& visible = visible_books();
        if (index >= visible.size()) return;
        StorageLock lock;
        File f = lock.held ? open_file(SHELF_FILE, "rb") : File(nullptr, fclose);
        if (!f || !read_slot(f.get(), visible[index], &active_book)) { fail("无法读取书架，请刷新。"); return; }
    }
    selected=index;book_path[0]=0;cloud={};local_anchor={};cloud_anchor={};
    work("正在获取章节目录");Error error;
    bool reused=chapters_book==active_book.id && chapters_owner==client.AccountId() && !chapters.empty() &&
        esp_timer_get_time()>=chapters_fetched && esp_timer_get_time()-chapters_fetched<INT64_C(300000000);
    bool toc_okay=reused || client.FetchChapters(active_book.id,&chapters,&error);
    if(!toc_okay){chapters_book.clear();fail(error);return;}
    if(!reused){chapters_book=active_book.id;chapters_owner=client.AccountId();chapters_fetched=esp_timer_get_time();}
    login_required=false;
    // IDs are validated; display titles are sanitized only by the EPUB exporter.
    // All book data stays under books / .folio.
    if(!folio_weread_cache_path(active_book.id.c_str(),book_path,sizeof(book_path))){fail("书籍标识不受支持。");return;}
    // Showing the directory must not hash every body or wait for a cover CDN.
    // Cover refresh and export belong to an explicit download operation.
    char exported[256];if(folio_weread_cache_public_path(book_path,exported,sizeof(exported)))copy(book_path,exported);
    if(sync_only){
        start_covers();
        portENTER_CRITICAL(&status_mux);copy(status.title,active_book.title.c_str());copy(status.local_path,book_path);
        status.cover_path[0]=0;
        status.can_read=true;status.page=status.item_count=status.count=0;portEXIT_CRITICAL(&status_mux);
        publish(FOLIO_WR_BOOK,"正在读取同步信息",true);
    }else book_page(0);
}
struct WriterCloser {void operator()(folio_weread_cache_writer_t* w)const{folio_weread_cache_close(w);}};
static bool cover_host(const std::string& url) {
    if(url.compare(0,8,"https://"))return false;
    size_t end=url.find('/',8);std::string host=url.substr(8,end==std::string::npos?end:end-8);
    if(host.empty() || host.size()>253 || host.find_first_of("@:#?\\")!=std::string::npos)return false;
    // WeRead serves covers from its own Tencent COS bucket as well as the QQ image
    // hosts; the allowlist has to cover those or every cover is skipped.
    // The wrco/wrepub hosts answer with a redirect to a signed gfp CDN address
    // on tencent-cloud.com; rejecting that host silently dropped every chapter
    // illustration. None of these hosts ever receive session cookies.
    const char* domains[]={"qpic.cn","qq.com","qlogo.cn","myqcloud.com","gtimg.cn","weixin.qq.com",
                           "tencent-cloud.com","tencent-cloud.net","qcloud.com"};
    for(const char* domain:domains){size_t n=strlen(domain);if(host==domain || (host.size()>n && host[host.size()-n-1]=='.' && host.compare(host.size()-n,n,domain)==0))return true;}
    return false;
}
#include "folio_weread_images.inc"

// One shared, bounded cache. A page preview never creates a download directory,
// touches the shelf index, starts Wi-Fi or sends a session cookie.
#define PREVIEW_DIR FOLIO_SD_ROOT "/.folio/weread/thumbs"
constexpr size_t kPreviewBytes=2*1024*1024, kPreviewFiles=64, kPreviewBudget=16*1024*1024;
static bool cover_interrupted() {
    if(cancelled(nullptr) || access_pause!=AccessPause::None)return true;
    portENTER_CRITICAL(&status_mux);
    bool stop=status.busy || status.state!=(cover_book_page?FOLIO_WR_BOOK:FOLIO_WR_SHELF);
    portEXIT_CRITICAL(&status_mux);
    return stop;
}
static std::string preview_stem(const CoverJob& job) {
    if(job.url.empty() || !cover_host(job.url) || job.url.find_first_of("\r\n\\\t")!=std::string::npos)return {};
    auto key=crypto::Sha256Hex(job.id+"\n"+job.url);
    if(key.size()!=64)return {};
    return PREVIEW_DIR "/"+key.substr(0,32);
}
static bool valid_cover(const char* path,size_t limit) {
    struct stat info{};
    return !stat(path,&info) && S_ISREG(info.st_mode) && info.st_size>8 &&
        (uint64_t)info.st_size<=limit && folio_storage_validate_parent(path,nullptr,0) &&
        folio_cover_validate_file(path);
}
static void find_cover(CoverJob& job) {
    StorageLock lock;
    char identity[256],path[256];
    if(!lock.held || !folio_weread_cache_path(job.id.c_str(),identity,sizeof(identity)))return;
    for(const char* name:{"cover.jpg","cover.png","cover.jpeg"}){
        if(cover_interrupted())return;
        if(folio_wr_aux(identity,name,path,sizeof(path)) && strlen(path)<sizeof(status.cover_path) &&
           valid_cover(path,kPreviewBytes)){job.path=path;return;}
    }
    const auto stem=preview_stem(job);
    if(stem.empty())return;
    for(const char* suffix:{".png",".jpg"}){
        std::string candidate=stem+suffix;
        if(candidate.size()<sizeof(status.cover_path) && valid_cover(candidate.c_str(),kPreviewBytes)){
            job.path=std::move(candidate);return;
        }
    }
}
// Count both files and bytes so a few large covers do not grow the TF cache.
// Never evict a visible page, an unrecognized name or a non-regular file.
static bool preview_room(const std::string& target,size_t bytes) {
    std::unique_ptr<DIR,decltype(&closedir)> dir(opendir(PREVIEW_DIR),closedir);
    if(!dir || bytes>kPreviewBytes)return false;
    size_t files=1,visited=0;
    struct Victim { std::string path; size_t size; };
    std::vector<Victim> victims;
    while(true){
        errno=0;
        auto* entry=readdir(dir.get());
        if(!entry){if(errno)return false;break;}
        if(++visited>256 || cover_interrupted())return false;
        const char* name=entry->d_name;
        if(strlen(name)!=36 || strspn(name,"0123456789abcdef")!=32 ||
           (strcmp(name+32,".jpg") && strcmp(name+32,".png")))continue;
        std::string path=PREVIEW_DIR "/";
        path+=name;
        if(path==target)continue;
        struct stat info{};
        if(stat(path.c_str(),&info) || !S_ISREG(info.st_mode) || info.st_size<0 ||
           (uint64_t)info.st_size>kPreviewBytes || ++files>kPreviewFiles+1)return false;
        bytes+=(size_t)info.st_size;
        bool visible=false;
        for(const auto& job:cover_jobs)if(job.path==path){visible=true;break;}
        if(!visible)victims.push_back({std::move(path),(size_t)info.st_size});
    }
    dir.reset();
    for(const auto& victim:victims){
        if(files<=kPreviewFiles && bytes<=kPreviewBudget)break;
        if(cover_interrupted() || !folio_storage_validate_parent(victim.path.c_str(),nullptr,0) ||
           unlink(victim.path.c_str()))return false;
        --files;
        bytes-=victim.size;
    }
    return files<=kPreviewFiles && bytes<=kPreviewBudget;
}

struct CoverHttp {
    esp_http_client_handle_t handle;
    void close(){
        if(handle){esp_http_client_close(handle);esp_http_client_cleanup(handle);handle=nullptr;}
    }
    ~CoverHttp(){close();}
};
struct CoverStaging {
    char path[256]{};
    int fd=-1;
    bool owned=false;
    ~CoverStaging(){
        StorageLock lock;
        if(fd>=0)close(fd);
        if(owned && lock.held)unlink(path);
    }
    bool begin(bool preview) {
        StorageLock lock;
        if(!lock.held)return false;
        if(preview){
            if(!folio_storage_validate_parent(PREVIEW_DIR,nullptr,0) ||
               (mkdir(PREVIEW_DIR,0777) && errno!=EEXIST))return false;
            copy(path,PREVIEW_DIR "/incoming.tmp");
        }else if(!folio_wr_aux(book_path,"cover.tmp",path,sizeof(path)))return false;
        if(!folio_storage_validate_parent(path,nullptr,0) || (unlink(path) && errno!=ENOENT))return false;
        fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600);
        owned=fd>=0;
        return owned;
    }
    bool finish(CoverJob& job,bool preview,size_t bytes,bool png) {
        StorageLock lock;
        if(!lock.held || fsync(fd))return false;
        int result=close(fd);
        fd=-1;
        if(result || !valid_cover(path,kPreviewBytes) || cancelled(nullptr))return false;
        std::string target;
        if(preview){
            target=preview_stem(job);
            if(target.empty() || cover_interrupted())return false;
            target+=png?".png":".jpg";
        }else{
            char name[256];
            if(!folio_wr_aux(book_path,png?"cover.png":"cover.jpg",name,sizeof(name)))return false;
            target=name;
        }
        if(!folio_storage_validate_parent(target.c_str(),nullptr,0) ||
           (preview && (target.size()>=sizeof(status.cover_path) || !preview_room(target,bytes) || cover_interrupted())) ||
           (unlink(target.c_str()) && errno!=ENOENT) || rename(path,target.c_str()))return false;
        owned=false;
        if(!preview){
            char other[256];
            if(folio_wr_aux(book_path,png?"cover.jpg":"cover.png",other,sizeof(other)) &&
               folio_storage_validate_parent(other,nullptr,0))unlink(other);
        }
        job.path=std::move(target);
        return true;
    }
};
enum class CoverResult { Saved, Missing, Transient, Denied };
static bool cover_active(bool preview,int64_t deadline) {
    return esp_timer_get_time()<deadline && !cancelled(nullptr) && access_pause==AccessPause::None &&
        (!preview || !cover_interrupted());
}
// Stream into a private temporary file. No network wait holds the storage lock,
// and the TLS handle is released before the shared image decoder is used.
static CoverResult copy_cover(CoverJob& job,bool preview,CoverHttp& http,FILE* cached,
                              size_t length,int64_t deadline) {
    if(length>kPreviewBytes)return CoverResult::Missing;
    CoverStaging staged;
    if(!staged.begin(preview))return CoverResult::Missing;
    constexpr size_t chunk=8192;
    auto buffer=std::make_unique<uint8_t[]>(chunk);
    size_t total=0,filled=0;
    bool png=false;
    while(cover_active(preview,deadline)){
        int n=0;
        if(cached){
            StorageLock lock;
            if(!lock.held)return CoverResult::Missing;
            n=(int)fread(buffer.get()+filled,1,chunk-filled,cached);
            if(!n && ferror(cached))return CoverResult::Missing;
        }else{
            n=esp_http_client_read(http.handle,(char*)buffer.get()+filled,(int)std::min<size_t>(2048,chunk-filled));
            if(n==-ESP_ERR_HTTP_EAGAIN){vTaskDelay(1);continue;}
            if(n<0 || (!n && !esp_http_client_is_complete_data_received(http.handle)))return CoverResult::Transient;
        }
        if((size_t)n>kPreviewBytes-total || (size_t)n>chunk-filled)return CoverResult::Missing;
        filled+=(size_t)n;
        total+=(size_t)n;
        if(filled && (!n || filled==chunk)){
            if(total==filled){
                if(filled<9)return CoverResult::Missing;
                png=!memcmp(buffer.get(),"\x89PNG\r\n\x1a\n",8);
                if(!png && memcmp(buffer.get(),"\xff\xd8\xff",3))return CoverResult::Missing;
            }
            StorageLock lock;
            if(!lock.held || write(staged.fd,buffer.get(),filled)!=(ssize_t)filled)return CoverResult::Missing;
            filled=0;
        }
        if(!n){
            http.close();
            if(length && total!=length)return CoverResult::Transient;
            return total>8 && cover_active(preview,deadline) && staged.finish(job,preview,total,png)
                ? CoverResult::Saved : CoverResult::Missing;
        }
    }
    return CoverResult::Transient;
}
static CoverResult request_cover(CoverJob& job,std::string url,int64_t deadline,bool preview) {
    auto headers=std::make_unique<ImageHeaders>();
    auto active=[&](){return cover_active(preview,deadline);};
    for(unsigned hop=0;hop<3 && active();++hop){
        if(!cover_host(url))return CoverResult::Denied;
        headers->location[0]=0;headers->retry_after=0;
        esp_http_client_config_t cfg{};
        cfg.url=url.c_str();cfg.timeout_ms=preview?250:5000;cfg.disable_auto_redirect=true;
#ifdef ESP_PLATFORM
        cfg.is_async=preview;
#endif
        cfg.buffer_size=2048;cfg.buffer_size_tx=url.size()>1024?3072:1536;
        cfg.crt_bundle_attach=esp_crt_bundle_attach;
        cfg.event_handler=image_header;cfg.user_data=headers.get();
        CoverHttp http{esp_http_client_init(&cfg)};
        auto h=http.handle;
        if(!h || esp_http_client_set_header(h,"Accept","image/jpeg,image/png")!=ESP_OK ||
           esp_http_client_set_header(h,"Accept-Encoding","identity")!=ESP_OK)return CoverResult::Transient;
        while(active()){
            auto rc=esp_http_client_open(h,0);
            if(rc==ESP_OK)break;
            if(rc!=ESP_ERR_HTTP_EAGAIN)return CoverResult::Transient;
            vTaskDelay(1);
        }
        if(!active() || (!preview && esp_http_client_set_timeout_ms(h,2000)!=ESP_OK))return CoverResult::Transient;
        int64_t length=-1;
        while(active()){
            length=esp_http_client_fetch_headers(h);
            if(length!=-ESP_ERR_HTTP_EAGAIN)break;
            vTaskDelay(1);
        }
        if(!active())return CoverResult::Transient;
        int code=esp_http_client_get_status_code(h);
        if(code==401 || code==403 || code==429){
            if(code==429){
                http.close();
                Error error;error.http_status=429;error.retry_after_utc=headers->retry_after;
                fail(error,false);
            }
            return CoverResult::Denied;
        }
        if(code>=300 && code<400 && headers->location[0]){
            url=media_url(headers->location,url);continue;
        }
        if(code<=0 || code==408 || code>=500 || length<0)return CoverResult::Transient;
        if(code!=200 || (uint64_t)length>kPreviewBytes)return CoverResult::Missing;
        return copy_cover(job,preview,http,nullptr,(size_t)length,deadline);
    }
    return active()?CoverResult::Missing:CoverResult::Transient;
}
static void fetch_preview(CoverJob& job) {
    job.retry=false;
    if(preview_stem(job).empty())return;
    const auto original=media_url(job.url);
    const int64_t deadline=esp_timer_get_time()+INT64_C(6000000);
    // A query may sign the entire path. Never rewrite an authenticated URL.
    if(original.find('?')==std::string::npos && (original.rfind("https://cdn.weread.qq.com/",0)==0 ||
       original.rfind("https://wfqqreader-1252317822.image.myqcloud.com/cover/",0)==0)){
        const auto slash=original.rfind('/');
        if(slash!=std::string::npos && original.compare(slash,3,"/s_")==0){
            std::string larger=original;
            larger.replace(slash,3,"/t6_");
            const auto result=request_cover(job,std::move(larger),deadline,true);
            if(result==CoverResult::Saved || result==CoverResult::Denied || cover_interrupted())return;
        }
    }
    job.retry=request_cover(job,original,deadline,true)==CoverResult::Transient;
}
// The exported EPUB may be the last valid copy after a damaged sidecar or
// a restore from backup. Check only our own named member and verify its CRC.
static bool embedded_cover(CoverJob& job) {
    const char* suffix=strrchr(book_path,'.');
    if(!suffix || strcasecmp(suffix,".epub") || !folio_storage_validate_parent(book_path,nullptr,0))return false;
    folio_zip_t epub{};
    if(!folio_zip_open_directory(book_path,&epub,nullptr,0))return false;
    std::unique_ptr<folio_zip_t,decltype(&folio_zip_close)> cleanup(&epub,folio_zip_close);
    auto save=[](void* context,const uint8_t* data,size_t n) {
        int fd=static_cast<CoverStaging*>(context)->fd;
        return !cancelled(nullptr) && write(fd,data,n)==(ssize_t)n;
    };
    for(const char* name:{"OEBPS/cover.jpg","OEBPS/cover.png","OEBPS/cover.jpeg"}){
        const auto* member=folio_zip_find(&epub,name);
        if(!member || member->size<=8 || member->size>kPreviewBytes)continue;
        CoverStaging staged;
        if(staged.begin(false) && folio_zip_stream(&epub,member,save,&staged) &&
           staged.finish(job,false,member->size,strstr(name,".png")!=nullptr))return true;
    }
    return false;
}
static bool fetch_cover(const Book& book,bool* changed,bool online) {
    if(changed)*changed=false;
    if(!book_path[0] || cancelled(nullptr) || access_pause!=AccessPause::None)return false;
    CoverJob job{book.id,book.cover,{}};
    {
        StorageLock lock;
        char id[64],path[256];
        if(!lock.held || !folio_wr_path_id(book_path,id,sizeof(id)) || book.id!=id)return false;
        for(const char* name:{"cover.jpg","cover.png","cover.jpeg"}){
            if(folio_wr_aux(book_path,name,path,sizeof(path)) && valid_cover(path,kPreviewBytes))return true;
        }
        if(embedded_cover(job)){
            if(changed)*changed=true;
            return true;
        }
        // Reuse a validated preview for this exact book and URL when exporting
        // or repairing a previously downloaded book, even if its URL has expired.
        const auto stem=preview_stem(job);
        if(stem.empty())return false;
        for(const char* suffix:{".png",".jpg"}){
            const auto cached=stem+suffix;
            if(!valid_cover(cached.c_str(),kPreviewBytes))continue;
            auto file=open_file(cached.c_str(),"rb");
            CoverHttp none{nullptr};
            const auto deadline=esp_timer_get_time()+INT64_C(12000000);
            if(file && copy_cover(job,false,none,file.get(),0,deadline)==CoverResult::Saved){
                if(changed)*changed=true;
                return true;
            }
        }
    }
    if(!online)return false;
    const auto deadline=esp_timer_get_time()+INT64_C(12000000);
    bool okay=request_cover(job,media_url(job.url),deadline,false)==CoverResult::Saved;
    if(changed)*changed=okay;
    return okay;
}

// Publish the offline pass together, outside the shared decoder lock. The UI
// can then draw all existing files in one e-paper update without contention.
static void publish_covers() {
    portENTER_CRITICAL(&status_mux);
    if(!status.busy && status.state==(cover_book_page?FOLIO_WR_BOOK:FOLIO_WR_SHELF)){
        bool changed=false;
        for(size_t i=0;i<cover_jobs.size();++i){
            const auto& path=cover_jobs[i].path;
            if(path.empty() || (!cover_book_page && i>=status.item_count))continue;
            auto& target=cover_book_page?status.cover_path:status.items[i].cover_path;
            if(strcmp(target,path.c_str())){
                copy(target,path.c_str());
                changed=true;
            }
        }
        if(changed)++status.revision;
    }
    portEXIT_CRITICAL(&status_mux);
}
// First pass is offline, so a slow CDN cannot hide covers already on the card.
// Defer one retry on transport failures until all visible books had a turn.
static void idle_covers() noexcept {
    const size_t count=cover_jobs.size();
    if(cover_cursor>=3*count || cover_interrupted() || !client.LoggedIn())return;
    try {
        while(cover_cursor<3*count && !cover_interrupted()){
            size_t index=cover_cursor%count;
            auto& job=cover_jobs[index];
            const bool remote=cover_cursor>=count;
            if(remote && (job.url.empty() || !job.path.empty() || (cover_cursor>=2*count && !job.retry))){++cover_cursor;continue;}
            if(remote){
                folio_network_status_t net{};folio_network_get_status(&net);
                if(!net.connected || !net.clock_valid)return;
                // Release the idle HTTP socket without discarding the reader context.
                EspTransportDisconnect();
                fetch_preview(job);
            }else find_cover(job);
            if(cover_interrupted())return;
            ++cover_cursor;
            if(remote || cover_cursor==count){
                publish_covers();
                return;
            }
        }
    }catch(...){cover_cursor=3*count;} // A missing cover must not take down navigation.
}

static const Chapter* find_chapter(const char* uid);
static bool check_illustrations(folio_weread_cache_writer_t* writer, size_t first, size_t end,
                                ImageRepair* repair = nullptr) {
    // Image requests have their own HTTPS client. Release the text connection
    // before allocating another TLS session on the device.
    client.Disconnect();
    portENTER_CRITICAL(&status_mux);
    status.completed = 0;
    status.total = (uint32_t)(end - first);
    portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_WORK, "正在逐章检查并补取插图", true);
    bool complete = true;
    for (size_t i = first; i < end; ++i) {
        if (cancelled(nullptr) || access_pause != AccessPause::None) return false;
        if (folio_weread_cache_has_chapter(writer, i)) {
            // A revised TOC may move chapters or remove one. Never pair the
            // cached text with an unrelated chapter's resource archive.
            const Chapter* source = nullptr;
            if (!repair) source = &chapters[i];
            else if (const char* uid = folio_weread_cache_image_uid(writer, i)) {
                source = i < chapters.size() && chapters[i].uid == uid ? &chapters[i] : find_chapter(uid);
            }
            if (!download_images(writer, i, source, repair)) {
                complete = false;
                if (repair && !repair->first_failure) repair->first_failure = i + 1;
            }
        }
        portENTER_CRITICAL(&status_mux);
        status.completed = (uint32_t)(i - first + 1);
        ++status.revision;
        portEXIT_CRITICAL(&status_mux);
    }
    return complete;
}

// An interrupted book may have many readable chapters and one unavailable
// chapter. Repair only the saved chapters, without replaying the failed read.
static void repair_images(size_t first) {
    if (selected == SIZE_MAX || chapters.empty()) return;
    download_first = first;
    download_action = FOLIO_WR_REPAIR_IMAGES;
    ImageRepair repair;
    repair.online = connected(true, true);
    if (cancelled(nullptr)) return;
    publish(FOLIO_WR_WORK, "正在核对已下载的章节", true);
    char error[192]{}, exported[256];
    std::unique_ptr<folio_weread_cache_writer_t, WriterCloser> writer(
        folio_weread_cache_open_images(active_book.id.c_str(), &repair.count, error, sizeof(error)));
    if (!writer) { publish(FOLIO_WR_DOWNLOAD_ERROR, error); return; }
    bool complete = check_illustrations(writer.get(), 0, repair.count, &repair);
    // FatFs cannot rename an open file. Release the old archive before export.
    folio_zip_close(&repair.epub);
    writer.reset();
    if (cancelled(nullptr) || access_pause != AccessPause::None) return;
    bool restored_cover = false;
    (void)fetch_cover(active_book, &restored_cover, repair.online);
    if (cancelled(nullptr) || access_pause != AccessPause::None) return;
    // Never replace an existing portable copy with missing-image placeholders.
    if (complete) {
        publish(FOLIO_WR_WORK, "正在更新 EPUB 插图", true);
        if (!folio_weread_cache_export(book_path, exported, sizeof(exported), error, sizeof(error))) {
            publish(FOLIO_WR_DOWNLOAD_ERROR, error);
            return;
        }
        copy(book_path, exported);
    }
    char result[150];
    const char* cover = restored_cover ? "已补封面。" : "";
    if (!complete && !repair.online) {
        snprintf(result, sizeof(result), "%s已补 %u 张插图。请连接 Wi-Fi 并校准时间后重试。", cover, (unsigned)repair.restored);
        publish(FOLIO_WR_DOWNLOAD_ERROR, result);
        return;
    }
    if (!complete && repair.missing)
        snprintf(result, sizeof(result), "%s已补 %u 张，缺 %u 张。可重试补图。", cover, (unsigned)repair.restored, (unsigned)repair.missing);
    else if (!complete)
        snprintf(result, sizeof(result), "%s已补 %u 张。请重新下载原第 %u 章。", cover, (unsigned)repair.restored, (unsigned)repair.first_failure);
    else if (repair.restored)
        snprintf(result, sizeof(result), "%s已补 %u 张插图，已更新 EPUB。", cover, (unsigned)repair.restored);
    else copy(result, restored_cover ? "已补封面，插图完整。" : "已检查，未发现缺失插图。");
    book_page(first / FOLIO_WR_PAGE_SIZE, result);
}

// Only an interrupted whole-book read can use this one recovery attempt.
// Login, sync, server denials, rate limits and single chapter requests never do.
static bool recover_chapter_read(size_t index, const Error& error) {
    if (!transient_read_error(error.code) || error.server_code || error.http_status >= 300 ||
        pause_reason(error) != AccessPause::None || access_pause != AccessPause::None || cancelled(nullptr))
        return false;
    char stage[128];
    snprintf(stage, sizeof(stage), "连接中断，正在恢复第 %u 章", (unsigned)index + 1);
    publish(FOLIO_WR_WORK, stage, true);
    client.Disconnect();
    for (unsigned i = 0; i < 150 && !cancelled(nullptr); ++i) {
        vTaskDelay(pdMS_TO_TICKS(100));
        folio_network_status_t net;
        folio_network_get_status(&net);
        if (i >= 14 && net.connected) return net.clock_valid && !cancelled(nullptr);
        if (i >= 14 && !net.connecting) break;
    }
    return false;
}

static void download(size_t first,bool all) {
    StageTimer timing("download");
    if(selected==SIZE_MAX || chapters.empty())return;
    if(!all && first>=chapters.size())return;
    download_first=first;download_action=all?FOLIO_WR_DOWNLOAD_ALL:FOLIO_WR_DOWNLOAD_CHAPTER;
    if (!connected(true)) return;
    size_t cached=0;
    if(all){
        std::unique_ptr<bool[]> present(new(std::nothrow) bool[chapters.size()]);
        std::vector<const char*> uids;uids.reserve(chapters.size());
        for(const auto& chapter:chapters)uids.push_back(chapter.uid.c_str());
        if(present && folio_weread_cache_presence(book_path,uids.data(),chapters.size(),present.get()))
            for(size_t i=0;i<chapters.size();++i)if(present[i])++cached;
    }
    char prepare_message[128];
    if(cached)snprintf(prepare_message,sizeof(prepare_message),"继续下载：已完成 %u / %u 章",(unsigned)cached,(unsigned)chapters.size());
    else copy(prepare_message,"正在准备下载，可返回取消");
    publish(FOLIO_WR_WORK,prepare_message,true);
    std::vector<folio_weread_chapter_t> toc(chapters.size());
    for(size_t i=0;i<chapters.size();++i){copy(toc[i].uid,chapters[i].uid.c_str());copy(toc[i].title,chapters[i].title.c_str());}
    // Cloud bylines may contain several authors and exceed the manifest.
    char author[FOLIO_CATALOG_AUTHOR_CAP];
    copy(author, active_book.author.c_str());
    char error_text[192]{};
    std::unique_ptr<folio_weread_cache_writer_t,WriterCloser> writer(folio_weread_cache_begin(
        active_book.id.c_str(),active_book.title.c_str(),author,toc.data(),toc.size(),error_text,sizeof(error_text)));
    std::vector<folio_weread_chapter_t>().swap(toc);
    if(!writer){publish(FOLIO_WR_DOWNLOAD_ERROR,error_text);return;}
    folio_weread_bookmark_t previous_bookmark{};folio_weread_position_t previous{};
    bool restore=load_bookmark(&previous_bookmark,false) && previous_bookmark.book_revision && previous_bookmark.book_revision==folio_weread_cache_revision(book_path) &&
        folio_weread_cache_local_to_cloud(book_path,previous_bookmark.position,&previous,error_text,sizeof(error_text));
    size_t end=all?chapters.size():first+1;if(all)first=0;
    portENTER_CRITICAL(&status_mux);status.completed=0;status.total=(uint32_t)(end-first);portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_WORK,all?(cached?"继续下载剩余章节，可返回取消":"正在下载整书，可返回取消"):"正在下载选中的章节",true);
    bool okay=true;Error error;
    bool recovery_available = all;
    bool images_complete=true;
    unsigned failed=0;size_t failed_first=0;char first_error[128]{};
    // Give up on a book only when this many chapters stayed unavailable: the
    // rest of the download is still worth keeping and exporting.
    static constexpr unsigned kFailedLimit=16;
    for(size_t i=first;i<end && !cancelled(nullptr);++i){
        // Explicitly selecting a chapter refreshes it. Whole-book downloads
        // resume verified completed chapters after an interrupted operation.
        if(!all || !folio_weread_cache_has_chapter(writer.get(),i)){
            char stage[128];snprintf(stage,sizeof(stage),"正在下载第 %u 章",(unsigned)i+1);
            publish(FOLIO_WR_WORK,stage,true);
            ChapterContent content;
            bool fetched = client.FetchChapter(active_book.id,chapters[i],&content,&error);
            if (!fetched && recovery_available && recover_chapter_read(i, error)) {
                recovery_available = false;
                fetched = client.FetchChapter(active_book.id, chapters[i], &content, &error);
            }
            if(!fetched){
#ifdef ESP_PLATFORM
                ESP_LOGW("folio_weread","Chapter download failed: index=%u kind=%d http=%d",(unsigned)i,(int)error.code,error.http_status);
#endif
                if(cancelled(nullptr))break;
                if(pause_reason(error)!=AccessPause::None){fail(error);break;}
                if(transient_read_error(error.code) || error.code==ErrorCode::Http ||
                   error.code==ErrorCode::Permission || error.code==ErrorCode::Certificate || error.code==ErrorCode::NoMemory){
                    snprintf(error_text,sizeof(error_text),"第 %u 章：%s",(unsigned)i+1,error.message);
                    download_first=i;okay=false;break;
                }
                // One unavailable chapter must not discard the rest of the book:
                // remember the gap, keep going, and report it after the export.
                if(!failed){failed_first=i;copy(first_error,error.message);}
                if(++failed>=kFailedLimit){snprintf(error_text,sizeof(error_text),"第 %u 章：%s",(unsigned)i+1,error.message);download_first=failed_first;okay=false;break;}
                continue;
            }
            if(!folio_weread_cache_write_chapter(writer.get(),i,(const uint8_t*)content.bytes.data(),content.bytes.size(),
                content.xhtml?FOLIO_WEREAD_XHTML:FOLIO_WEREAD_TEXT,error_text,sizeof(error_text))){
                download_first=i;okay=false;break;
            }
        }
        portENTER_CRITICAL(&status_mux);status.completed=(uint32_t)(i-first+1-failed);++status.revision;portEXIT_CRITICAL(&status_mux);
    }
    // Reserve space for the whole text snapshot before fetching optional art.
    // A failed read must not be followed by more media requests.
    if(okay && !cancelled(nullptr) && access_pause==AccessPause::None){
        images_complete=check_illustrations(writer.get(),first,end);
    }
    if(cancelled(nullptr) || access_pause!=AccessPause::None){
        /* Leaving WeRead during a download must not hide the chapters that are
           already on the card. Publish them once; the next visit shows the
           progress and "继续下载" starts from the visible snapshot. */
        finishing=true;
        char partial[256],partial_error[192];
        if(folio_weread_cache_publish(writer.get(),partial,sizeof(partial),partial_error,sizeof(partial_error))){
            writer.reset();
            copy(book_path,partial);
            unsigned have=folio_weread_cache_chapter_count(book_path);
            portENTER_CRITICAL(&status_mux);status.downloaded=have;
            status.partial=have&&have<chapters.size();portEXIT_CRITICAL(&status_mux);
        }
        finishing=false;
        return;
    }
    char published[256];char publish_error[192];
    bool committed;
    {StageTimer phase("publish");committed=folio_weread_cache_publish(writer.get(),published,sizeof(published),publish_error,sizeof(publish_error));}
    writer.reset();
    bool cover_saved=false;
    if(committed){
        copy(book_path,published);
        unsigned have=folio_weread_cache_chapter_count(book_path);
        portENTER_CRITICAL(&status_mux);
        status.downloaded=have;status.partial=have&&have<chapters.size();
        portEXIT_CRITICAL(&status_mux);
        uint32_t new_position=0;
        if(restore && folio_weread_cache_cloud_to_local(book_path,&previous,&new_position,publish_error,sizeof(publish_error))){
            StorageLock lock;if(lock.held){previous_bookmark.position=new_position;previous_bookmark.book_revision=folio_weread_cache_revision(book_path);folio_weread_bookmark_save(book_path,&previous_bookmark);}
        }
        if(okay){publish(FOLIO_WR_WORK,"正文已保存，正在获取封面",true);cover_saved=fetch_cover(active_book);}
        if(access_pause!=AccessPause::None)return;
    }
    if(!okay){
        if(committed && folio_weread_cache_export(book_path,published,sizeof(published),publish_error,sizeof(publish_error)))copy(book_path,published);
        portENTER_CRITICAL(&status_mux);unsigned have=status.downloaded;portEXIT_CRITICAL(&status_mux);
        char stopped[256];
        snprintf(stopped,sizeof(stopped),"已保存 %u / %u 章。%s",have,(unsigned)chapters.size(),error_text);
        publish(FOLIO_WR_DOWNLOAD_ERROR,stopped);return;
    }
    if(!committed){publish(FOLIO_WR_DOWNLOAD_ERROR,publish_error);return;}
    publish(FOLIO_WR_WORK,"正在生成 EPUB",true);
    {StageTimer phase("export");
        if(!folio_weread_cache_export(book_path,published,sizeof(published),publish_error,sizeof(publish_error))){publish(FOLIO_WR_DOWNLOAD_ERROR,publish_error);return;}
    }
    copy(book_path,published);
    if(failed){
        char gap[256];
        snprintf(gap,sizeof(gap),"已保存 %u / %u 章。第 %u 章起有 %u 章暂未取得（%s），可稍后重试下载。",
            (unsigned)((end-first)-failed),(unsigned)(end-first),(unsigned)failed_first+1,failed,first_error);
        book_page(first/FOLIO_WR_PAGE_SIZE,gap);
        return;
    }
    book_page(first/FOLIO_WR_PAGE_SIZE,!images_complete?"正文已保存，部分插图未取得，可点「补插图」。":cover_saved?"下载已保存。现在可以离线阅读。":"正文已保存，封面暂未取得，重试下载可补取。");
}
static const Chapter* find_chapter(const char* uid) {
    for(const auto& chapter:chapters)if(chapter.uid==uid)return &chapter;
    return nullptr;
}
static bool verify_source(const folio_weread_position_t& anchor,Error* error) {
    const Chapter* chapter=find_chapter(anchor.chapter_uid);
    if(!chapter)return false;
    ChapterContent raw;if(!client.FetchChapter(active_book.id,*chapter,&raw,error))return false;
    return folio_weread_cache_matches_raw(&anchor,(const uint8_t*)raw.bytes.data(),raw.bytes.size(),
        raw.xhtml?FOLIO_WEREAD_XHTML:FOLIO_WEREAD_TEXT);
}
static uint32_t complete_cache_size() {
    std::vector<const char*> uids;
    uids.reserve(chapters.size());
    for(const auto& chapter:chapters)uids.push_back(chapter.uid.c_str());
    return folio_weread_cache_complete_size(book_path,uids.data(),uids.size());
}
static int book_percent(const folio_weread_position_t& anchor, uint32_t book_offset) {
    const Chapter* current=find_chapter(anchor.chapter_uid);
    if(!current || !anchor.text_size)return -1;
    uint64_t total=0,before=0;
    for(const auto& chapter:chapters){
        if(!chapter.has_word_count){total=0;break;}
        if(&chapter==current)before=total;
        total+=chapter.word_count;
    }
    if(!total){
        const uint32_t size=complete_cache_size();
        return size && book_offset<=size?(int)((uint64_t)book_offset*100/size):-1;
    }
    // Percent is a book-wide estimate. The chapter UID and UTF-16 offset remain exact.
    uint64_t within=(uint64_t)current->word_count*anchor.text_offset/anchor.text_size;
    return (int)((before+within)*100/total);
}
// Check both account-bound files. A corrupt duration ledger must never
// prevent independent position sync or import a pre-1.1 time commitment.
static bool load_duration(folio_weread_duration_t* out,folio_weread_bookmark_t* bookmark) {
    uint8_t owner[32];
    if(!book_path[0] || !owner_digest(owner) || chapters_owner!=client.AccountId() ||
       chapters_book!=active_book.id || cloud.book_id!=active_book.id)return false;
    StorageLock lock;
    return lock.held && folio_weread_bookmark_load(book_path,bookmark) &&
        folio_weread_bookmark_bind(bookmark,owner) &&
        folio_weread_duration_load(book_path,out) && folio_weread_duration_bind(out,owner);
}
static bool cloud_matches_local() {
    return cloud.has_offset && cloud.has_percent && cloud.has_reading_time &&
        cloud.chapter_uid==local_anchor.chapter_uid && cloud.chapter_offset==local_anchor.offset_utf16;
}
static auto time_receipt(const uint8_t owner[32]) {
    return std::find_if(time_receipts.begin(),time_receipts.end(),[&](const TimeReceipt& r){
        return r.initial.book_id==active_book.id && !memcmp(r.hold.owner,owner,32);
    });
}
// Position actions must not turn a previously observed conflict into a match
// by moving the remote bookmark back before the next manual progress check.
static void observe_time_context(const Progress& fresh) {
    if(time_receipts.empty())return;
    uint8_t owner[32];
    if(!owner_digest(owner))return;
    auto it=time_receipt(owner);
    if(it==time_receipts.end() || !it->hold.eligible)return;
    if(!fresh.SameTimeContext(it->initial) ||
       (fresh.reading_seconds!=it->hold.baseline && fresh.reading_seconds!=it->hold.baseline+it->hold.seconds))
        it->hold.eligible=false;
}
static uint32_t refresh_time_status(bool reconcile=false) {
    folio_weread_duration_t t{};
    folio_weread_bookmark_t bookmark{};
    const bool eligible=load_duration(&t,&bookmark) && folio_weread_cache_revision(book_path)!=0;
    const bool matched=cloud_matches_local();
    auto receipt=eligible?time_receipt(t.owner):time_receipts.end();
    uint32_t credited=0;
    if(reconcile && receipt!=time_receipts.end() && receipt->hold.eligible){
        StorageLock lock;
        if(lock.held)credited=folio_weread_duration_reconcile(book_path,receipt->initial.book_id.c_str(),&t,
            &receipt->hold,esp_timer_get_time(),cloud.SameTimeContext(receipt->initial),cloud.reading_seconds);
        if(credited){
            time_receipts.erase(receipt);
            receipt=time_receipts.end();
        }
    }
    const bool locked=receipt!=time_receipts.end();
    const bool recheck=locked && folio_weread_duration_can_check(&receipt->hold,esp_timer_get_time());
    portENTER_CRITICAL(&status_mux);
    status.time_available=eligible;
    status.time_enabled=eligible && t.enabled;
    status.pending_seconds=eligible?(uint32_t)std::min<uint64_t>(t.pending,UINT32_MAX):0;
    status.uncertain_seconds=eligible?(uint32_t)std::min<uint64_t>(t.uncertain,UINT32_MAX):0;
    status.cloud_time_available=cloud.has_reading_time;
    status.cloud_total_seconds=cloud.has_reading_time?cloud.reading_seconds:0;
    status.time_locked=locked;
    status.time_recheck=recheck;
    status.time_ready=status.time_enabled && !locked && t.pending && status.sync_local && matched;
    portEXIT_CRITICAL(&status_mux);
    return credited;
}
static void change_time_setting(bool enabled) {
    if(status.state!=FOLIO_WR_SYNC || selected==SIZE_MAX || !status.time_available)return;
    folio_weread_duration_t t{};
    folio_weread_bookmark_t bookmark{};
    if(!load_duration(&t,&bookmark) || !folio_weread_cache_revision(book_path)){
        fail("无法核对本书时长记录，请检查账号和 TF 卡。");return;
    }
    t.enabled=enabled;
    {
        StorageLock lock;
        if(!lock.held || !folio_weread_duration_save(book_path,&t)){
            fail("时长设置未保存，请检查 TF 卡。");return;
        }
    }
    refresh_time_status();
    publish(FOLIO_WR_SYNC,enabled?"已开启，仅记录今后的有效阅读。提交需手动确认。":
                                 "已关闭本书时长记录，保留之前的待提交时长。",false,FOLIO_WR_NOTICE_TIME);
}
// Quarantine only this chunk if either the reply or the durable receipt is lost.
static unsigned upload_time_chunk(folio_weread_duration_t& t, const Chapter& chapter) {
    Error error;
    // Allocate before persisting the intent. Never allocate a lock after a POST.
    time_receipts.push_back({cloud,{}});
    auto& receipt=time_receipts.back();
    memcpy(receipt.hold.owner,t.owner,sizeof(t.owner));
    {
        StorageLock lock;
        if(!lock.held || !folio_weread_duration_begin(book_path,&t)){
            time_receipts.pop_back();
            fail("无法安全保存时长提交记录，未发送请求。");return 0;
        }
    }
    const unsigned seconds=t.inflight;
    Progress readback;
    bool acknowledged=false;
    const int64_t started=esp_timer_get_time();
    const auto result=client.SubmitReadingTime(active_book.id,chapter,cloud,seconds,&readback,&error,&acknowledged);
    const auto outcome=result==Submission::Confirmed?FOLIO_WR_TIME_ACCEPTED:
        result==Submission::Rejected?FOLIO_WR_TIME_REJECTED:FOLIO_WR_TIME_UNKNOWN;
    bool saved=false;
    {
        StorageLock lock;
        saved=lock.held && folio_weread_duration_finish(book_path,&t,outcome);
    }
    if(saved && result!=Submission::Unknown)time_receipts.pop_back();
    else if(saved){
        const bool unchanged=readback.SameTimeContext(cloud) && readback.reading_seconds==cloud.reading_seconds;
        folio_weread_duration_hold(&receipt.hold,&t,started,cloud.reading_seconds,seconds,acknowledged,unchanged);
    }
    if(pause_reason(error)!=AccessPause::None){fail(error);return 0;}
    if(!saved){fail("本次时长结果未能保存，已隔离待核实记录。");return 0;}
    if(result==Submission::Rejected){fail(error);return 0;}
    if(result!=Submission::Confirmed){
        // The preview and its position may now be stale. Only allow a new GET.
        fail(folio_weread_duration_can_check(&receipt.hold,esp_timer_get_time())?
            "已收到回执，累计时长暂未增加。提交后两分钟内可重新核对，不会重发。":
            "云端未能核实这笔时长，已隔离且不会重发。请在手机核对。");return 0;
    }
    cloud=std::move(readback);
    return seconds;
}

static void upload_time(size_t requested) {
    retry_task=RetryTask::Sync;
    if(status.state!=FOLIO_WR_SYNC || selected==SIZE_MAX || !status.time_available)return;
    folio_weread_duration_t t{};
    folio_weread_bookmark_t bookmark{};
    if(!load_duration(&t,&bookmark)){
        fail("账号不一致或记录损坏，未提交时长。");return;
    }
    if(time_receipt(t.owner)!=time_receipts.end()){
        refresh_time_status();
        publish(FOLIO_WR_SYNC,status.time_recheck?"上次提交待核对，请重新查询本书累计时长。":
            "上次提交未核实，本次登录不再上传本书时长。",false,FOLIO_WR_NOTICE_TIME);
        return;
    }
    if(!t.enabled || !t.pending || !status.time_ready || !cloud_matches_local()){
        refresh_time_status();
        publish(FOLIO_WR_SYNC,!t.enabled?"本书未开启时长记录。":!t.pending?"没有新增阅读时长。":
            !cloud.has_reading_time || !cloud.has_percent?"云端未返回完整进度和时长，已保留待提交记录。":
            "请先手动同步阅读位置，确认两端一致后再提交时长。",false,FOLIO_WR_NOTICE_TIME);
        return;
    }
    // Zero selects the single-write action. Never expand a stale confirmation.
    const unsigned limit=folio_weread_duration_batch(t.pending);
    if(status.pending_seconds!=std::min<uint64_t>(t.pending,UINT32_MAX) ||
       (requested && (requested<=FOLIO_WR_TIME_CHUNK || requested!=limit))){
        fail("待传时长已变化，请重新核对。");return;
    }
    const unsigned total=requested?limit:folio_weread_duration_chunk(t.pending);
    if(!connected())return;
    work("正在核对本书阅读位置与云端时长");
    folio_weread_position_t current{};
    char message[192]{};
    if(!bookmark.book_revision || bookmark.book_revision!=folio_weread_cache_revision(book_path) ||
       !folio_weread_cache_local_to_cloud(book_path,bookmark.position,&current,message,sizeof(message)) ||
       active_book.id!=current.book_id || cloud.chapter_uid!=current.chapter_uid ||
       cloud.chapter_offset!=current.offset_utf16){
        fail("本机阅读位置已变化，请重新核对。");return;
    }
    Error error;
    const Chapter* chapter=find_chapter(current.chapter_uid);
    if(!chapter || !verify_source(current,&error)){
        if(error.code!=ErrorCode::None)fail(error);else fail("正文版本已变化，请重新核对。");
        return;
    }
    if(cancelled(nullptr))return;
    // Only the worker can change this book while the confirmation is active.
    // SubmitReadingTime obtains a fresh position and counter before every POST.
    unsigned done=0;
    while(done<total){
        if(cancelled(nullptr))return;
        const unsigned seconds=upload_time_chunk(t,*chapter);
        if(!seconds)return;
        done+=seconds;
        if(done==total)break;

        // Space successful writes. Do not hold the SD lock while waiting.
        snprintf(message,sizeof(message),"已核对 %u / %u 秒。约 30 秒后上传下一段。取消后，未上传的时间会保留在本机。",done,total);
        work(message);
        const int64_t next=esp_timer_get_time()+INT64_C(1000000)*FOLIO_WR_TIME_CHUNK;
        while(esp_timer_get_time()<next){
            if(cancelled(nullptr))return;
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if(cancelled(nullptr) || !connected())return;
        snprintf(message,sizeof(message),"已核对 %u / %u 秒，正在核对下一段。",done,total);
        work(message);
    }
    refresh_time_status();
    snprintf(message,sizeof(message),"已读回本书累计时长，增加 %u 秒。",done);
    publish(FOLIO_WR_SYNC,message,false,FOLIO_WR_NOTICE_TIME);
}
static void check_sync() {
    retry_task=RetryTask::Sync;
    if(selected==SIZE_MAX || !connected())return;
    work("正在核对云端位置与正文版本");
    portENTER_CRITICAL(&status_mux);status.sync_local=status.sync_cloud=false;portEXIT_CRITICAL(&status_mux);
    Error error;char message[192]{};folio_weread_bookmark_t t{};
    if(!client.FetchProgress(active_book.id,&cloud,&error)){fail(error);return;}
    observe_time_context(cloud);
    login_required=false;
    bool owned=load_bookmark(&t,true);
    bool local=owned && t.book_revision && t.book_revision==folio_weread_cache_revision(book_path) &&
        folio_weread_cache_local_to_cloud(book_path,t.position,&local_anchor,message,sizeof(message));
    local_percent=local?book_percent(local_anchor,t.position):-1;
    local=local_percent>=0;

    cloud_anchor={};copy(cloud_anchor.book_id,active_book.id.c_str());copy(cloud_anchor.chapter_uid,cloud.chapter_uid.c_str());
    cloud_anchor.offset_utf16=cloud.chapter_offset;
    bool remote=cloud.has_offset && folio_weread_cache_cloud_to_local(book_path,&cloud_anchor,&cloud_byte,message,sizeof(message));
    if(remote){remote=folio_weread_cache_local_to_cloud(book_path,cloud_byte,&cloud_anchor,message,sizeof(message));}
    char local_text[128],cloud_text[128];
    const Chapter* lc=local?find_chapter(local_anchor.chapter_uid):nullptr;
    const Chapter* cc=find_chapter(cloud.chapter_uid.c_str());
    local=local && lc;
    if(local)snprintf(local_text,sizeof(local_text),"%s · 约 %d%%",lc->title.c_str(),local_percent);
    else copy(local_text,"请先打开本地书籍阅读，或重新下载正文。");
    if(cloud.has_offset && !cloud.has_percent)copy(cloud_text,cc?cc->title.c_str():"云端章节");
    else if(cloud.has_offset)snprintf(cloud_text,sizeof(cloud_text),"%s · %d%%",cc?cc->title.c_str():"云端章节",cloud.percent);
    else copy(cloud_text,cloud.empty_web_record?"本书还没有网页版阅读位置。":"云端暂时没有可核对的阅读位置。");
    portENTER_CRITICAL(&status_mux);status.sync_local=local && (cloud.has_offset || cloud.empty_web_record);status.sync_cloud=remote && owned;
    copy(status.local_position,local_text);copy(status.cloud_position,cloud_text);portEXIT_CRITICAL(&status_mux);
    const uint32_t credited=refresh_time_status(true);
    if(credited){
        snprintf(message,sizeof(message),"已核对先前的提交，本书累计增加 %u 秒。",(unsigned)credited);
        publish(FOLIO_WR_SYNC,message,false,FOLIO_WR_NOTICE_TIME);
        return;
    }
    publish(FOLIO_WR_SYNC,cloud.empty_web_record && local?"可用本机位置建立首次云端进度。":
        !owned?"无法读取本账号的本机进度，请检查账号与 TF 卡。":
        local && remote?"请选择要使用的阅读位置。":!local?"请先打开已下载章节阅读。目录缺少字数时，上传需完整下载。":
        "仅开放可精确定位的位置，确认时核对正文版本。");
}
static void open_requested_sync() {
    retry_task=RetryTask::Sync; // A local cache error after QR confirmation must retry the preview.
    char id[64],title[160],author[96],error[192];
    if(!folio_weread_cache_book_id(requested_sync_path,id,sizeof(id)) ||
       !folio_weread_cache_metadata(requested_sync_path,title,sizeof(title),author,sizeof(author),error,sizeof(error))){
        fail("这本书没有可同步的微信读书记录，请重新下载。");return;
    }
    Book book;book.id=id;book.title=title;book.author=author;
    reset_shelf();direct_book=true;active_book=std::move(book);
    choose_book(0,true);
    if(status.state==FOLIO_WR_BOOK && !stopping)check_sync();
}
static bool fresh_preview() {
    Progress latest;Error error;
    if(!client.FetchProgress(active_book.id,&latest,&error)){fail(error);return false;}
    observe_time_context(latest);
    if(!latest.SamePosition(cloud)){fail("云端进度已发生变化，请重新核对后同步。");return false;}
    cloud=std::move(latest);return true;
}
static void show_uploaded_position(const Chapter& chapter) {
    cloud_anchor=local_anchor;
    char location[128];
    if(!cloud.has_percent)copy(location,chapter.title.c_str());
    else snprintf(location,sizeof(location),"%s · %d%%",chapter.title.c_str(),cloud.percent);
    portENTER_CRITICAL(&status_mux);
    copy(status.cloud_position,location);status.sync_cloud=true;
    portEXIT_CRITICAL(&status_mux);
}
static void use_cloud() {
    bool valid;portENTER_CRITICAL(&status_mux);valid=status.sync_cloud;portEXIT_CRITICAL(&status_mux);
    if(!valid || selected==SIZE_MAX || !connected())return;
    work("正在确认云端阅读位置");Error error;char message[192];uint32_t position;
    if(!verify_source(cloud_anchor,&error)){if(error.code!=ErrorCode::None)fail(error);else fail("正文已变化，请重新下载并核对。");return;}
    if(!folio_weread_cache_cloud_to_local(book_path,&cloud_anchor,&position,message,sizeof(message))){fail("正文已变化或无法定位，请重新下载并核对。");return;}
    if(!fresh_preview())return;
    folio_weread_bookmark_t t{};
    if(!load_bookmark(&t,true)){fail("阅读记录属于其他账号或已损坏，未覆盖本地记录。");return;}
    t.book_revision=folio_weread_cache_revision(book_path);
    if(!t.book_revision){fail("无法核对本地正文，请检查 TF 卡。");return;}
    t.position=position;t.percent=cloud.percent;
    {
        StorageLock lock;
        if(!lock.held || !folio_weread_bookmark_save(book_path,&t)){fail("云端阅读记录未能保存，请检查 TF 卡。");return;}
    }
    portENTER_CRITICAL(&status_mux);copy(open_path,book_path);open_byte=position;portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_BOOK,"已下载云端位置，即将继续阅读。");
}
static void upload_position() {
    bool valid;portENTER_CRITICAL(&status_mux);valid=status.sync_local;portEXIT_CRITICAL(&status_mux);
    if(!valid || selected==SIZE_MAX || !connected())return;
    work("正在上传本机位置并读回核对");
    folio_weread_bookmark_t t;Error error;
    if(!load_bookmark(&t,true)){fail("记录损坏或属于其他账号，已停止上传。");return;}
    if(t.book_revision!=folio_weread_cache_revision(book_path)){fail("正文版本已变化，请重新下载并核对。");return;}
    if(!verify_source(local_anchor,&error)){if(error.code!=ErrorCode::None)fail(error);else fail("正文版本已变化，请重新下载并核对。");return;}
    const Chapter* chapter=find_chapter(local_anchor.chapter_uid);if(!chapter){fail("未找到对应章节。");return;}
    Progress readback;
    Submission result=client.WritePosition(active_book.id,*chapter,local_anchor.offset_utf16,local_percent,&readback,&error,&cloud);
    if(result!=Submission::Rejected)observe_time_context(readback);
    if(result==Submission::Confirmed){
        cloud=std::move(readback);
        show_uploaded_position(*chapter);
        refresh_time_status();
        publish(FOLIO_WR_SYNC,"已读回微信读书位置，与本机一致。");
    }else if(pause_reason(error)!=AccessPause::None)fail(error);
    else if(result==Submission::Unknown)book_page(0,"位置提交结果未知，请重新查询后再决定。");
    else if(error.code==ErrorCode::Conflict)fail(error);
    else book_page(0,error.message);
}
#include "folio_wr_search.inc"
#include "folio_wr_note_sync.inc"
static void execute(const Command& command) {
    if (access_pause != AccessPause::None) {
        if (command.action != FOLIO_WR_RESUME) { show_access_pause(); return; }
        if (retry_after_utc && std::time(nullptr) < retry_after_utc) {
            publish(FOLIO_WR_PAUSED,"平台指定的等待时间尚未结束。请稍后手动恢复。");
            return;
        }
        // A server-rejected session must not be resurrected if the next QR is
        // cancelled or power is lost between clearing the pause and confirmation.
        if (access_pause == AccessPause::Expired) {
            if (!EraseSession()) { publish(FOLIO_WR_PAUSED,"失效登录未能清除，账号访问仍已暂停。"); return; }
            client.Logout();
        } else if (!client.LoggedIn() && !restore_login()) {
            show_access_pause();
            return;
        }
        if (!SaveAccessPause(AccessPause::None, 0)) {
            publish(FOLIO_WR_PAUSED,"无法保存恢复状态，账号访问仍已暂停。");
            return;
        }
        retry_after_utc = 0;
        const bool needs_login = access_pause == AccessPause::Expired || !client.LoggedIn();
        access_pause = AccessPause::None;
        login_required = false;
        if (needs_login) begin_login();
        else if (requested_sync_path[0]) open_requested_sync();
        else fetch_shelf();
        return;
    }
    if (command.restarted_station) client.Disconnect();
    switch(command.action){
        case FOLIO_WR_RETRY:
            // Never resubmit writes, OTPs or login confirmations after an
            // unknown result. Those failures return to a read-only preview.
            if(!client.LoggedIn()){begin_login();break;}
            if(retry_task==RetryTask::Book){
                bool sync=retry_sync_only;choose_book(retry_book,sync);
                if(sync && status.state==FOLIO_WR_BOOK)check_sync();
            }
            else if(retry_task==RetryTask::Sync){if(requested_sync_path[0])open_requested_sync();else check_sync();}
            else if(retry_task==RetryTask::Login)begin_login();
            else if(retry_task==RetryTask::Search)retry_store();
            else fetch_shelf();
            break;
        case FOLIO_WR_REFRESH:if(requested_sync_path[0])open_requested_sync();else fetch_shelf();break;
        case FOLIO_WR_RETURN_SHELF:
            // Back navigation uses the loaded list; only Refresh requests it again.
            retry_task=RetryTask::Shelf;
            result_page(selected == SIZE_MAX ? 0 : selected/FOLIO_WR_PAGE_SIZE);
            break;
        case FOLIO_WR_NEW_QR:case FOLIO_WR_RELOGIN:begin_login();break;
        case FOLIO_WR_SUBMIT_OTP:poll_login(command.value);break;
        case FOLIO_WR_SELECT_BOOK:select_result(command.index);break;
        case FOLIO_WR_SEARCH:
            if(command.index && command.value[0])search_store(command.value,command.index);
            else search_shelf(command.value);
            break;
        case FOLIO_WR_SEARCH_MORE:more_store();break;
        case FOLIO_WR_PULL_NOTES:sync_notes(nullptr);break;
        case FOLIO_WR_PUSH_NOTE:sync_notes(command.value);break;
        case FOLIO_WR_PAGE:{folio_weread_state_t state;portENTER_CRITICAL(&status_mux);state=status.state;portEXIT_CRITICAL(&status_mux);
            if(state==FOLIO_WR_SHELF)result_page(command.index);else if(state==FOLIO_WR_BOOK)book_page(command.index);break;}
        case FOLIO_WR_DOWNLOAD_CHAPTER:download(command.index,false);break;
        case FOLIO_WR_DOWNLOAD_ALL:download(0,true);break;
        case FOLIO_WR_REPAIR_IMAGES:repair_images(command.index);break;
        case FOLIO_WR_RETRY_DOWNLOAD:
            if (status.state==FOLIO_WR_DOWNLOAD_ERROR) {
                if (download_action==FOLIO_WR_REPAIR_IMAGES) repair_images(download_first);
                else download(download_first,download_action==FOLIO_WR_DOWNLOAD_ALL);
            }
            break;
        case FOLIO_WR_RETURN_TOC:
            if(status.state==FOLIO_WR_DOWNLOAD_ERROR)book_page(download_first/FOLIO_WR_PAGE_SIZE);
            break;
        case FOLIO_WR_CHECK_SYNC:check_sync();break;
        case FOLIO_WR_USE_CLOUD:use_cloud();break;
        case FOLIO_WR_UPLOAD_POSITION:upload_position();break;
        case FOLIO_WR_ENABLE_TIME:change_time_setting(true);break;
        case FOLIO_WR_DISABLE_TIME:change_time_setting(false);break;
        case FOLIO_WR_UPLOAD_TIME:upload_time(command.index);break;
        case FOLIO_WR_LOGOUT:
            if(!EraseSession()){fail("退出未完成，登录记录未能清除，请重试。");break;}
            clear_time_receipts();
            session_loaded=true;login_required=false;shelf_cached=false;requested_sync_path[0]=0;client.Logout();reset_shelf();chapters.clear();chapters_book.clear();chapters_owner.clear();selected=SIZE_MAX;book_path[0]=0;
            /* The cached shelf belongs to the account that just left. */
            forget_shelf_files();
            portENTER_CRITICAL(&status_mux);status.qr_url[0]=status.local_path[0]=open_path[0]=0;status.can_read=false;status.item_count=status.count=0;portEXIT_CRITICAL(&status_mux);
            publish(FOLIO_WR_OFF,"已退出并清除设备登录记录，离线书籍仍保留。");break;
        case FOLIO_WR_CANCEL:stopping=true;break;
        case FOLIO_WR_RESUME:break;
    }
}
static void worker(void*) {
    worker_task=xTaskGetCurrentTaskHandle();client.SetCancelCheck({cancelled,nullptr});
    try {
        // A restored shelf is immediately usable. Refresh is explicit, never
        // an in-flight background request that blocks the next selected book.
        bool cached=access_pause==AccessPause::None && client.LoggedIn() && !login_required && !requested_sync_path[0] && shelf_load(&shelf);
        if(access_pause!=AccessPause::None)show_access_pause();
        else if(cached){shelf_cached=true;shelf_page(0);}
        else {
            int64_t deadline=esp_timer_get_time()+INT64_C(30000000);bool ready=false;
            while(!cancelled(nullptr) && esp_timer_get_time()<deadline){
                folio_network_status_t net;folio_network_get_status(&net);
                if(net.connected){ready=true;break;}
                if(!net.connecting){fail(net.message[0]?net.message:"Wi-Fi 连接已停止，请重新连接。");break;}
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            if(ready && !cancelled(nullptr)){
                if(client.LoggedIn()){if(requested_sync_path[0])open_requested_sync();else fetch_shelf();}
                else begin_login();
            }
            else if(!cancelled(nullptr) && esp_timer_get_time()>=deadline)fail("Wi-Fi 连接超时，请返回网络设置重试。");
        }
        int64_t next_poll=0;
        while(!stopping){
            if(relogin_requested.exchange(false)){
                xQueueReset(commands);execute({FOLIO_WR_RELOGIN,0,{}});
            }
            Command command{};
            if(xQueueReceive(commands,&command,pdMS_TO_TICKS(150))==pdTRUE){
                execute(command);if(!stopping && access_pause==AccessPause::None)persist_login();memset(command.value,0,sizeof(command.value));
                portENTER_CRITICAL(&status_mux);
                if(status.busy){status.busy=false;++status.revision;}
                portEXIT_CRITICAL(&status_mux);
            }else idle_covers();
            folio_weread_state_t state;portENTER_CRITICAL(&status_mux);state=status.state;portEXIT_CRITICAL(&status_mux);
            if(state==FOLIO_WR_LOGIN && esp_timer_get_time()>=next_poll){poll_login(nullptr);next_poll=esp_timer_get_time()+INT64_C(2000000);}
        }
    }catch(const std::bad_alloc&){fail("内存不足，请更换较小字体或分章下载后重试。");}
     catch(...){fail("操作已停止，请重新打开微信读书。");}
    if(access_pause==AccessPause::None)persist_login();
    client.Disconnect();
    reset_shelf();std::vector<Chapter>().swap(chapters);chapters_book.clear();chapters_owner.clear();selected=SIZE_MAX;
    portENTER_CRITICAL(&status_mux);status.running=status.busy=false;++status.revision;portEXIT_CRITICAL(&status_mux);
    worker_task=nullptr;worker_alive=false;vTaskDelete(nullptr);
}
} // namespace

// Overrides the weak no-op in folio_weread_export.inc. The UI polls at 500 ms
// and repaints are expensive, so report at most every 2 s and always the last.
extern "C" void folio_weread_export_progress(size_t done,size_t total) {
    static int64_t next;
    if(!total)return;
    int64_t now=esp_timer_get_time();
    if(done<total && now<next)return;
    next=now+INT64_C(2000000);
    char stage[128];
    snprintf(stage,sizeof(stage),"正在生成 EPUB（%u / %u 章）",(unsigned)done,(unsigned)total);
    publish(FOLIO_WR_WORK,stage,true);
}

extern "C" bool folio_weread_busy(void) {
    portENTER_CRITICAL(&status_mux);
    bool busy=status.busy;
    portEXIT_CRITICAL(&status_mux);
    return busy;
}

static bool start_service(const char* sync_path,char* error,size_t cap) {
    if(cap && error)error[0]=0;
    if(worker_alive){if(stopping){if(cap && error)snprintf(error,cap,"正在关闭连接，请稍候。");return false;}return true;}
    copy(requested_sync_path,sync_path);retry_task=sync_path?RetryTask::Sync:RetryTask::Shelf;
    // No worker is active here. Restore before attempting Wi-Fi so a temporary
    // network failure still shows the saved login, rather than asking for QR.
    if(access_pause==AccessPause::None && !LoadAccessPause(&access_pause, &retry_after_utc)){
        fail("无法读取账号暂停状态，已停止访问。");
        if(cap && error)snprintf(error,cap,"无法读取账号暂停状态，已停止访问。");
        return false;
    }
    if(!restore_login()){
        if(cap&&error){portENTER_CRITICAL(&status_mux);snprintf(error,cap,"%s",status.message);portEXIT_CRITICAL(&status_mux);}
        return false;
    }
    if(!folio_weread_flush()){fail("阅读记录未能保存，请检查 TF 卡。");if(cap && error)snprintf(error,cap,"阅读记录未能保存，请检查 TF 卡。");return false;}
    record_loaded=false;record_path[0]=0;record_error=false;duration_cache={};
    char message[192];
    if(!folio_network_start_station(message,sizeof(message))){publish(FOLIO_WR_OFF,message);if(cap && error)snprintf(error,cap,"%s",message);return false;}
    if(!commands)commands=xQueueCreate(1,sizeof(Command));
    if(!commands){folio_network_stop();if(cap && error)snprintf(error,cap,"内存不足，无法启动联网任务。");return false;}
    xQueueReset(commands);stopping=false;relogin_requested=false;worker_alive=true;
    portENTER_CRITICAL(&status_mux);status.running=true;status.qr_url[0]=open_path[0]=0;status.completed=status.total=0;copy(status.title,"微信读书");portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_CONNECTING,"正在连接 Wi-Fi",true);
    if(xTaskCreate(worker,"folio_weread",16384,nullptr,3,nullptr)!=pdPASS){worker_alive=false;folio_network_stop();fail("内存不足，无法启动联网任务。");return false;}
    return true;
}
extern "C" bool folio_weread_start(char* error,size_t cap) {return start_service(nullptr,error,cap);}
extern "C" bool folio_weread_start_sync(const char* path,char* error,size_t cap) {
    if(worker_alive){if(error && cap)snprintf(error,cap,"请先关闭当前微信读书任务。");return false;}
    char id[64];
    if(!path || !folio_weread_cache_book_id(path,id,sizeof(id))){
        fail("仅微信读书下载的书籍支持云端同步。");
        if(error && cap)snprintf(error,cap,"仅微信读书下载的书籍支持云端同步。");
        return false;
    }
    return start_service(path,error,cap);
}
extern "C" bool folio_weread_stop(void) {
    stopping=true;
    if(worker_alive)return false;
    bool okay=folio_network_stop();
    if(okay){portENTER_CRITICAL(&status_mux);status.running=status.busy=false;portEXIT_CRITICAL(&status_mux);}
    return okay;
}
extern "C" bool folio_weread_io_cancelled(void) {
    return cancelled(nullptr) && !finishing.load() && worker_task.load()==xTaskGetCurrentTaskHandle();
}
extern "C" void folio_weread_get_status(folio_weread_status_t* out) {
    if(!out)return;
    portENTER_CRITICAL(&status_mux);*out=status;portEXIT_CRITICAL(&status_mux);
}
extern "C" bool folio_weread_command(folio_weread_action_t action,size_t index,const char* value) {
    if(action==FOLIO_WR_CANCEL){stopping=true;return true;}
    if(!worker_alive || stopping || !commands)return false;
    portENTER_CRITICAL(&status_mux);bool paused=status.state==FOLIO_WR_PAUSED;portEXIT_CRITICAL(&status_mux);
    if(paused && action!=FOLIO_WR_RESUME)return false;
    if(action==FOLIO_WR_RELOGIN || action==FOLIO_WR_NEW_QR){relogin_requested=true;return true;}
    portENTER_CRITICAL(&status_mux);
    bool busy=status.busy;
    bool can_connect=status.running && !status.login_required && !paused;
    bool time_action=action==FOLIO_WR_ENABLE_TIME || action==FOLIO_WR_DISABLE_TIME || action==FOLIO_WR_UPLOAD_TIME;
    bool allow_time=status.state==FOLIO_WR_SYNC && status.time_available && status.logged_in &&
        (action!=FOLIO_WR_UPLOAD_TIME || status.time_ready);
    portEXIT_CRITICAL(&status_mux);
    if(busy || (time_action && !allow_time))return false;
    Command command{action,index,{0}};copy(command.value,value);
    // STA lifecycle belongs to the UI thread. Only an explicit user action
    // can bring it back. Local navigation and paused accounts stay idle.
    bool downloading = action==FOLIO_WR_DOWNLOAD_CHAPTER || action==FOLIO_WR_DOWNLOAD_ALL ||
                       action==FOLIO_WR_REPAIR_IMAGES || action==FOLIO_WR_RETRY_DOWNLOAD;
    if (can_connect && ((action==FOLIO_WR_SEARCH && index && command.value[0]) ||
                        action==FOLIO_WR_SEARCH_MORE || action==FOLIO_WR_PULL_NOTES ||
                        action==FOLIO_WR_PUSH_NOTE || downloading || action==FOLIO_WR_REFRESH || action==FOLIO_WR_RETRY ||
                        action==FOLIO_WR_SELECT_BOOK || action==FOLIO_WR_UPLOAD_TIME || action==FOLIO_WR_CHECK_SYNC)) {
        folio_network_status_t net;
        folio_network_get_status(&net);
        if (!net.connected && !net.connecting) {
            char message[192];
            bool local_repair = action == FOLIO_WR_REPAIR_IMAGES ||
                (action == FOLIO_WR_RETRY_DOWNLOAD && download_action == FOLIO_WR_REPAIR_IMAGES);
            bool started = folio_network_start_station(message,sizeof(message));
            if (!started && !local_repair) {
                portENTER_CRITICAL(&status_mux);
                if (downloading && action != FOLIO_WR_RETRY_DOWNLOAD) {
                    download_action = action;
                    download_first = index;
                }
                status.state=downloading?FOLIO_WR_DOWNLOAD_ERROR:FOLIO_WR_ERROR;copy(status.message,message);++status.revision;
                portEXIT_CRITICAL(&status_mux);
                return false;
            }
            command.restarted_station=started;
        }
    }
    portENTER_CRITICAL(&status_mux);status.busy=true;
    if(downloading){
        status.completed=status.total=0;
        copy(status.message,action==FOLIO_WR_REPAIR_IMAGES?"正在核对已下载的章节":"正在准备下载，可返回取消");
    }
    if(action==FOLIO_WR_UPLOAD_TIME){
        status.completed=status.total=0;
        copy(status.message,"正在核对本书云端时长");
    }
    if(action==FOLIO_WR_UPLOAD_POSITION){
        status.completed=status.total=0;
        copy(status.message,"正在核对本机和微信读书进度");
    }
    ++status.revision;portEXIT_CRITICAL(&status_mux);
    if(xQueueSend(commands,&command,0)!=pdTRUE){portENTER_CRITICAL(&status_mux);status.busy=false;++status.revision;portEXIT_CRITICAL(&status_mux);return false;}
    return true;
}
extern "C" bool folio_weread_note_owner(uint8_t owner[32]) {
    return owner && !worker_alive && reader_owner_digest(owner);
}
static bool flush_duration() {
    if(!duration_cache.dirty)return true;
    StorageLock lock;
    if(!lock.held || !folio_weread_duration_save(duration_cache.identity,&duration_cache.value))return false;
    duration_cache.dirty=false;
    return true;
}
extern "C" void folio_weread_record_time(const char* path,uint64_t seconds) {
    if(worker_alive || !seconds || !path || !*path || strlen(path)>=sizeof(duration_cache.source))return;
    if(strcmp(path,duration_cache.source)){
        if(!flush_duration())return;
        StorageLock lock;
        if(!lock.held)return;
        duration_cache={};
        copy(duration_cache.source,path);
        if(!folio_wr_identity(path,duration_cache.identity,sizeof(duration_cache.identity)))return;
        auto& t=duration_cache.value;
        uint8_t owner[32];
        folio_weread_bookmark_t bookmark{};
        duration_cache.active=folio_weread_duration_load(duration_cache.identity,&t) && t.enabled &&
            reader_owner_digest(owner) && !memcmp(t.owner,owner,sizeof(owner)) &&
            folio_weread_bookmark_load(duration_cache.identity,&bookmark) &&
            folio_weread_bookmark_bind(&bookmark,owner) && folio_weread_cache_revision(duration_cache.identity);
    }
    if(!duration_cache.active)return;
    folio_weread_duration_add(&duration_cache.value,seconds);
    duration_cache.dirty=true;
}
extern "C" bool folio_weread_flush(void) {
    const bool time_saved=flush_duration();
    if(record_error)return false;
    if(!record_loaded || !record_dirty)return time_saved;
    StorageLock lock;if(!lock.held || !folio_weread_bookmark_save(record_path,&record))return false;
    record_dirty=false;return time_saved;
}
extern "C" void folio_weread_forget_card(void) {
    clear_time_receipts();
    duration_cache={};
    record_path[0]=0;
    record={};
    record_loaded=record_dirty=record_error=false;
    portENTER_CRITICAL(&status_mux);
    open_path[0]=status.local_path[0]=0;
    clear_time_status_locked();
    portEXIT_CRITICAL(&status_mux);
}
// A public EPUB can be copied without its sync cache. Only proven absence is
// ordinary reading; existing ledgers, unsafe paths and I/O errors stay fail-closed.
static bool missing_sync_cache(const char* path) {
    char hidden[256],legacy[288];struct stat info;
    if(!folio_wr_aux(path,"",hidden,sizeof(hidden)))return false;
    for(char slot:{'a','b'}){
        int n=snprintf(legacy,sizeof(legacy),"%s.wrt.%c",path,slot);
        if(n<=0 || (size_t)n>=sizeof(legacy) || !folio_storage_validate_parent(legacy,nullptr,0) ||
           stat(legacy,&info)==0 || errno!=ENOENT)return false;
    }
    // Check each component so missing parents are safe, but links and non-directory
    // components cannot masquerade as an absent cache (the last slash is included).
    for(char* end=hidden+strlen(FOLIO_SD_ROOT)+1;(end=strchr(end,'/'))!=nullptr;++end){
        *end=0;
        bool safe=folio_storage_validate_parent(hidden,nullptr,0);
        bool missing=safe && stat(hidden,&info)!=0 && errno==ENOENT;
        *end='/';
        if(!safe)return false;
        if(missing)return true;
    }
    return false;
}
extern "C" void folio_weread_record(const char* path,uint32_t byte,uint32_t percent) {
    if(worker_alive || !path)return;
    const char* source=path;
    char stable[256];if(folio_wr_identity(path,stable,sizeof(stable)))path=stable;
    if(strlen(path)<4 || strcmp(path+strlen(path)-4,".wrb"))return;
    if(strcmp(path,record_path)){
        if(!folio_weread_flush())return;
        StorageLock lock;if(!lock.held)return;
        if(strcmp(source,path) && missing_sync_cache(path))return;
        copy(record_path,path);record_loaded=folio_weread_bookmark_load(path,&record);record_error=!record_loaded;
        if(!record_loaded)return;
        uint64_t revision=folio_weread_cache_revision(path);
        record_dirty=revision!=record.book_revision;
        record.book_revision=revision;
    }
    if(!record_loaded)return;
    percent=std::min<uint32_t>(percent,100);
    if(record.position!=byte || record.percent!=percent)record_dirty=true;
    record.position=byte;record.percent=percent;
    if(!record.book_revision){
        record.book_revision=folio_weread_cache_revision(path);
        if(record.book_revision)record_dirty=true;
    }

}
extern "C" bool folio_weread_take_open(char* path,size_t cap,uint32_t* position) {
    if(!path || !cap || !position)return false;
    portENTER_CRITICAL(&status_mux);bool ready=open_path[0]!=0;
    if(ready){snprintf(path,cap,"%s",open_path);*position=open_byte;open_path[0]=0;}
    portEXIT_CRITICAL(&status_mux);return ready;
}
extern "C" bool folio_weread_local_position(const char* path,uint32_t* position) {
    if(!path || !position)return false;
    StorageLock lock;folio_weread_bookmark_t t{};
    if(!lock.held || !folio_weread_bookmark_load(path,&t) || !t.book_revision || t.book_revision!=folio_weread_cache_revision(path))return false;
    *position=t.position;return true;
}
