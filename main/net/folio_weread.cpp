#include "folio_weread.h"
#include "folio_weread_time.h"
#include "../book/folio_weread_paths.h"
#include "weread/folio_weread_client.h"
#include "weread/folio_weread_crypto.h"
#include "weread/folio_weread_session.h"
extern "C" {
#include "folio_network.h"
#include "folio_storage.h"
#include "folio_catalog.h"
#include "folio_weread_cache.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "psa/crypto.h"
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
static void reset_shelf() {
    shelf = {}; matches = {}; shelf_query[0] = 0;
    direct_book = false; active_book = {};
}
static const std::vector<uint16_t>& visible_books() {
    return *shelf_query ? matches : shelf.order;
}
static bool read_slot(FILE* file, size_t slot, Book* book) {
    return slot < shelf.offsets.size() && !fseek(file, shelf.offsets[slot], SEEK_SET) &&
           read_record(file, shelf.legacy, book, nullptr);
}
struct Command { folio_weread_action_t action; size_t index; char value[FOLIO_CATALOG_QUERY_CAP]; };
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
static std::atomic<bool> stopping{false}, worker_alive{false};
static std::atomic<TaskHandle_t> worker_task{nullptr};
static QueueHandle_t commands;
static Client client;
static QrSession qr;
static int64_t qr_started;

static std::vector<Chapter> chapters;
static size_t selected=SIZE_MAX;
static size_t download_first;
static bool download_all;
static Progress cloud;
static folio_weread_position_t local_anchor{},cloud_anchor{};
static int local_percent;
static uint32_t cloud_byte;
static bool cloud_position_ready;
static char book_path[256],open_path[256],requested_sync_path[256];
static bool login_required, shelf_cached;
static AccessPause access_pause = AccessPause::None;
static uint32_t retry_after_utc;
static std::string chapters_book, chapters_owner;
static int64_t chapters_fetched;
enum class RetryTask { Shelf, Book, Sync, Login };
static RetryTask retry_task=RetryTask::Shelf;
static size_t retry_book=SIZE_MAX;
static bool retry_sync_only;
static std::atomic<bool> relogin_requested{false};
static uint32_t open_byte;
// UI-thread-only active-reading record. The worker starts only after flushing it.
static char record_path[256];
static folio_weread_time_t record;
static bool record_loaded,record_dirty,record_error;
static bool record_owner_matches;

template<size_t N> void copy(char (&out)[N],const char* input) {
    if(!input)input="";
    size_t n=strlen(input);if(n>=N){n=N-1;while(n && ((unsigned char)input[n]&0xc0)==0x80)--n;}
    memcpy(out,input,n);out[n]=0;
}
static void publish(folio_weread_state_t state,const char* message,bool busy=false) {
    portENTER_CRITICAL(&status_mux);status.state=state;status.busy=busy;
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
    const char* message = login_required ? "登录已过期。请在官方客户端核查账号，再重新扫码。" :
        access_pause == AccessPause::RateLimited ? "微信读书已限制请求频率。请等待平台解除限制，再手动恢复。" :
        "微信读书已拒绝访问。请在官方客户端核查账号状态及本书权限。";
    publish(FOLIO_WR_PAUSED, saved ? message : "本次访问已暂停，但未能保存暂停状态。请先在官方客户端核查账号。");
}
static void fail(const Error& error){
#ifdef ESP_PLATFORM
    // Codes only: never print request URLs, cookies, OTPs or account details.
    ESP_LOGW("folio_weread","Request failed: kind=%d http=%d server=%d",(int)error.code,error.http_status,error.server_code);
#endif
    AccessPause reason = pause_reason(error);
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
static bool load_time(folio_weread_time_t* out,bool require_owner) {
    StorageLock lock;if(!lock.held || !folio_weread_time_load(book_path,out))return false;
    if(require_owner){uint8_t digest[32];if(!owner_digest(digest) || !folio_weread_time_bind(out,digest))return false;}
    return true;
}
static void time_status() {
    folio_weread_time_t t{};bool okay=book_path[0] && load_time(&t,false);
    uint8_t owner[32];bool eligible=okay && owner_digest(owner) && folio_weread_time_bind(&t,owner);
    portENTER_CRITICAL(&status_mux);
    status.time_enabled=eligible && t.enabled;
    status.cloud_time_saved=eligible && t.cloud_valid;status.saved_cloud_seconds=eligible?t.cloud_seconds:0;
    status.pending_seconds=eligible?(uint32_t)std::min<uint64_t>(t.pending,UINT32_MAX):0;
    status.uncertain_seconds=eligible?(uint32_t)std::min<uint64_t>(t.uncertain,UINT32_MAX):0;
    ++status.revision;portEXIT_CRITICAL(&status_mux);
}
static void shelf_page(size_t page, const char* notice = nullptr) {
    const auto& visible = visible_books();
    size_t pages = (visible.size() + FOLIO_WR_PAGE_SIZE - 1) / FOLIO_WR_PAGE_SIZE;
    if (page >= pages) page = pages ? pages - 1 : 0;
    folio_weread_item_t items[FOLIO_WR_PAGE_SIZE]{};
    size_t count = 0;
    StorageLock lock;
    File f = lock.held ? open_file(SHELF_FILE, "rb") : File(nullptr, fclose);
    Book row;
    for (size_t i = page * FOLIO_WR_PAGE_SIZE; i < visible.size() && count < FOLIO_WR_PAGE_SIZE; ++i, ++count) {
        if (!f || !read_slot(f.get(), visible[i], &row)) { fail("书架读取失败，请检查 TF 卡并刷新书架。"); return; }
        copy(items[count].title, row.title.c_str()); copy(items[count].subtitle, row.author.c_str());
    }
    portENTER_CRITICAL(&status_mux);status.page=page;status.count=visible.size();status.item_count=count;copy(status.query,shelf_query);
    memcpy(status.items,items,sizeof(items));status.can_read=false;status.local_path[0]=0;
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
    shelf_page(0);
}
static void book_page(size_t page,const char* message=nullptr) {
    StageTimer timing("book-page");
    if(selected==SIZE_MAX)return;
    size_t pages=(chapters.size()+FOLIO_WR_PAGE_SIZE-1)/FOLIO_WR_PAGE_SIZE;
    if(page>=pages)page=pages?pages-1:0;
    folio_weread_item_t items[FOLIO_WR_PAGE_SIZE]{};size_t count=0;
    const char* uids[FOLIO_WR_PAGE_SIZE]{};bool present[FOLIO_WR_PAGE_SIZE]{};
    for(size_t i=page*FOLIO_WR_PAGE_SIZE;i<chapters.size() && count<FOLIO_WR_PAGE_SIZE;++i)uids[count++]=chapters[i].uid.c_str();
    bool readable=book_path[0] && folio_weread_cache_presence(book_path,uids,count,present);
    count=0;
    for(size_t i=page*FOLIO_WR_PAGE_SIZE;i<chapters.size() && count<FOLIO_WR_PAGE_SIZE;++i,++count){
        copy(items[count].title,chapters[i].title.c_str());
        items[count].cached=present[count];
        copy(items[count].subtitle,items[count].cached?"已下载 · 点击重新下载":"点击下载本章");
    }
    portENTER_CRITICAL(&status_mux);status.page=page;status.count=chapters.size();status.item_count=count;
    memcpy(status.items,items,sizeof(items));copy(status.title,active_book.title.c_str());
    status.can_read=readable;copy(status.local_path,readable?book_path:"");portEXIT_CRITICAL(&status_mux);
    time_status();publish(FOLIO_WR_BOOK,message?message:"已下载章节可从本地书架打开。");
}
static bool session_loaded;
static bool persist_login(){
    Session saved;if(!client.ExportSession(&saved))return true;
    if(SaveSession(saved))return true;
    fail("登录状态未能保存，请重试；当前登录仍可使用。");return false;
}
static bool restore_login(){
    if(session_loaded)return true;
    Session saved;SessionLoad result=LoadSession(&saved);
    if(result==SessionLoad::Failed){fail("无法读取已保存的登录，请重试。");return false;}
    if(result==SessionLoad::Invalid){
        if(!EraseSession()){fail("登录记录无法清除，请重试。");return false;}
        session_loaded=true;fail("保存的登录记录无效，请重新扫码。");return false;
    }
    if(result==SessionLoad::Loaded&&!client.RestoreSession(saved)){fail("登录记录无效，请重新扫码。");return false;}
    session_loaded=true;return true;
}
static bool transient_read_error(ErrorCode code){
    return code==ErrorCode::Transport||code==ErrorCode::Timeout||code==ErrorCode::NameResolution||code==ErrorCode::Connection;
}
static bool connected() {
    folio_network_status_t net;folio_network_get_status(&net);
    if(!net.connected && net.connecting){
        work("正在连接 Wi-Fi");
        int64_t deadline=esp_timer_get_time()+INT64_C(30000000);
        while(!cancelled(nullptr) && net.connecting && !net.connected && esp_timer_get_time()<deadline){
            vTaskDelay(pdMS_TO_TICKS(100));folio_network_get_status(&net);
        }
    }
    if(cancelled(nullptr))return false;
    if(!net.connected){fail("Wi-Fi 已断开。返回重新连接，或进入网络设置。");return false;}
    if(!net.clock_valid){fail("请先在日期与时间页面校准时间。");return false;}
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
    if(!EraseSession()){fail("登录记录无法清除，请重试。");return;}
    session_loaded=true;login_required=false;shelf_cached=false;client.Logout();reset_shelf();chapters.clear();chapters_book.clear();chapters_owner.clear();selected=SIZE_MAX;book_path[0]=0;
    forget_shelf_files();
    portENTER_CRITICAL(&status_mux);status.item_count=status.count=0;status.can_read=status.sync_local=status.sync_cloud=false;
    status.local_path[0]=open_path[0]=0;status.cloud_time_available=false;portEXIT_CRITICAL(&status_mux);
    work("正在获取登录二维码");Error error;
    if(!client.BeginQrLogin(&qr,&error)){fail(error);return;}
    qr_started=esp_timer_get_time();
    portENTER_CRITICAL(&status_mux);copy(status.qr_url,qr.url.c_str());copy(status.title,"扫码登录");portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_LOGIN,"请用微信扫码，并在手机上确认登录。");
}
static void fetch_shelf() {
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
    if(esp_timer_get_time()-qr_started>INT64_C(180000000)){fail("二维码已过期，请重新获取后扫码。");return;}
    QrState state;Error error;
    if(!client.PollQrLogin(qr,otp?otp:"",&state,&error)) {
        fail(error);return;
    }
    if(state==QrState::Complete){if(!persist_login())return;portENTER_CRITICAL(&status_mux);status.qr_url[0]=0;portEXIT_CRITICAL(&status_mux);if(requested_sync_path[0])open_requested_sync();else fetch_shelf();}
    else if(state==QrState::NeedOtp || state==QrState::OtpMismatch)publish(FOLIO_WR_OTP,state==QrState::OtpMismatch?"验证码不匹配，请重新输入。":"请按手机提示输入登录验证码。");
    else if(state==QrState::Expired)fail("二维码已过期，请重新获取后扫码。");
    else if(state==QrState::Pending) {
        portENTER_CRITICAL(&status_mux);bool busy=status.busy;portEXIT_CRITICAL(&status_mux);
        if(busy)publish(FOLIO_WR_LOGIN,"请继续在手机上确认登录。");
    }
}
static bool fetch_cover(const Book& book,bool* changed=nullptr);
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
    selected=index;book_path[0]=0;cloud={};local_anchor={};cloud_anchor={};cloud_position_ready=false;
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
        portENTER_CRITICAL(&status_mux);copy(status.title,active_book.title.c_str());copy(status.local_path,book_path);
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
    const char* domains[]={"qpic.cn","qq.com","qlogo.cn","myqcloud.com","gtimg.cn","weixin.qq.com"};
    for(const char* domain:domains){size_t n=strlen(domain);if(host==domain || (host.size()>n && host[host.size()-n-1]=='.' && host.compare(host.size()-n,n,domain)==0))return true;}
    return false;
}
static esp_err_t retry_after_header(esp_http_client_event_t* event) {
    if(event->event_id==HTTP_EVENT_ON_HEADER && event->header_key && !strcasecmp(event->header_key,"Retry-After")){
        auto* until=static_cast<uint32_t*>(event->user_data);
        *until=std::max(*until,RetryAfterUtc(event->header_value,std::time(nullptr)));
    }
    return ESP_OK;
}
static bool fetch_cover(const Book& book,bool* changed) {
    if(changed)*changed=false;
    // Separate unauthenticated client: never send WeRead cookies to image CDN.
#ifdef ESP_PLATFORM
    if(!book_path[0] || !cover_host(book.cover) || stopping){
        ESP_LOGW("folio_weread","Cover skipped: path=%u allowed=%d stop=%d url=%s",(unsigned)(book_path[0]!=0),
            (int)cover_host(book.cover),(int)stopping.load(),book.cover.c_str());
        return false;
    }
#else
    if(!book_path[0] || !cover_host(book.cover) || stopping)return false;
#endif
    StorageLock lock;if(!lock.held)return false;
    char temporary[288],target[288],other[288],error[80];
    for(const char* suffix:{".png",".jpg"}){
        char filename[24];snprintf(filename,sizeof(filename),"cover%s",suffix);
        if(!folio_wr_aux(book_path,filename,target,sizeof(target)))return false;
        if(folio_storage_validate_parent(target,error,sizeof(error))){
            FILE* cached=fopen(target,"rb");
            if(cached){unsigned char signature[8]{};size_t n=fread(signature,1,8,cached);fclose(cached);
                if(n==8 && (!memcmp(signature,"\x89PNG\r\n\x1a\n",8) || (signature[0]==0xff && signature[1]==0xd8)))return true;}
        }
    }
    if(!folio_wr_aux(book_path,"cover.tmp",temporary,sizeof(temporary)))return false;
    if(!folio_storage_validate_parent(temporary,error,sizeof(error)))return false;
    uint32_t until=0;
    esp_http_client_config_t config{};config.event_handler=retry_after_header;config.user_data=&until;
    config.url=book.cover.c_str();config.timeout_ms=5000;
    config.crt_bundle_attach=esp_crt_bundle_attach;config.disable_auto_redirect=true;
    config.buffer_size=2048;config.buffer_size_tx=1024;
    esp_http_client_handle_t http=esp_http_client_init(&config);if(!http)return false;
    int64_t deadline=esp_timer_get_time()+INT64_C(12000000);
    FILE* file=nullptr;bool okay=esp_http_client_open(http,0)==ESP_OK && !cancelled(nullptr) && esp_timer_get_time()<deadline;
    if(okay)okay=esp_http_client_set_timeout_ms(http,2000)==ESP_OK;
    int64_t length=-1;
    while(okay && !cancelled(nullptr) && esp_timer_get_time()<deadline){
        length=esp_http_client_fetch_headers(http);
        if(length==-ESP_ERR_HTTP_EAGAIN)continue;
        break;
    }
    if(okay && esp_http_client_get_status_code(http)==429){
        esp_http_client_close(http);esp_http_client_cleanup(http);
        Error error;error.http_status=429;error.retry_after_utc=until;fail(error);return false;
    }
    okay=okay && esp_http_client_get_status_code(http)==200 && length>=0 && length<=2*1024*1024;
    if(okay){file=fopen(temporary,"wb");okay=file!=nullptr;}
    unsigned char buffer[2048],signature[8]{};size_t total=0;
    while(okay && !cancelled(nullptr) && esp_timer_get_time()<deadline){
        int n=esp_http_client_read(http,(char*)buffer,sizeof(buffer));
        if(n==-ESP_ERR_HTTP_EAGAIN)continue;
        if(n<0){okay=false;break;}if(!n){okay=esp_http_client_is_complete_data_received(http);break;}
        for(int i=0;i<n && total+(size_t)i<sizeof(signature);++i)signature[total+i]=buffer[i];
        total+=(size_t)n;if(total>2*1024*1024 || fwrite(buffer,1,(size_t)n,file)!=(size_t)n){okay=false;break;}
    }
    okay=okay && !cancelled(nullptr) && esp_timer_get_time()<deadline && total>8 && (length<=0 || (uint64_t)length==total);
    bool png=!memcmp(signature,"\x89PNG\r\n\x1a\n",8),jpeg=signature[0]==0xff && signature[1]==0xd8;
    okay=okay && (png || jpeg);
    if(file){if(fflush(file) || fsync(fileno(file)))okay=false;if(fclose(file))okay=false;}
    esp_http_client_close(http);esp_http_client_cleanup(http);
    if(!folio_wr_aux(book_path,png?"cover.png":"cover.jpg",target,sizeof(target)))return false;
    if(okay && folio_storage_validate_parent(target,error,sizeof(error)) && (unlink(target)==0 || errno==ENOENT) && rename(temporary,target)==0){
        if(changed)*changed=true;
        (void)folio_wr_aux(book_path,png?"cover.jpg":"cover.png",other,sizeof(other));
        if(folio_storage_validate_parent(other,error,sizeof(error)))unlink(other);
    }else {okay=false;unlink(temporary);}
#ifdef ESP_PLATFORM
    ESP_LOGI("folio_weread","Cover fetch: saved=%u bytes=%u",okay,(unsigned)total);
#endif
    return okay;
}
#include "folio_weread_images.inc"
static void download(size_t first,bool all) {
    StageTimer timing("download");
    if(selected==SIZE_MAX || !connected() || chapters.empty())return;
    if(!all && first>=chapters.size())return;
    download_first=first;download_all=all;
    publish(FOLIO_WR_WORK,"正在准备下载，可返回取消",true);
    std::vector<folio_weread_chapter_t> toc(chapters.size());
    for(size_t i=0;i<chapters.size();++i){copy(toc[i].uid,chapters[i].uid.c_str());copy(toc[i].title,chapters[i].title.c_str());}
    char error_text[192]{};
    std::unique_ptr<folio_weread_cache_writer_t,WriterCloser> writer(folio_weread_cache_begin(
        active_book.id.c_str(),active_book.title.c_str(),active_book.author.c_str(),toc.data(),toc.size(),error_text,sizeof(error_text)));
    if(!writer){publish(FOLIO_WR_DOWNLOAD_ERROR,error_text);return;}
    folio_weread_time_t old_time{};folio_weread_position_t previous{};
    bool restore=load_time(&old_time,false) && old_time.book_revision && old_time.book_revision==folio_weread_cache_revision(book_path) &&
        folio_weread_cache_local_to_cloud(book_path,old_time.position,&previous,error_text,sizeof(error_text));
    size_t end=all?chapters.size():first+1;if(all)first=0;
    portENTER_CRITICAL(&status_mux);status.completed=0;status.total=(uint32_t)(end-first);portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_WORK,all?"正在下载整书，可返回取消":"正在下载选中的章节",true);
    bool okay=true;Error error;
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
            if(!client.FetchChapter(active_book.id,chapters[i],&content,&error)){
#ifdef ESP_PLATFORM
                ESP_LOGW("folio_weread","Chapter download failed: index=%u kind=%d http=%d",(unsigned)i,(int)error.code,error.http_status);
#endif
                if(cancelled(nullptr))return;
                if(pause_reason(error)!=AccessPause::None){fail(error);return;}
                if(transient_read_error(error.code) || error.code==ErrorCode::Http ||
                   error.code==ErrorCode::Permission || error.code==ErrorCode::Certificate || error.code==ErrorCode::NoMemory){
                    snprintf(error_text,sizeof(error_text),"第 %u 章：%s",(unsigned)i+1,error.message);
                    okay=false;break;
                }
                // One unavailable chapter must not discard the rest of the book:
                // remember the gap, keep going, and report it after the export.
                if(!failed){failed_first=i;copy(first_error,error.message);}
                if(++failed>=kFailedLimit){snprintf(error_text,sizeof(error_text),"第 %u 章：%s",(unsigned)i+1,error.message);okay=false;break;}
                portENTER_CRITICAL(&status_mux);status.completed=(uint32_t)(i-first+1);++status.revision;portEXIT_CRITICAL(&status_mux);
                continue;
            }
            if(!folio_weread_cache_write_chapter(writer.get(),i,(const uint8_t*)content.bytes.data(),content.bytes.size(),
                content.xhtml?FOLIO_WEREAD_XHTML:FOLIO_WEREAD_TEXT,error_text,sizeof(error_text))){okay=false;break;}
        }
        if(!download_images(writer.get(),i))images_complete=false;
        if(access_pause!=AccessPause::None)return;
        portENTER_CRITICAL(&status_mux);status.completed=(uint32_t)(i-first+1);++status.revision;portEXIT_CRITICAL(&status_mux);
    }
    if(cancelled(nullptr))return;
    char published[256];char publish_error[192];
    bool committed;
    {StageTimer phase("publish");committed=folio_weread_cache_publish(writer.get(),published,sizeof(published),publish_error,sizeof(publish_error));}
    bool cover_saved=false;
    if(committed){
        copy(book_path,published);
        uint32_t new_position=0;
        if(restore && folio_weread_cache_cloud_to_local(book_path,&previous,&new_position,publish_error,sizeof(publish_error))){
            StorageLock lock;if(lock.held){old_time.position=new_position;old_time.book_revision=folio_weread_cache_revision(book_path);folio_weread_time_save(book_path,&old_time);}
        }
        if(okay){publish(FOLIO_WR_WORK,"正文已保存，正在获取封面",true);cover_saved=fetch_cover(active_book);}
        if(access_pause!=AccessPause::None)return;
    }
    if(!okay){
        if(committed && folio_weread_cache_export(book_path,published,sizeof(published),publish_error,sizeof(publish_error)))copy(book_path,published);
        publish(FOLIO_WR_DOWNLOAD_ERROR,error_text);return;
    }
    if(!committed){publish(FOLIO_WR_DOWNLOAD_ERROR,publish_error);return;}
    publish(FOLIO_WR_WORK,"正在生成 EPUB",true);
    {StageTimer phase("export");
        if(!folio_weread_cache_export(book_path,published,sizeof(published),publish_error,sizeof(publish_error))){publish(FOLIO_WR_DOWNLOAD_ERROR,publish_error);return;}
    }
    copy(book_path,published);
    if(failed){
        char gap[192];
        snprintf(gap,sizeof(gap),"已保存 %u / %u 章。第 %u 章起有 %u 章暂未取得（%s），可稍后重试下载。",
            (unsigned)((end-first)-failed),(unsigned)(end-first),(unsigned)failed_first+1,failed,first_error);
        book_page(first/FOLIO_WR_PAGE_SIZE,gap);
        return;
    }
    book_page(first/FOLIO_WR_PAGE_SIZE,!images_complete?"正文已保存，部分插图暂未取得，重试下载可补取。":cover_saved?"下载已保存。现在可以离线阅读。":"正文已保存，封面暂未取得，重试下载可补取。");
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
static void check_sync() {
    retry_task=RetryTask::Sync;
    if(selected==SIZE_MAX || !connected())return;
    work("正在核对云端位置与正文版本");
    portENTER_CRITICAL(&status_mux);status.sync_local=status.sync_cloud=false;portEXIT_CRITICAL(&status_mux);
    Error error;char message[192]{};folio_weread_time_t t{};
    if(!client.FetchProgress(active_book.id,&cloud,&error)){fail(error);return;}
    login_required=false;
    bool local=load_time(&t,true) && t.book_revision && t.book_revision==folio_weread_cache_revision(book_path) &&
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
    if(local)snprintf(local_text,sizeof(local_text),"%s · 约 %d%%",lc->title.c_str(),local_percent);
    else copy(local_text,"请先打开本地书籍阅读，或重新下载正文。");
    if(cloud.has_offset)snprintf(cloud_text,sizeof(cloud_text),"%s · %d%%",cc?cc->title.c_str():"云端章节",cloud.percent);
    else copy(cloud_text,cloud.empty_web_record?"本书还没有网页版阅读位置。":"云端暂时没有可核对的阅读位置。");
    cloud_position_ready=remote;
    portENTER_CRITICAL(&status_mux);status.sync_local=local && (cloud.has_offset || cloud.empty_web_record);status.sync_cloud=remote || cloud.has_reading_time;
    status.cloud_time_available=cloud.has_reading_time;status.cloud_total_seconds=cloud.reading_seconds;
    copy(status.local_position,local_text);copy(status.cloud_position,cloud_text);portEXIT_CRITICAL(&status_mux);
    time_status();publish(FOLIO_WR_SYNC,cloud.empty_web_record && local?"可用本机位置建立首次进度，读回确认后再提交时长。":!cloud.has_offset?"可下载云端累计时长，本机阅读位置会保留。":local && remote?"请选择同步方向，确认时将核对正文版本。":!local?
        "请先打开已下载章节阅读。目录缺少字数时，上传需完整下载。":
        "仅开放可精确定位的位置，确认时核对正文版本。");
}
static void open_requested_sync() {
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
    if(!latest.SamePosition(cloud)){fail("云端进度已发生变化，请重新核对后同步。");return false;}
    cloud=std::move(latest);return true;
}
static void show_uploaded_position(const Chapter& chapter) {
    cloud_anchor=local_anchor;cloud_position_ready=true;
    char location[128];snprintf(location,sizeof(location),"%s · %d%%",chapter.title.c_str(),cloud.percent);
    portENTER_CRITICAL(&status_mux);
    copy(status.cloud_position,location);status.sync_cloud=true;
    status.cloud_time_available=cloud.has_reading_time;status.cloud_total_seconds=cloud.reading_seconds;
    portEXIT_CRITICAL(&status_mux);
}
static bool prepare_time_upload(const Chapter& chapter) {
    // WritePosition rechecks the preview and skips the POST for an exact match.
    Progress readback;Error error;
    if(client.WritePosition(active_book.id,chapter,local_anchor.offset_utf16,local_percent,&readback,&error,&cloud)!=Submission::Confirmed){
        fail(error);return false;
    }
    cloud=std::move(readback);
    show_uploaded_position(chapter);
    return true;
}
static void use_cloud() {
    bool valid;portENTER_CRITICAL(&status_mux);valid=status.sync_cloud;portEXIT_CRITICAL(&status_mux);
    if(!valid || selected==SIZE_MAX || !connected())return;
    work("正在确认云端阅读位置");Error error;char message[192];uint32_t position;
    if(cloud_position_ready){
        if(!verify_source(cloud_anchor,&error)){if(error.code!=ErrorCode::None)fail(error);else fail("正文已变化，请重新下载并核对。");return;}
        if(!folio_weread_cache_cloud_to_local(book_path,&cloud_anchor,&position,message,sizeof(message))){fail("正文已变化或无法定位，请重新下载并核对。");return;}
    }
    if(!fresh_preview())return;
    folio_weread_time_t t{};
    if(!load_time(&t,true)){fail("阅读记录属于其他账号或已损坏，未覆盖本地记录。");return;}
    if(cloud_position_ready){
        t.book_revision=folio_weread_cache_revision(book_path);
        if(!t.book_revision){fail("无法核对本地正文，请检查 TF 卡。");return;}
        t.position=position;t.percent=cloud.percent;
    }
    if(cloud.has_reading_time){
        t.cloud_valid=true;t.cloud_seconds=cloud.reading_seconds;t.cloud_updated_at=cloud.update_time;
    }
    {
        StorageLock lock;
        if(!lock.held || !folio_weread_time_save(book_path,&t)){fail("云端阅读记录未能保存，请检查 TF 卡。");return;}
    }
    if(!cloud_position_ready){
        time_status();publish(FOLIO_WR_SYNC,"已下载云端累计时长；阅读位置无法精确定位，已保留本机位置。");return;
    }
    portENTER_CRITICAL(&status_mux);copy(open_path,book_path);open_byte=position;portEXIT_CRITICAL(&status_mux);
    publish(FOLIO_WR_BOOK,cloud.has_reading_time?"已下载云端位置和累计时长，即将继续阅读。":"已下载云端位置；服务器未提供累计时长。");
}
// Confirm a chunk from one readback. A missing or delayed acknowledgement
// leaves it in the uncertain ledger and ends the upload.
static bool verify_time_credit(const Chapter& chapter, folio_weread_time_t& t, Error& error) {
    const uint32_t before=cloud.reading_seconds;
    const bool from_record=cloud.time_from_record;
    Progress latest;
    if(cancelled(nullptr) || !client.FetchProgress(active_book.id,&latest,&error))return false;
    if(!latest.has_offset || latest.chapter_uid!=chapter.uid || latest.chapter_offset!=local_anchor.offset_utf16){
        error.code=ErrorCode::Conflict;
        copy(error.message,"云端位置已变化，本段时长结果未知，请重新核对。");
        return false;
    }
    cloud=std::move(latest);
    show_uploaded_position(chapter);
    if(!cloud.has_reading_time || cloud.time_from_record!=from_record)return false;
    t.cloud_valid=true;
    t.cloud_seconds=cloud.reading_seconds;
    t.cloud_updated_at=cloud.update_time;
    return (uint64_t)before+t.inflight==t.cloud_seconds;
}
static void upload_time(const Chapter& chapter, folio_weread_time_t& t, bool all_chunks) {
    if(!prepare_time_upload(chapter))return;
    if(!cloud.has_reading_time){
        time_status();publish(FOLIO_WR_SYNC,"进度已核对。云端暂未返回本书时长，待提交秒数已保留。");return;
    }
    const int64_t deadline=esp_timer_get_time()+INT64_C(60000000);
    uint64_t verified=0;
    while(t.pending && !cancelled(nullptr) && esp_timer_get_time()<deadline){
        char progress[144];
        snprintf(progress,sizeof(progress),"进度已核对。已确认 %llu 秒，正在提交 %u 秒。",
            (unsigned long long)verified,(unsigned)std::min<uint64_t>(t.pending,300));
        publish(FOLIO_WR_WORK,progress,true);
        {
            StorageLock lock;
            if(!lock.held || !folio_weread_time_begin(book_path,&t)){fail("新增时长未能安全保存，已停止上传。");return;}
        }
        const uint32_t seconds=t.inflight;
        Error error;
        Submission result=client.SubmitReadingTime(active_book.id,chapter,local_anchor.offset_utf16,local_percent,seconds,&error);
        if(result==Submission::Confirmed && !verify_time_credit(chapter,t,error))result=Submission::Unknown;
        const bool paused=pause_reason(error)!=AccessPause::None;
        if(paused)fail(error);
        const folio_wr_time_result_t outcome=result==Submission::Confirmed?FOLIO_WR_TIME_ACCEPTED:
            result==Submission::Rejected?FOLIO_WR_TIME_REJECTED:FOLIO_WR_TIME_UNKNOWN;
        {
            StorageLock lock;
            if(!lock.held || !folio_weread_time_finish(book_path,&t,outcome)){
                if(!paused)fail("请求结果未能写回 TF 卡，本段时长已隔离，请勿重复上传。");
                return;
            }
        }
        if(paused)return;
        if(result!=Submission::Confirmed){
            time_status();
            if(error.code==ErrorCode::Conflict)fail(error);
            else if(result==Submission::Rejected)publish(FOLIO_WR_SYNC,error.message);
            else {
                char message[160];
                snprintf(message,sizeof(message),"进度已核对。%u 秒未确认，已停止重发。待提交 %llu 秒。",
                    (unsigned)seconds,(unsigned long long)t.pending);
                publish(FOLIO_WR_SYNC,message);
            }
            return;
        }
        verified+=seconds;
        if(!all_chunks)break;
    }
    char message[160];
    if(verified)snprintf(message,sizeof(message),"已核对本书云端累计增加 %llu 秒，待提交 %llu 秒。",
        (unsigned long long)verified,(unsigned long long)t.pending);
    else copy(message,"本次未提交时长，待提交记录已保留。");
    time_status();publish(FOLIO_WR_SYNC,message);
}
static void upload(bool time, bool combined=false) {
    bool valid;portENTER_CRITICAL(&status_mux);valid=status.sync_local;portEXIT_CRITICAL(&status_mux);
    if(!valid || selected==SIZE_MAX || !connected())return;
    work(time?"正在核对本书云端进度与时长":"正在上传本机位置并读回核对");
    folio_weread_time_t t;Error error;
    if(!load_time(&t,true)){fail("记录损坏或属于其他账号，已停止上传。");return;}
    const char* no_time=t.enabled?"本书没有待提交的新增时长。":"本书时长记录已关闭。";
    if(time && !combined && (!t.enabled || !t.pending)){time_status();publish(FOLIO_WR_SYNC,no_time);return;}
    if(t.book_revision!=folio_weread_cache_revision(book_path)){fail("正文版本已变化，请重新下载并核对。");return;}
    if(!verify_source(local_anchor,&error)){if(error.code!=ErrorCode::None)fail(error);else fail("正文版本已变化，请重新下载并核对。");return;}
    const Chapter* chapter=find_chapter(local_anchor.chapter_uid);if(!chapter){fail("未找到对应章节。");return;}
    if(time && t.enabled && t.pending){upload_time(*chapter,t,combined);return;}
    Progress readback;
    Submission result=client.WritePosition(active_book.id,*chapter,local_anchor.offset_utf16,local_percent,&readback,&error,&cloud);
    if(result==Submission::Confirmed){
        cloud=std::move(readback);
        show_uploaded_position(*chapter);
        char message[160]="已读回微信读书位置，与本机一致。";
        if(combined)snprintf(message,sizeof(message),"已核对进度。%s",no_time);
        time_status();publish(FOLIO_WR_SYNC,message);
    }else if(pause_reason(error)!=AccessPause::None)fail(error);
    else if(result==Submission::Unknown)book_page(0,"位置提交结果未知，请重新查询后再决定。");
    else if(error.code==ErrorCode::Conflict)fail(error);
    else book_page(0,error.message);
}
static void upload_sync() {
    upload(true,true);
}
static void enable_time(bool enabled) {
    folio_weread_time_t t;
    if(!load_time(&t,true)){fail("记录损坏或属于其他账号，不能改变时长同步设置。");return;}
    StorageLock lock;t.enabled=enabled;
    if(!lock.held || !folio_weread_time_save(book_path,&t)){fail("时长设置未保存，请检查 TF 卡。");return;}
    time_status();publish(FOLIO_WR_SYNC,enabled?"已开启：仅记录今后的有效阅读，提交仍需手动确认。":"已关闭新增时长记录；已有待提交记录仍保留。");
}
static void execute(const Command& command) {
    if (access_pause != AccessPause::None) {
        if (command.action != FOLIO_WR_RESUME) { show_access_pause(); return; }
        if (retry_after_utc && std::time(nullptr) < retry_after_utc) {
            publish(FOLIO_WR_PAUSED,"平台指定的等待时间尚未结束。请稍后手动恢复。");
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
            else fetch_shelf();
            break;
        case FOLIO_WR_REFRESH:if(requested_sync_path[0])open_requested_sync();else fetch_shelf();break;
        case FOLIO_WR_RETURN_SHELF:
            // Back navigation uses the loaded list; only Refresh requests it again.
            retry_task=RetryTask::Shelf;
            shelf_page(selected == SIZE_MAX ? 0 : selected/FOLIO_WR_PAGE_SIZE);
            break;
        case FOLIO_WR_NEW_QR:case FOLIO_WR_RELOGIN:begin_login();break;
        case FOLIO_WR_SUBMIT_OTP:poll_login(command.value);break;
        case FOLIO_WR_SELECT_BOOK:choose_book(command.index);break;
        case FOLIO_WR_SEARCH:search_shelf(command.value);break;
        case FOLIO_WR_PAGE:{folio_weread_state_t state;portENTER_CRITICAL(&status_mux);state=status.state;portEXIT_CRITICAL(&status_mux);
            if(state==FOLIO_WR_SHELF)shelf_page(command.index);else if(state==FOLIO_WR_BOOK)book_page(command.index);break;}
        case FOLIO_WR_DOWNLOAD_CHAPTER:download(command.index,false);break;
        case FOLIO_WR_DOWNLOAD_ALL:download(0,true);break;
        case FOLIO_WR_RETRY_DOWNLOAD:
            if(status.state==FOLIO_WR_DOWNLOAD_ERROR)download(download_first,download_all);
            break;
        case FOLIO_WR_RETURN_TOC:
            if(status.state==FOLIO_WR_DOWNLOAD_ERROR)book_page(download_first/FOLIO_WR_PAGE_SIZE);
            break;
        case FOLIO_WR_CHECK_SYNC:check_sync();break;
        case FOLIO_WR_USE_CLOUD:use_cloud();break;
        case FOLIO_WR_UPLOAD_POSITION:upload(false);break;
        case FOLIO_WR_ENABLE_TIME:enable_time(true);break;
        case FOLIO_WR_DISABLE_TIME:enable_time(false);break;
        case FOLIO_WR_UPLOAD_TIME:upload(true);break;
        case FOLIO_WR_UPLOAD_SYNC:upload_sync();break;
        case FOLIO_WR_LOGOUT:
            if(!EraseSession()){fail("退出未完成，登录记录未能清除，请重试。");break;}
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
            }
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
    record_loaded=false;record_path[0]=0;record_error=false;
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
    return cancelled(nullptr) && worker_task.load()==xTaskGetCurrentTaskHandle();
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
    if(action==FOLIO_WR_RELOGIN){relogin_requested=true;return true;}
    bool busy;portENTER_CRITICAL(&status_mux);busy=status.busy;portEXIT_CRITICAL(&status_mux);if(busy)return false;
    Command command{action,index,{0}};copy(command.value,value);
    portENTER_CRITICAL(&status_mux);status.busy=true;
    if(action==FOLIO_WR_DOWNLOAD_CHAPTER || action==FOLIO_WR_DOWNLOAD_ALL || action==FOLIO_WR_RETRY_DOWNLOAD)copy(status.message,"正在准备下载，可返回取消");
    if(action==FOLIO_WR_UPLOAD_SYNC || action==FOLIO_WR_UPLOAD_TIME){
        status.completed=status.total=0;
        copy(status.message,"正在核对本机和微信读书进度");
    }
    ++status.revision;portEXIT_CRITICAL(&status_mux);
    if(xQueueSend(commands,&command,0)!=pdTRUE){portENTER_CRITICAL(&status_mux);status.busy=false;++status.revision;portEXIT_CRITICAL(&status_mux);return false;}
    return true;
}
extern "C" bool folio_weread_flush(void) {
    if(record_error)return false;
    if(!record_loaded || !record_dirty)return true;
    StorageLock lock;if(!lock.held || !folio_weread_time_save(record_path,&record))return false;
    record_dirty=false;return true;
}
extern "C" void folio_weread_forget_card(void) {
    record_path[0]=0;
    record={};
    record_loaded=record_dirty=record_error=record_owner_matches=false;
    portENTER_CRITICAL(&status_mux);
    open_path[0]=status.local_path[0]=0;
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
static bool reader_matches_owner(const folio_weread_time_t& time) {
    if(!time.enabled)return false;
    uint8_t digest[32];
    if(client.LoggedIn())return owner_digest(digest) && !memcmp(time.owner,digest,sizeof(digest));
    if(session_loaded)return false;
    // Opening a local book can precede the first network service start after boot.
    Session saved;
    return LoadSession(&saved)==SessionLoad::Loaded && account_digest(saved.vid,digest) &&
        !memcmp(time.owner,digest,sizeof(digest));
}
extern "C" void folio_weread_record(const char* path,uint32_t byte,uint32_t percent,uint32_t seconds) {
    if(worker_alive || !path)return;
    const char* source=path;
    char stable[256];if(folio_wr_identity(path,stable,sizeof(stable)))path=stable;
    if(strlen(path)<4 || strcmp(path+strlen(path)-4,".wrb"))return;
    if(strcmp(path,record_path)){
        if(!folio_weread_flush())return;
        StorageLock lock;if(!lock.held)return;
        if(strcmp(source,path) && missing_sync_cache(path))return;
        copy(record_path,path);record_loaded=folio_weread_time_load(path,&record);record_error=!record_loaded;
        if(!record_loaded)return;
        uint64_t revision=folio_weread_cache_revision(path);
        record_dirty=revision!=record.book_revision;
        record.book_revision=revision;
        record_owner_matches=reader_matches_owner(record);
    }
    if(!record_loaded)return;
    percent=std::min<uint32_t>(percent,100);
    if(record.position!=byte || record.percent!=percent)record_dirty=true;
    record.position=byte;record.percent=percent;
    if(!record.book_revision){
        record.book_revision=folio_weread_cache_revision(path);
        if(record.book_revision)record_dirty=true;
    }
    if(seconds && record_owner_matches){
        folio_weread_time_add(&record,seconds);
        record_dirty=true;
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
    StorageLock lock;folio_weread_time_t t{};
    if(!lock.held || !folio_weread_time_load(path,&t) || !t.book_revision || t.book_revision!=folio_weread_cache_revision(path))return false;
    *position=t.position;return true;
}
