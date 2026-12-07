// Include the actual service to exercise its private orchestration without a
// background task or account. RTOS here is only a lifecycle/queue surface.
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cassert>
#include <string>
#include <vector>
#include <fstream>
#include <iterator>
#include <CommonCrypto/CommonDigest.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../main/net/folio_weread.cpp"
#include "nvs.h"
#include "../../main/net/weread/folio_weread_crypto.h"
#include "../../main/net/weread/vendor/cjson/cJSON.h"

namespace fixture {
static std::string directory, account="accountA";
static std::string uid="c0";
static uint32_t offset=0, updated=10;
static int percent=0, read_posts=0, time_posts=0, network_calls=0;
static bool fail_ack_save=false, rename_failure=false;
static int64_t tick=1000000;
static bool station=true;
static int tasks_created=0;
static bool login_timeout, expire_progress, unknown_time;
static bool time_only, phone_moves_during_verify;
static bool empty_web_record, keep_empty_after_write;
enum class Credit { Immediate, Flat, Delayed, Partial, Extra, OtherField, Missing, Offline, Moved, Reject, DeniedOnReadback };
static Credit credit=Credit::Immediate;
static bool omit_time_field, use_record_field;
static uint32_t deferred_seconds;
static unsigned delayed_reads, failed_reads, progress_reads;
static bool media_request,media_redirect,sent_cookie;
static const esp_http_client_config_t* media_cfg;
static std::string media_data;
static uint32_t cloud_seconds=1234;
static std::vector<unsigned char> stored_session,pending_session;
static std::vector<unsigned char> stored_pause,pending_pause;
static bool pause_key,stop_worker_on_receive;
static int block_http;
static std::string block_url;
static bool nvs_fail_commit;static int nvs_commits;
static bool large_shelf, partial_shelf;
static int shelf_failures,shelf_calls,reader_failures,toc_calls,toc_failures;
static int shard_failures,shard_calls[3];
static std::vector<std::string> raw;
static std::string cover_data;static size_t cover_at;static int cover_requests,cover_header_waits,cover_body_waits;static bool cover_test;
static std::string load(const std::string& p){std::ifstream f(p,std::ios::binary);assert(f);return {std::istreambuf_iterator<char>(f),{}};}
static std::string str(cJSON* j,const char* name){cJSON* v=cJSON_GetObjectItem(j,name);assert(cJSON_IsString(v));return v->valuestring;}
static int chapter_index(const std::string& encoded){for(int i=0;i<4;++i)if(folio::weread::crypto::EncodeId("c"+std::to_string(i))==encoded)return i;assert(false);return -1;}
static std::string toc(){std::string out="{\"data\":[{\"bookId\":\"book1\",\"updated\":[";for(int i=0;i<4;++i){if(i)out+=',';out+="{\"chapterUid\":\"c"+std::to_string(i)+"\",\"chapterIdx\":"+std::to_string(i)+",\"title\":\"Chapter "+std::to_string(i)+"\",\"wordCount\":40";if(i==3)out+=",\"tar\":\"https://res.weread.qq.com/wrco/test_tar\"";out+="}";}return out+"]}]}";}
static void login(const char* id){
 account=id;Error error;QrSession session;QrState state;
 assert(client.BeginQrLogin(&session,&error));assert(client.PollQrLogin(session,"",&state,&error)&&state==QrState::Complete);
}
static void select_book(){fetch_shelf();assert(shelf.order.size()==1);choose_book(0);assert(selected==0&&chapters.size()==4);}
static void forget_record(){assert(folio_weread_flush());record_loaded=false;record_dirty=false;record_error=false;record_path[0]=0;record={};}
static folio_weread_time_t ledger(){folio_weread_time_t t{};assert(load_time(&t,false));return t;}
}
namespace folio::weread {
void EspTransportDisconnect() noexcept {}
void EspTransport(const HttpRequest& q,HttpResponse* r,CancelCheck cancel,void*){
 using namespace fixture;++network_calls;assert(!cancel());assert(q.url.rfind("https://weread.qq.com/",0)==0);
 r->status=200;r->sent=true;
 if(block_http && q.url.find(block_url)!=std::string::npos){r->status=block_http;if(block_http==429)r->retry_after_utc=RetryAfterUtc("3600",std::time(nullptr));return;}
 if(q.url.find("getLoginUid")!=std::string::npos){r->body="{\"uid\":\"fixture_qr\"}";return;}
 if(q.url.find("getLoginInfo")!=std::string::npos){assert(q.timeout_ms==30000);if(login_timeout){r->failure=ErrorCode::Timeout;return;}r->body="{\"succeed\":true}";r->set_cookies={"wr_vid="+account,"wr_skey=NO_REAL_ACCOUNT"};return;}
 assert(q.cookie.find("wr_vid="+account)!=std::string::npos);
 if(q.url.find("shelf/sync")!=std::string::npos){++shelf_calls;if(shelf_failures>0){--shelf_failures;r->failure=ErrorCode::Transport;return;}assert(q.consume);
   auto feed=[&](const std::string& text){r->failure=q.consume(q.consume_context,text.data(),text.size());assert(r->failure==ErrorCode::None);};
   feed("{\"books\":[");
   if(large_shelf)for(int i=0;i<6000;++i)feed("{\"bookId\":\"b"+std::to_string(i)+"\",\"title\":\"Test\",\"description\":\""+std::string(400,'x')+"\"},");
   if(partial_shelf){
       feed(R"({"bookId":"partial"},)");r->failure=ErrorCode::Transport;return;
   }
   feed(R"({"bookId":"book1","title":"Service Fixture","author":"鲁迅"}]})");return;}
 if(q.url.find("chapterInfos")!=std::string::npos){++toc_calls;if(toc_failures>0){--toc_failures;r->failure=ErrorCode::Transport;return;}r->body=toc();return;}
 if(q.url.find("/web/reader/")!=std::string::npos){if(reader_failures>0){--reader_failures;r->failure=ErrorCode::Connection;return;}assert(q.timeout_ms==60000);r->body="{\"psvts\":\"fixture_ps\",\"token\":\"fixture_token\"}";return;}
 if(time_only && q.url.find("/web/book/getProgress")!=std::string::npos){r->body=R"({"book":{"bookId":"book1","recordReadingTime":47}})";return;}
 if(empty_web_record && q.url.find("/web/book/getProgress")!=std::string::npos){r->body=R"({"bookId":"book1","book":{"recordReadingTime":0},"canFreeRead":0})";return;}
 if(phone_moves_during_verify && q.url.find("/web/book/chapter/e_")!=std::string::npos){++updated;++offset;phone_moves_during_verify=false;}
 if(q.url.find("/web/book/getProgress")!=std::string::npos){
  ++progress_reads;
  if(expire_progress){r->status=401;r->body="{}";return;}
  if(failed_reads){--failed_reads;r->failure=ErrorCode::Timeout;return;}
  if(delayed_reads)--delayed_reads;else {cloud_seconds+=deferred_seconds;deferred_seconds=0;}
  const std::string total=omit_time_field?"":std::string(use_record_field?",\"recordReadingTime\":" : ",\"readingTime\":")+std::to_string(cloud_seconds);
  r->body="{\"book\":{\"bookId\":\"book1\",\"chapterUid\":\""+uid+"\",\"chapterOffset\":"+std::to_string(offset)+",\"progress\":"+std::to_string(percent)+",\"updateTime\":"+std::to_string(updated)+total+"}}";return;
 }
 if(q.url.find("/web/book/chapter/e_")!=std::string::npos){assert(q.timeout_ms==60000);cJSON* j=cJSON_Parse(q.body.c_str());assert(j);int ch=chapter_index(str(j,"c"));cJSON_Delete(j);char tail=q.url.back();int part=tail=='0'?0:tail=='1'?1:2;++shard_calls[part];if(part==1&&shard_failures>0){--shard_failures;r->failure=ErrorCode::Timeout;return;}r->body=load(directory+"/c"+std::to_string(ch)+"_"+std::to_string(part));return;}
 if(q.url=="https://weread.qq.com/web/book/read"){
  if(empty_web_record){assert(q.body.find("\"rt\"")==std::string::npos);empty_web_record=keep_empty_after_write;}
  ++read_posts;cJSON* j=cJSON_Parse(q.body.c_str());assert(j);int ch=chapter_index(str(j,"c"));uid="c"+std::to_string(ch);offset=cJSON_GetObjectItem(j,"co")->valueint;percent=cJSON_GetObjectItem(j,"pr")->valueint;++updated;
  if(cJSON* rt=cJSON_GetObjectItem(j,"rt")){
   ++time_posts;const uint32_t seconds=rt->valueint;
   switch(credit){
   case Credit::Immediate:cloud_seconds+=seconds;break;
   case Credit::Flat:break;
   case Credit::Delayed:delayed_reads=1;deferred_seconds=seconds;break;
   case Credit::Partial:cloud_seconds+=seconds/2;break;
   case Credit::Extra:cloud_seconds+=seconds+1;break;
   case Credit::OtherField:cloud_seconds+=seconds;use_record_field=true;break;
   case Credit::Missing:omit_time_field=true;break;
   case Credit::Offline:failed_reads=3;break;
   case Credit::DeniedOnReadback:block_url="getProgress";block_http=403;break;
   case Credit::Moved:cloud_seconds+=seconds;++offset;break;
   case Credit::Reject:cJSON_Delete(j);r->body="{\"succ\":0}";return;
   }
   if(fail_ack_save){rename_failure=true;fail_ack_save=false;}
  }
  cJSON_Delete(j);if(unknown_time){unknown_time=false;r->failure=ErrorCode::Timeout;return;}r->body="{\"succ\":1}";return;
 }
 assert(false && "unexpected protocol request");
}
}
extern "C" {
void folio_pdf_metadata(const char*,char*,size_t,char*,size_t){assert(false && "unexpected PDF metadata in WeRead test");}
esp_err_t nvs_flash_init(){return ESP_OK;}
esp_err_t nvs_open(const char* name,nvs_open_mode_t,nvs_handle_t* h){assert(!strcmp(name,"folio_weread"));*h=1;return ESP_OK;}
void nvs_close(nvs_handle_t){fixture::pending_session.clear();fixture::pending_pause.clear();}
esp_err_t nvs_get_blob(nvs_handle_t,const char* key,void* out,size_t* size){
 assert(!strcmp(key,"session") || !strcmp(key,"access_pause"));auto& data=!strcmp(key,"session")?fixture::stored_session:fixture::stored_pause;if(data.empty())return ESP_ERR_NVS_NOT_FOUND;
 if(!out){*size=data.size();return ESP_OK;}if(*size<data.size())return ESP_FAIL;
 memcpy(out,data.data(),data.size());*size=data.size();return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t,const char* key,const void* data,size_t size){assert(!strcmp(key,"session") || !strcmp(key,"access_pause"));fixture::pause_key=!strcmp(key,"access_pause");const auto* p=(const unsigned char*)data;(fixture::pause_key?fixture::pending_pause:fixture::pending_session).assign(p,p+size);return ESP_OK;}
esp_err_t nvs_erase_key(nvs_handle_t,const char* key){assert(!strcmp(key,"session"));fixture::pause_key=false;fixture::pending_session.clear();return fixture::stored_session.empty()?ESP_ERR_NVS_NOT_FOUND:ESP_OK;}
esp_err_t nvs_commit(nvs_handle_t){++fixture::nvs_commits;if(fixture::nvs_fail_commit)return ESP_FAIL;if(fixture::pause_key)fixture::stored_pause=fixture::pending_pause;else fixture::stored_session=fixture::pending_session;return ESP_OK;}
int folio_test_time_rename(const char* from,const char* to){
 if(fixture::rename_failure){fixture::rename_failure=false;errno=EIO;return -1;}
 struct stat st;if(!lstat(to,&st)){errno=EEXIST;return -1;}if(errno!=ENOENT)return -1;
 return rename(from,to);
}
psa_status_t psa_crypto_init(void){return PSA_SUCCESS;}
psa_status_t psa_hash_compute(psa_algorithm_t alg,const uint8_t* p,size_t n,uint8_t* out,size_t cap,size_t* written){assert(alg==PSA_ALG_SHA_256&&cap>=32);CC_SHA256(p,(CC_LONG)n,out);*written=32;return PSA_SUCCESS;}
int64_t esp_timer_get_time(void){return fixture::tick;}
void folio_network_get_status(folio_network_status_t* out){*out={};out->connected=out->clock_valid=out->running=fixture::station;}
bool folio_network_start_station(char* error,size_t cap){if(error&&cap)*error=0;fixture::station=true;return true;}
bool folio_network_stop(void){fixture::station=false;return true;}
bool folio_network_take_utc(uint32_t*){return false;}
TaskHandle_t xTaskGetCurrentTaskHandle(void){return reinterpret_cast<void*>(1);}
void vTaskDelay(TickType_t delay){fixture::tick+=static_cast<int64_t>(delay)*1000;}
void vTaskDelete(TaskHandle_t){}
BaseType_t xTaskCreate(void (*)(void*),const char*,uint32_t stack,void*,unsigned,TaskHandle_t*){assert(stack>=16384);++fixture::tasks_created;return pdPASS;}
struct fake_queue {size_t size;bool used;unsigned char data[256];};
QueueHandle_t xQueueCreate(unsigned count,unsigned size){assert(count==1&&size<=256);static fake_queue q{};q.size=size;return &q;}
BaseType_t xQueueReset(QueueHandle_t q){static_cast<fake_queue*>(q)->used=false;return pdTRUE;}
BaseType_t xQueueSend(QueueHandle_t q,const void* p,TickType_t){auto* v=static_cast<fake_queue*>(q);if(v->used)return pdFALSE;memcpy(v->data,p,v->size);v->used=true;return pdTRUE;}
BaseType_t xQueueReceive(QueueHandle_t q,void* p,TickType_t){auto* v=static_cast<fake_queue*>(q);if(fixture::stop_worker_on_receive)stopping=true;if(!v->used)return pdFALSE;memcpy(p,v->data,v->size);v->used=false;return pdTRUE;}
int esp_crt_bundle_attach(void*){return 0;}
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* config){
 using namespace fixture;std::string url=config->url;
 media_request=url!="https://img.qpic.cn/cover.png";
 if(media_request){
     media_cfg=config;cover_at=0;sent_cookie=false;
     media_redirect=url=="https://res.weread.qq.com/wrco/test_tar";
     assert(media_redirect || url=="https://fixture.myqcloud.com/image.tar");
     media_data=load(directory+"/images.tar");return reinterpret_cast<esp_http_client_handle_t>(1);
 }
 assert(fixture::cover_test && config->timeout_ms==5000 && config->disable_auto_redirect && config->crt_bundle_attach==esp_crt_bundle_attach);
 assert(std::string(config->url)=="https://img.qpic.cn/cover.png");++fixture::cover_requests;fixture::cover_at=0;return reinterpret_cast<esp_http_client_handle_t>(1);
}
int esp_http_client_set_header(esp_http_client_handle_t,const char* key,const char* value){
 using namespace fixture;
 if(!strcmp(key,"Cookie")){assert(media_redirect && strstr(value,"wr_vid=accountA"));sent_cookie=true;}
 else assert(!strcmp(key,"Referer") && strstr(value,"https://weread.qq.com/web/reader/"));
 return 0;
}
int esp_http_client_set_timeout_ms(esp_http_client_handle_t,int ms){assert(ms==2000);return 0;}
int esp_http_client_close(esp_http_client_handle_t){return 0;}
int esp_http_client_cleanup(esp_http_client_handle_t){return 0;}
int esp_http_client_open(esp_http_client_handle_t,int){return 0;}
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t){using namespace fixture;
 if(media_request){if(media_redirect){assert(sent_cookie);esp_http_client_event_t event{HTTP_EVENT_ON_HEADER,media_cfg->user_data,"Location","https://fixture.myqcloud.com/image.tar"};assert(media_cfg->event_handler(&event)==ESP_OK);}else assert(!sent_cookie);return media_data.size();}
 if(cover_header_waits-->0)return -ESP_ERR_HTTP_EAGAIN;return cover_data.size();}
int esp_http_client_get_status_code(esp_http_client_handle_t){return fixture::media_request && fixture::media_redirect?302:200;}
int esp_http_client_read(esp_http_client_handle_t,char* out,int size){
 if(fixture::media_request){using namespace fixture;size_t n=std::min<size_t>(size,media_data.size()-cover_at);memcpy(out,media_data.data()+cover_at,n);cover_at+=n;return (int)n;}
 if(fixture::cover_body_waits-->0)return -ESP_ERR_HTTP_EAGAIN;
 size_t n=std::min<size_t>(size,fixture::cover_data.size()-fixture::cover_at);memcpy(out,fixture::cover_data.data()+fixture::cover_at,n);fixture::cover_at+=n;return n;
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t){return fixture::cover_at==(fixture::media_request?fixture::media_data:fixture::cover_data).size();}

}
static void test_standalone_epub(){
 using namespace fixture;
 const char* portable=FOLIO_SD_ROOT "/books/Portable [wr-706f727461626c65].epub";
 assert(mkdir(FOLIO_SD_ROOT "/books",0700)==0);
 {std::ifstream in(directory+"/with-cover.epub",std::ios::binary);std::ofstream out(portable,std::ios::binary);assert(in&&out);out<<in.rdbuf();assert(out.good());}
 assert(access(FOLIO_SD_ROOT "/.folio",F_OK)!=0&&errno==ENOENT);
 // Opening the EPUB may create ordinary text caches, never a WeRead ledger.
 char error[192],hidden[256];folio_epub_t epub{};
 assert(folio_epub_prepare(portable,&epub,error,sizeof(error))&&epub.chapter_count>0);folio_epub_free(&epub);
 assert(folio_wr_aux(portable,"",hidden,sizeof(hidden)));
 assert(access(hidden,F_OK)!=0&&errno==ENOENT);
 folio_weread_record(portable,0,0,0);
 assert(folio_weread_flush());
 assert(!record_loaded&&!record_dirty&&!record_error&&!record_path[0]);
 folio_weread_record(portable,3,1,30);assert(folio_weread_flush());
 assert(!record_loaded&&!record_dirty&&!record_error&&!record_path[0]);
 assert(access(hidden,F_OK)!=0&&errno==ENOENT&&read_posts==0&&time_posts==0);
 assert(folio_weread_start(error,sizeof(error))&&tasks_created==1);
 worker_alive=false;assert(folio_weread_stop());stopping=false;station=true;
 // A healthy local download must still record after reading the portable copy.
 login("accountA");select_book();download(0,true);assert(status.can_read);
 const std::string healthy=book_path;
 enable_time(true);folio_weread_record(healthy.c_str(),3,1,60);
 assert(record_dirty&&record.pending==60);
 rename_failure=true;folio_weread_record(portable,6,2,30);assert(record_dirty&&!record_error);
 folio_weread_record(portable,6,2,30);assert(!record_dirty&&folio_weread_flush());
 auto t=ledger();assert(t.pending==60&&t.position==3);
 assert(!record_error&&!record_dirty&&record.pending==60);
 assert(access(hidden,F_OK)!=0&&errno==ENOENT&&read_posts==0&&time_posts==0);
 assert(folio_weread_start(error,sizeof(error))&&tasks_created==2);
 worker_alive=false;assert(folio_weread_stop());stopping=false;station=true;
 // Existing but corrupt ledgers remain fail-closed, even with no cache manifest.
 assert(mkdir(hidden,0700)==0);
 char slot[288];assert(folio_wr_aux(portable,"time.a",slot,sizeof(slot)));
 {std::ofstream out(slot,std::ios::binary);out<<"corrupt acknowledgement";assert(out.good());}
 const std::string corrupt=load(slot);assert(!folio_weread_cache_revision(portable));
 folio_weread_record(portable,0,0,0);assert(record_error&&!folio_weread_flush());
 assert(!folio_weread_start(error,sizeof(error))&&tasks_created==2);
 folio_weread_record(healthy.c_str(),9,3,60);assert(record_error&&!folio_weread_flush());
 assert(load(slot)==corrupt);t=ledger();assert(t.pending==60&&t.position==3);
 assert(read_posts==0&&time_posts==0);
 folio_weread_forget_card();assert(!record_error && !record_loaded);
 folio_weread_record(healthy.c_str(),11,4,23);assert(record_dirty);
 copy(open_path,healthy.c_str());folio_weread_forget_card();
 uint32_t anchor=0;char handoff[256];
 assert(folio_weread_flush() && !folio_weread_take_open(handoff,sizeof(handoff),&anchor));
 t=ledger();assert(t.pending==60 && t.position==3);
 std::puts("Standalone EPUB isolation passed: clean card, zero-second and timed record, flush/start, healthy ledger preservation, corrupt ledger fail-closed; no time POSTs");
}
int main(int argc,char** argv){
 using namespace fixture;assert(argc==2||argc==3);directory=argv[1];for(int i=0;i<4;++i)raw.push_back(load(directory+"/raw"+std::to_string(i)));
 assert(mkdir(FOLIO_SD_ROOT,0700)==0);client.SetCancelCheck({cancelled,nullptr});
 if(argc==3){assert(!strcmp(argv[2],"--standalone"));test_standalone_epub();return 0;}
 // Real NVS store, with only the flash driver simulated. No real credentials.
 Session remembered;copy(remembered.vid,"accountA");copy(remembered.skey,"saved_fixture");copy(remembered.rt,"renew_fixture");
 assert(SaveSession(remembered));int commits=nvs_commits;assert(SaveSession(remembered)&&nvs_commits==commits);
 client.Logout();session_loaded=false;assert(restore_login()&&client.LoggedIn());
 Session restored;assert(client.ExportSession(&restored)&&!strcmp(restored.rt,"renew_fixture"));
 copy(remembered.skey,"rotated_fixture");nvs_fail_commit=true;assert(!SaveSession(remembered));
 assert(LoadSession(&restored)==SessionLoad::Loaded&&!strcmp(restored.skey,"saved_fixture"));
 execute({FOLIO_WR_LOGOUT,0,{}});assert(client.LoggedIn()&&status.state==FOLIO_WR_ERROR);
 nvs_fail_commit=false;execute({FOLIO_WR_LOGOUT,0,{}});assert(!client.LoggedIn()&&LoadSession(&restored)==SessionLoad::Missing);
 assert(SaveSession(remembered));stored_session.back()^=1;assert(LoadSession(&restored)==SessionLoad::Invalid);
 session_loaded=false;assert(!restore_login()&&!client.LoggedIn()&&stored_session.empty());
 memset(remembered.skey,'x',sizeof(remembered.skey));assert(!SaveSession(remembered)&&!client.RestoreSession(remembered));
 // A failed long poll stops, including when an OTP was submitted.
 begin_login();assert(status.state==FOLIO_WR_LOGIN);int poll_before=network_calls;
 login_timeout=true;poll_login(nullptr);assert(status.state==FOLIO_WR_ERROR&&network_calls==poll_before+1);
 tick+=181000000;poll_login(nullptr);assert(status.state==FOLIO_WR_ERROR);
 begin_login();station=false;poll_login(nullptr);assert(status.state==FOLIO_WR_ERROR);station=true;
 begin_login();poll_login("1234");assert(status.state==FOLIO_WR_ERROR);
 begin_login();login_timeout=false;poll_login(nullptr);assert(client.LoggedIn()&&status.qr_url[0]==0&&shelf.order.size()==1);
 // Simulated reboot restores the completed QR session without another QR request.
 assert(LoadSession(&restored)==SessionLoad::Loaded);client.Logout();session_loaded=false;
 int requests_before=network_calls;assert(restore_login()&&client.LoggedIn());fetch_shelf();
 assert(network_calls==requests_before+1&&status.state==FOLIO_WR_SHELF);

 login("accountA");select_book();
 // Navigation cache is account-bound, rejects damage, and is only a hint.
 ShelfIndex cached_shelf;requests_before=network_calls;
 assert(shelf_load(&cached_shelf)&&cached_shelf.order.size()==1&&network_calls==requests_before);
 login("accountB");assert(!shelf_load(&cached_shelf));login("accountA");
 {FILE* f=fopen(SHELF_FILE,"r+b");assert(f);assert(fseek(f,sizeof(shelf_header_t)+3,SEEK_SET)==0);int c=fgetc(f);assert(c!=EOF);assert(fseek(f,-1,SEEK_CUR)==0);assert(fputc(c^1,f)!=EOF);assert(fclose(f)==0);}
 assert(!shelf_load(&cached_shelf));fetch_shelf();assert(shelf_load(&cached_shelf));
 // A stale streaming reply must never publish even the prefix that parsed cleanly.
 partial_shelf=true;fetch_shelf();partial_shelf=false;
 assert(status.state==FOLIO_WR_SHELF && !strcmp(status.items[0].title,"Service Fixture"));
 assert(shelf_load(&cached_shelf) && access(SHELF_FILE ".tmp",F_OK)!=0);
 // Recover an interrupted FAT replacement and load an existing v2 cache.
 assert(rename(SHELF_FILE,SHELF_FILE ".bak")==0 && shelf_load(&cached_shelf));
 {
   shelf_header_t h{SHELF_MAGIC,2,1,0,{}};assert(owner_digest(h.owner));
   shelf_entry_t entry{};copy(entry.id,"book1");copy(entry.title,"Old cache");
   uint32_t hash=shelf_checksum(2166136261u,&h,sizeof(h));h.checksum=shelf_checksum(hash,&entry,sizeof(entry));
   auto f=open_file(SHELF_FILE,"wb");assert(f && fwrite(&h,sizeof(h),1,f.get())==1 && fwrite(&entry,sizeof(entry),1,f.get())==1);
 }
 assert(shelf_load(&shelf) && shelf.legacy);shelf_page(0);assert(!strcmp(status.items[0].title,"Old cache"));
 fetch_shelf();assert(!shelf.legacy);
 // Reopening a recently fetched directory skips the network, but expiry does not.
 int toc_before=toc_calls;choose_book(0);assert(toc_calls==toc_before);
 // Back restores the selected shelf page without HTTP, even while offline;
 // selecting the same book again retains the current TOC cache.
 large_shelf=true;fetch_shelf();assert(shelf.order.size()==6001 && shelf_load(&cached_shelf));
 shelf_page(1000);assert(status.page==1000 && status.item_count==1 && !strcmp(status.items[0].title,"Service Fixture"));
 choose_book(6000);requests_before=network_calls;station=false;execute({FOLIO_WR_RETURN_SHELF,0,{}});
 assert(status.state==FOLIO_WR_SHELF&&status.page==1000&&status.item_count==1&&!status.busy&&network_calls==requests_before);
 execute({FOLIO_WR_SEARCH,0,"lx"});
 assert(status.count==1 && !strcmp(status.items[0].subtitle,"鲁迅"));
 station=true;execute({FOLIO_WR_SELECT_BOOK,0,{}});
 assert(active_book.id=="book1" && status.state==FOLIO_WR_BOOK&&toc_calls==toc_before&&network_calls==requests_before);
 execute({FOLIO_WR_RETURN_SHELF,0,{}});assert(status.count==1 && status.page==0);
 execute({FOLIO_WR_SEARCH,0,"xyz"});assert(status.count==0);
 execute({FOLIO_WR_SEARCH,0,{}});assert(status.count==6001);
 large_shelf=false;fetch_shelf();choose_book(0);
 tick+=301000000;choose_book(0);assert(toc_calls==toc_before+1);
 // Retrying a failed directory resumes that read, never a shelf or a write.
 chapters_fetched=0;toc_failures=1;choose_book(0);assert(status.state==FOLIO_WR_ERROR&&!status.login_required);
 int retry_shelf=shelf_calls,retry_writes=read_posts;execute({FOLIO_WR_RETRY,0,{}});
 assert(status.state==FOLIO_WR_BOOK&&shelf_calls==retry_shelf&&read_posts==retry_writes);
 // A failed refresh keeps the previous shelf without another request.
 int shelf_before=shelf_calls;shelf_failures=1;fetch_shelf();
 assert(shelf_calls==shelf_before+1&&status.state==FOLIO_WR_SHELF&&client.LoggedIn());
 shelf_before=shelf_calls;shelf_failures=3;int writes_before=read_posts;
 fetch_shelf();assert(shelf_calls==shelf_before+1&&status.state==FOLIO_WR_SHELF&&client.LoggedIn()&&shelf.order.size()==1&&read_posts==writes_before);
 shelf_failures=0;select_book();
 // A selected-chapter download publishes only that chapter.
 reader_failures=99;client.Disconnect();download(0,false);assert(status.state==FOLIO_WR_DOWNLOAD_ERROR);
 execute({FOLIO_WR_RETURN_TOC,0,{}});assert(status.state==FOLIO_WR_BOOK);
 reader_failures=99;download(0,false);assert(status.state==FOLIO_WR_DOWNLOAD_ERROR);
 reader_failures=0;execute({FOLIO_WR_RETRY_DOWNLOAD,0,{}});assert(status.state==FOLIO_WR_BOOK&&status.can_read);
 int first_before=shard_calls[0],middle_before=shard_calls[1],last_before=shard_calls[2];shard_failures=1;
 download(0,false);assert(status.state==FOLIO_WR_DOWNLOAD_ERROR&&shard_calls[0]==first_before+1&&shard_calls[1]==middle_before+1&&shard_calls[2]==last_before);
 execute({FOLIO_WR_RETRY_DOWNLOAD,0,{}});assert(status.can_read && shard_calls[2]==last_before+1);
 const std::string path=book_path;assert(path.find("[wr-626f6f6b31].epub")!=std::string::npos);
 assert(status.completed==1 && status.total==1);
 const char* presence_ids[]={"c0","c1","missing"};bool hints[3]={};
 assert(folio_weread_cache_presence(book_path,presence_ids,3,hints)&&hints[0]&&!hints[1]&&!hints[2]);
 int no_cover=cover_requests;choose_book(0);book_page(0);assert(cover_requests==no_cover && status.can_read);
 assert(status.items[0].cached&&!status.items[1].cached);
 assert(folio_weread_cache_chapter_available(book_path,chapters[0].uid.c_str()));
 assert(!folio_weread_cache_chapter_available(book_path,chapters[1].uid.c_str()));
 assert(!folio_weread_cache_chapter_available(book_path,chapters[2].uid.c_str()));
 forget_record();folio_weread_record(path.c_str(),0,0,0);assert(folio_weread_flush());
 enable_time(true);forget_record();folio_weread_record(path.c_str(),3,1,12);assert(folio_weread_flush());
 // Open directly from the local shelf after a cold boot, with Wi-Fi off.
 forget_record();client.Logout();session_loaded=false;station=false;requests_before=network_calls;
 folio_weread_record(path.c_str(),3,1,8);assert(folio_weread_flush());
 folio_weread_record(path.c_str(),3,1,0);assert(!record_dirty);
 assert(!client.LoggedIn() && network_calls==requests_before);
 station=true;assert(restore_login());
 auto t=ledger();assert(t.pending==20&&t.enabled);uint8_t owner_a[32];memcpy(owner_a,t.owner,32);
 // Cover is independently fetched, tolerates EAGAIN and reuses the saved image.
 cover_test=true;cover_data=load("tools/tests/fixtures/ui-cover-light.png");cover_header_waits=2;cover_body_waits=2;
 Book cover_book=active_book;cover_book.cover="https://img.qpic.cn/cover.png";
 int cover_before=cover_requests;bool changed=false;assert(fetch_cover(cover_book,&changed)&&changed&&cover_requests==cover_before+1);
 assert(fetch_cover(cover_book,&changed)&&!changed&&cover_requests==cover_before+1);
 char hidden_cover[256];assert(folio_wr_aux(path.c_str(),"cover.png",hidden_cover,sizeof(hidden_cover)));std::string cover_path=hidden_cover;assert(load(cover_path)==cover_data);
 char exported[256],export_error[192];assert(folio_weread_cache_export(path.c_str(),exported,sizeof(exported),export_error,sizeof(export_error)));
 {std::ifstream in(exported,std::ios::binary);std::ofstream out(directory+"/with-cover.epub",std::ios::binary);out<<in.rdbuf();}
 folio_epub_t epub{};if(!folio_epub_prepare(exported,&epub,export_error,sizeof(export_error))){fprintf(stderr,"EPUB prepare: %s\n",export_error);assert(false);}assert(epub.chapter_count>=1);folio_epub_free(&epub);
 assert(unlink(cover_path.c_str())==0);
 cover_book.cover="https://evil.example/cover.png";assert(!fetch_cover(cover_book)&&cover_requests==cover_before+1);cover_test=false;
 // Logout and a different account preserve local position, but cannot add A's seconds.
 execute({FOLIO_WR_LOGOUT,0,{}});forget_record();folio_weread_record(path.c_str(),6,2,30);assert(folio_weread_flush());
 copy(book_path,path.c_str());t=ledger();assert(t.pending==20&&t.position==6);
 login("accountB");select_book();forget_record();folio_weread_record(path.c_str(),9,3,40);assert(folio_weread_flush());
 t=ledger();assert(t.pending==20&&t.position==9&&!memcmp(t.owner,owner_a,32));
 // A partial download uses the entire catalog for percent, and the exact chapter for position.
 login("accountA");select_book();forget_record();folio_weread_record(path.c_str(),0,0,0);assert(folio_weread_flush());
 folio_weread_position_t anchor{};char error[192];assert(folio_weread_cache_local_to_cloud(book_path,0,&anchor,error,sizeof(error)));
 uid=anchor.chapter_uid;offset=anchor.offset_utf16;updated=10;
 check_sync();assert(status.sync_local&&status.sync_cloud);
 chapters.back().has_word_count=false;check_sync();assert(!status.sync_local&&status.sync_cloud);
 int sent=read_posts;upload(false);upload(true);assert(read_posts==sent);
 chapters.back().has_word_count=true;
 forget_record();folio_weread_record(path.c_str(),12,99,0);assert(folio_weread_flush());
 check_sync();assert(status.sync_local);upload(false);
 assert(read_posts==sent+1 && uid=="c0" && percent>0 && percent<25);
 // Fetch the remaining chapter and reselect via the encoded cache-path API.
 download(0,true);select_book();assert(status.can_read&&complete_cache_size());
 chapters.back().has_word_count=false;
 check_sync();assert(status.sync_local && local_percent==(int)(ledger().position*100/complete_cache_size()));
 chapters.back().has_word_count=true;
 {
     folio_epub_t portable{};assert(folio_epub_prepare(path.c_str(),&portable,error,sizeof(error)));
     const std::string text=load(portable.text_path);const size_t at=text.find('\x1e');assert(at!=std::string::npos);
     std::string key=text.substr(at+1,16);size_t size=0;uint8_t* art=folio_epub_illustration(path.c_str(),key.c_str(),&size);
     assert(art && std::string((char*)art,size)==load("tools/tests/fixtures/ui-cover-light.png"));
     free(art);folio_epub_free(&portable);
 }
 forget_record();folio_weread_record(path.c_str(),0,0,40);assert(folio_weread_flush());t=ledger();assert(t.pending==60);
 check_sync();assert(status.sync_local&&status.sync_cloud);
 time_only=true;check_sync();assert(status.sync_cloud&&!status.sync_local);
 int untouched=read_posts;upload_sync();use_cloud();auto saved_time=ledger();
 assert(!open_path[0]&&saved_time.cloud_valid&&saved_time.cloud_seconds==47&&saved_time.position==t.position&&saved_time.pending==60&&read_posts==untouched);
 time_only=false;offset=0;check_sync();use_cloud();assert(open_path[0]&&open_byte==0);open_path[0]=0;
 // No time may be sent until the first position was independently read back.
 empty_web_record=true;keep_empty_after_write=true;check_sync();assert(status.sync_local&&status.sync_cloud);
 int initial_time_posts=time_posts;upload_sync();
 assert(status.state==FOLIO_WR_ERROR&&read_posts==untouched+1&&time_posts==initial_time_posts&&ledger().pending==60);
 keep_empty_after_write=false;check_sync();empty_web_record=false;upload_sync();
 assert(status.state==FOLIO_WR_ERROR&&read_posts==untouched+1&&ledger().pending==60);
 empty_web_record=true;check_sync();upload(false);
 assert(!empty_web_record && read_posts==untouched+2 && time_posts==initial_time_posts && ledger().pending==60);
 assert(status.state==FOLIO_WR_SYNC && status.sync_cloud && cloud_position_ready && strstr(status.cloud_position,"Chapter 0"));
 untouched=read_posts;
 offset=anchor.offset_utf16;check_sync();phone_moves_during_verify=true;upload_sync();
 assert(!phone_moves_during_verify&&status.state==FOLIO_WR_ERROR&&read_posts==untouched&&ledger().pending==60);
 check_sync();phone_moves_during_verify=true;upload(false);
 assert(!phone_moves_during_verify&&status.state==FOLIO_WR_ERROR&&read_posts==untouched);
 offset=anchor.offset_utf16;check_sync();
 // Manual direction: viewing sync sends no writes; stale cloud state blocks either direction.
 int manual_posts=read_posts;++updated;upload(false);
 assert(read_posts==manual_posts&&status.state==FOLIO_WR_ERROR);
 check_sync();++updated;use_cloud();assert(!open_path[0]&&status.state==FOLIO_WR_ERROR);
 check_sync();assert(read_posts==manual_posts);upload(false);
 assert(read_posts==manual_posts&&status.state!=FOLIO_WR_ERROR); // Already equal: no redundant write.
 offset+=3;++updated;check_sync();upload(false);
 assert(read_posts==manual_posts+1&&status.state!=FOLIO_WR_ERROR);
 check_sync();use_cloud();assert(open_path[0]);open_path[0]=0;
 check_sync();
 // Server ACK succeeds, then the *real* ledger's acknowledgement rename fails.
 fail_ack_save=true;int time_before=time_posts;upload(true);assert(time_posts==time_before+1&&status.state==FOLIO_WR_ERROR);
 // Simulate reboot of service RAM. Persisted intent must reload as uncertain.
 record_loaded=record_dirty=record_error=false;record_path[0]=0;record={};client.Logout();login("accountA");select_book();
 t=ledger();assert(t.pending==0&&t.inflight==0&&t.uncertain==60&&t.confirmed==0);
 check_sync();assert(status.sync_local);time_before=time_posts;upload(true);assert(time_posts==time_before);
 // Preview uses only the progress GET: source downloads are deferred until a direction is chosen.
 int shards_before=shard_calls[0]+shard_calls[1]+shard_calls[2];check_sync();
 assert(shards_before==shard_calls[0]+shard_calls[1]+shard_calls[2]);
 assert(status.cloud_time_available && status.cloud_total_seconds==cloud_seconds);
 t=ledger();uint64_t pending_before=t.pending,confirmed_before=t.confirmed,uncertain_before=t.uncertain;
 use_cloud();open_path[0]=0;t=ledger();
 assert(t.cloud_valid && t.cloud_seconds==cloud_seconds && t.pending==pending_before && t.confirmed==confirmed_before && t.uncertain==uncertain_before);
 // Expiry has a finite error state and cannot keep writing or spinning until an explicit relogin.
 expire_progress=true;check_sync();assert(status.state==FOLIO_WR_PAUSED && status.login_required && !status.busy);
 requests_before=network_calls;execute({FOLIO_WR_UPLOAD_SYNC,0,{}});assert(network_calls==requests_before);
 copy(requested_sync_path,path.c_str());execute({FOLIO_WR_RELOGIN,0,{}});assert(network_calls==requests_before);
 execute({FOLIO_WR_RESUME,0,{}});
 assert(status.state==FOLIO_WR_LOGIN && !status.login_required && shelf.order.empty());
 expire_progress=false;int before_direct_shelf=shelf_calls;poll_login(nullptr);
 assert(status.state==FOLIO_WR_SYNC && shelf_calls==before_direct_shelf && !strcmp(requested_sync_path,path.c_str()));
 // A POST receipt with a flat total must not clear the entire 601-second queue.
 forget_record();folio_weread_record(path.c_str(),0,0,601);assert(folio_weread_flush());
 empty_web_record=true;credit=Credit::Flat;
 check_sync();time_before=time_posts;upload_sync();t=ledger();
 assert(time_posts==time_before+1 && t.pending==301 && t.confirmed==confirmed_before && t.uncertain==uncertain_before+300);
 assert(t.cloud_valid && t.cloud_seconds==cloud_seconds && status.state==FOLIO_WR_SYNC && strstr(status.message,"未确认"));
 assert(status.pending_seconds==301 && status.uncertain_seconds==t.uncertain && !status.busy);
 check_sync();assert(time_posts==time_before+1);
 credit=Credit::Immediate;upload_sync();t=ledger();
 assert(time_posts==time_before+3 && t.pending==0 && t.confirmed==confirmed_before+301 && t.uncertain==uncertain_before+300);
 assert(strstr(status.message,"增加 301 秒"));
 upload_sync();assert(time_posts==time_before+3 && strstr(status.message,"没有待提交"));
 upload(true);assert(!status.busy && strstr(status.message,"没有待提交"));
 enable_time(false);upload_sync();assert(time_posts==time_before+3 && strstr(status.message,"记录已关闭"));enable_time(true);

 auto add_time=[&](unsigned seconds){
     forget_record();folio_weread_record(path.c_str(),0,0,seconds);assert(folio_weread_flush());check_sync();
 };
 // No baseline leaves every second pending. A delayed counter ends this upload.
 add_time(601);time_before=time_posts;
 enable_time(false);execute({FOLIO_WR_UPLOAD_SYNC,0,{}});assert(time_posts==time_before && ledger().pending==601 && strstr(status.message,"记录已关闭"));
 enable_time(true);omit_time_field=true;upload_sync();t=ledger();
 assert(time_posts==time_before && t.pending==601 && !status.cloud_time_available);
 omit_time_field=false;check_sync();credit=Credit::Delayed;const unsigned reads=progress_reads;
 confirmed_before=t.confirmed;upload_sync();t=ledger();
 assert(time_posts==time_before+1 && progress_reads==reads+2 && t.pending==301 && t.confirmed==confirmed_before);
 check_sync();credit=Credit::Immediate;upload_sync();t=ledger();
 assert(time_posts==time_before+3 && t.pending==0 && t.confirmed==confirmed_before+301);
 assert(t.cloud_valid && t.cloud_seconds==cloud_seconds && status.cloud_total_seconds==cloud_seconds);
 std::puts("WeRead time credit passed: flat total quarantines 300s and retains 301s; delayed total stops after one readback");
 // Both upload entry points verify the counter, source field and position. Ambiguous chunks survive a reload.
 for(auto mode:{Credit::Flat,Credit::Partial,Credit::Extra,Credit::OtherField,Credit::Missing,Credit::Offline,Credit::Moved}){
     credit=mode;add_time(20);auto before=ledger();time_before=time_posts;execute({FOLIO_WR_UPLOAD_TIME,0,{}});
     t=ledger();assert(time_posts==time_before+1 && t.pending==0 && t.confirmed==before.confirmed && t.uncertain==before.uncertain+20);
     assert(!status.busy && status.uncertain_seconds==t.uncertain);
     if(mode==Credit::Moved){assert(status.state==FOLIO_WR_ERROR);--offset;}
     omit_time_field=use_record_field=false;failed_reads=0;
     check_sync();upload(true);assert(time_posts==time_before+1);
 }
 add_time(20);credit=Credit::Reject;time_before=time_posts;t=ledger();upload(true);
 assert(ledger().pending==20 && ledger().uncertain==t.uncertain && time_posts==time_before+1);
 use_record_field=true;credit=Credit::Immediate;check_sync();upload(true);
 assert(time_posts==time_before+2 && ledger().pending==0 && ledger().confirmed==t.confirmed+20);
 // A denial after the POST quarantines only the sent chunk. Neither reopening
 // the sync view nor recovering the account may replay it.
 credit=Credit::DeniedOnReadback;add_time(20);time_before=time_posts;t=ledger();upload(true);
 assert(status.state==FOLIO_WR_PAUSED && time_posts==time_before+1 && !ledger().pending && ledger().uncertain==t.uncertain+20);
 requests_before=network_calls;execute({FOLIO_WR_UPLOAD_SYNC,0,{}});assert(requests_before==network_calls);
 block_http=0;credit=Credit::Immediate;execute({FOLIO_WR_RESUME,0,{}});
 assert(time_posts==time_before+1 && status.state==FOLIO_WR_SYNC);
 use_record_field=false;uncertain_before=ledger().uncertain;
 // A possibly accepted write is quarantined exactly once; later chunks are not sent.
 forget_record();folio_weread_record(path.c_str(),0,0,601);assert(folio_weread_flush());check_sync();
 time_before=time_posts;unknown_time=true;upload_sync();t=ledger();
 assert(time_posts==time_before+1 && t.pending==301 && t.uncertain==uncertain_before+300);
 int retry_posts=read_posts;execute({FOLIO_WR_RETRY,0,{}});assert(status.state==FOLIO_WR_SYNC&&read_posts==retry_posts);
 requested_sync_path[0]=0;
 // Confirmed cloud handoff is removed by logout before it can be consumed.
 check_sync();use_cloud();assert(open_path[0]);execute({FOLIO_WR_LOGOUT,0,{}});
 char opened[256];uint32_t position;assert(!folio_weread_take_open(opened,sizeof(opened),&position));
 // A new session also discards any previous handoff; fake xTaskCreate never runs a worker.
 login("accountA");select_book();check_sync();use_cloud();assert(open_path[0]);
 assert(folio_weread_start(error,sizeof(error))&&tasks_created==1);assert(!folio_weread_take_open(opened,sizeof(opened),&position));
 // Relogin is accepted even while a network operation is busy, without touching Client on this thread.
 assert(folio_weread_command(FOLIO_WR_RELOGIN,0,nullptr) && relogin_requested.load());
 relogin_requested=false;worker_alive=false;assert(folio_weread_stop());
 assert(!folio_weread_start_sync("/not-a-book.epub",error,sizeof(error)));
 assert(folio_weread_start_sync(path.c_str(),error,sizeof(error)) && tasks_created==2 && !strcmp(requested_sync_path,path.c_str()));
 worker_alive=false;assert(folio_weread_stop());
 // A denial in the middle of a download keeps both later shards and media idle.
 station=true;stopping=false;requested_sync_path[0]=0;select_book();block_url="/web/book/chapter/e_1";block_http=403;
 first_before=shard_calls[0];last_before=shard_calls[2];int covers_before=cover_requests;
 download(0,false);
 assert(status.state==FOLIO_WR_PAUSED && shard_calls[0]==first_before+1 && shard_calls[2]==last_before && cover_requests==covers_before);
 block_http=0;execute({FOLIO_WR_RESUME,0,{}});
 // A shelf rejection cannot renew, replay or send a queued command. A reboot
 // restores the pause before doing any account I/O, including a direct sync.
 for(int http:{401,403,429}){
     station=true;stopping=false;block_url="/web/shelf/sync";block_http=http;
     requests_before=network_calls;fetch_shelf();
     assert(status.state==FOLIO_WR_PAUSED && network_calls==requests_before+1);
     for(auto cmd:{FOLIO_WR_RELOGIN,FOLIO_WR_NEW_QR,FOLIO_WR_REFRESH,FOLIO_WR_RETRY,FOLIO_WR_UPLOAD_SYNC})
         execute({cmd,0,{}});
     assert(network_calls==requests_before+1);
     access_pause=AccessPause::None;retry_after_utc=0;login_required=false;session_loaded=false;
     assert(folio_weread_start_sync(path.c_str(),error,sizeof(error)));
     stop_worker_on_receive=true;worker(nullptr);stop_worker_on_receive=false;
     assert(status.state==FOLIO_WR_PAUSED && network_calls==requests_before+1 && !worker_alive);
     stopping=false;station=true;block_http=0;
     if(http==429){
         execute({FOLIO_WR_RESUME,0,{}});
         assert(network_calls==requests_before+1 && access_pause==AccessPause::RateLimited && retry_after_utc>std::time(nullptr));
         retry_after_utc=(uint32_t)std::time(nullptr)-1; // Model the server deadline passing.
     }
     execute({FOLIO_WR_RESUME,0,{}});
     if(http==401)poll_login(nullptr);
     assert(access_pause==AccessPause::None && network_calls>requests_before+1);
 }
 std::puts("HTTP 401/403/429: one request, zero repeats after queued actions, re-entry and simulated reboot");
 std::printf("WeRead service integration passed: actual client/cache/storage/time; account isolation, partial-cache gate, lost ACK persistence, and stale handoff lifecycle (%d mock requests)\n",network_calls);
}
