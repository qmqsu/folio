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
static int percent=0, read_posts=0, network_calls=0;
static bool rename_failure=false;
static int64_t tick=1000000;
static bool station=true;
static bool reject_station,rotate_on_shelf;
static int station_starts,media_status;
static int tasks_created=0;
static bool login_timeout, expire_progress;
static bool time_only, phone_moves_during_verify;
static bool empty_web_record, keep_empty_after_write;
static unsigned progress_reads;
static bool media_request,media_redirect,sent_cookie;
static int media_requests;
static const esp_http_client_config_t* media_cfg;
static std::string media_data;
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
// A 1.0.16 record with a valid bookmark and unresolved duration submissions.
static std::string legacy_record(const char* identity,uint64_t revision,const uint8_t owner[32]) {
 std::string bytes(128,'\0');
 auto put=[&](size_t at,uint64_t value,unsigned size=4){
     for(unsigned i=0;i<size;++i)bytes[at+i]=(char)(value>>(i*8));
 };
 auto crc=[](const char* p,size_t n){
     uint32_t sum=UINT32_MAX;
     while(n--){sum^=(uint8_t)*p++;for(unsigned i=0;i<8;++i)sum=(sum>>1)^((0u-(sum&1u))&0xedb88320u);}
     return ~sum;
 };
 bytes.replace(0,8,"FOLIORT1");put(8,1);put(12,17);put(16,3);put(20,2);put(24,revision,8);
 put(32,315);put(48,600);put(64,172);put(68,1);memcpy(&bytes[72],owner,32);
 put(108,crc(identity,strlen(identity)));put(124,crc(bytes.data(),124));return bytes;
}
static std::string str(cJSON* j,const char* name){cJSON* v=cJSON_GetObjectItem(j,name);assert(cJSON_IsString(v));return v->valuestring;}
static int chapter_index(const std::string& encoded){for(int i=0;i<4;++i)if(folio::weread::crypto::EncodeId("c"+std::to_string(i))==encoded)return i;assert(false);return -1;}
static std::string toc(){std::string out="{\"data\":[{\"bookId\":\"book1\",\"updated\":[";for(int i=0;i<4;++i){if(i)out+=',';out+="{\"chapterUid\":\"c"+std::to_string(i)+"\",\"chapterIdx\":"+std::to_string(i)+",\"title\":\"Chapter "+std::to_string(i)+"\",\"wordCount\":40";if(i==3)out+=",\"tar\":\"https://res.weread.qq.com/wrco/test_tar\"";out+="}";}return out+"]}]}";}
static void login(const char* id){
 account=id;Error error;QrSession session;QrState state;
 assert(client.BeginQrLogin(&session,&error));assert(client.PollQrLogin(session,"",&state,&error)&&state==QrState::Complete);
}
static void select_book(){fetch_shelf();assert(shelf.order.size()==1);choose_book(0);assert(selected==0&&chapters.size()==4);}
static void forget_record(){assert(folio_weread_flush());record_loaded=false;record_dirty=false;record_error=false;record_path[0]=0;record={};}
static folio_weread_bookmark_t ledger(){folio_weread_bookmark_t t{};assert(load_bookmark(&t,false));return t;}
}
namespace folio::weread {
void EspTransportDisconnect() noexcept {}
void EspTransport(const HttpRequest& q,HttpResponse* r,CancelCheck cancel,void*){
 using namespace fixture;++network_calls;assert(!cancel());assert(q.url.rfind("https://weread.qq.com/",0)==0);
 r->status=200;r->sent=true;
 if(block_http && q.url.find(block_url)!=std::string::npos){r->status=block_http;if(block_http==429)r->retry_after_utc=RetryAfterUtc("3600",std::time(nullptr));return;}
 if(q.url.find("getLoginUid")!=std::string::npos){r->body="{\"uid\":\"fixture_qr\"}";return;}
 if(q.url.find("getLoginInfo")!=std::string::npos){assert(q.timeout_ms>0 && q.timeout_ms<=(q.url.find("&otp=")!=std::string::npos?30000u:kQrWindowMs));if(login_timeout){r->failure=ErrorCode::Timeout;return;}r->body="{\"succeed\":true}";r->set_cookies={"wr_vid="+account,"wr_skey=NO_REAL_ACCOUNT"};return;}
 assert(q.cookie.find("wr_vid="+account)!=std::string::npos);
 if(q.url.find("shelf/sync")!=std::string::npos){++shelf_calls;if(shelf_failures>0){--shelf_failures;r->failure=ErrorCode::Transport;return;}assert(q.consume);
   if(rotate_on_shelf)r->set_cookies={"wr_skey=NEXT","wr_rt=NEXT_REFRESH"};
   auto feed=[&](const std::string& text){r->failure=q.consume(q.consume_context,text.data(),text.size());assert(r->failure==ErrorCode::None);};
   feed("{\"books\":[");
   if(large_shelf)for(int i=0;i<6000;++i)feed("{\"bookId\":\"b"+std::to_string(i)+"\",\"title\":\"Test\",\"description\":\""+std::string(400,'x')+"\"},");
   if(partial_shelf){
       feed(R"({"bookId":"partial"},)");r->failure=ErrorCode::Transport;return;
   }
   feed(R"({"bookId":"book1","title":"Service Fixture","author":"鲁迅"}]})");return;}
 if(q.url.find("chapterInfos")!=std::string::npos){++toc_calls;if(toc_failures>0){--toc_failures;r->failure=ErrorCode::Transport;return;}r->body=toc();return;}
 if(q.url.find("/web/reader/")!=std::string::npos){if(reader_failures>0){--reader_failures;r->failure=ErrorCode::Connection;return;}assert(q.timeout_ms==60000);r->body=R"({"psvts":"fixture_ps","pclts":"fixture_pc","token":"fixture_token"})";return;}
 if(time_only && q.url.find("/web/book/getProgress")!=std::string::npos){r->body=R"({"book":{"bookId":"book1","recordReadingTime":47}})";return;}
 if(empty_web_record && q.url.find("/web/book/getProgress")!=std::string::npos){r->body=R"({"bookId":"book1","book":{"recordReadingTime":0},"canFreeRead":0})";return;}
 if(phone_moves_during_verify && q.url.find("/web/book/chapter/e_")!=std::string::npos){++updated;++offset;phone_moves_during_verify=false;}
 if(q.url.find("/web/book/getProgress")!=std::string::npos){
  ++progress_reads;
  if(expire_progress){r->status=401;r->body="{}";return;}
  const std::string root="",total=",\"readingTime\":43";
  r->body="{"+root+"\"book\":{\"bookId\":\"book1\",\"chapterUid\":\""+uid+"\",\"chapterOffset\":"+std::to_string(offset)+",\"progress\":"+std::to_string(percent)+",\"updateTime\":"+std::to_string(updated)+",\"synckey\":"+std::to_string(updated)+total+"}}";return;
 }
 if(q.url.find("/web/book/chapter/e_")!=std::string::npos){assert(q.timeout_ms==60000);cJSON* j=cJSON_Parse(q.body.c_str());assert(j);int ch=chapter_index(str(j,"c"));cJSON_Delete(j);char tail=q.url.back();int part=tail=='0'?0:tail=='1'?1:2;++shard_calls[part];if(part==1&&shard_failures>0){--shard_failures;r->failure=ErrorCode::Timeout;return;}r->body=load(directory+"/c"+std::to_string(ch)+"_"+std::to_string(part));return;}
 if(q.url=="https://weread.qq.com/web/book/read"){
  if(empty_web_record){assert(q.body.find("\"rt\"")==std::string::npos);empty_web_record=keep_empty_after_write;}
  ++read_posts;
  cJSON* j=cJSON_Parse(q.body.c_str());assert(j);int ch=chapter_index(str(j,"c"));uid="c"+std::to_string(ch);offset=cJSON_GetObjectItem(j,"co")->valueint;percent=cJSON_GetObjectItem(j,"pr")->valueint;++updated;
  assert(!cJSON_GetObjectItem(j,"rt"));cJSON_Delete(j);
  r->body="{\"succ\":true,\"synckey\":"+std::to_string(updated)+"}";return;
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
bool folio_network_start_station(char* error,size_t cap){
 ++fixture::station_starts;
 if(fixture::reject_station){snprintf(error,cap,"Offline");return false;}
 if(error&&cap)*error=0;fixture::station=true;return true;
}
bool folio_network_stop(void){fixture::station=false;return true;}
folio_utc_source_t folio_network_take_utc(uint32_t*){return FOLIO_UTC_NONE;}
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
     ++media_requests;
     media_cfg=config;cover_at=0;sent_cookie=false;
     media_redirect=url=="https://res.weread.qq.com/wrco/test_tar";
     if(url=="https://img.qpic.cn/direct%20image.jpg?a=1&b=2")
         media_data=load("tools/tests/fixtures/ui-cover-letter.jpg");
     else {
         assert(media_redirect || url=="https://fixture.myqcloud.com/image.tar");
         media_data=load(directory+"/images.tar");
     }
     return reinterpret_cast<esp_http_client_handle_t>(1);
 }
 assert(fixture::cover_test && config->timeout_ms==5000 && config->disable_auto_redirect && config->crt_bundle_attach==esp_crt_bundle_attach);
 assert(std::string(config->url)=="https://img.qpic.cn/cover.png");++fixture::cover_requests;fixture::cover_at=0;return reinterpret_cast<esp_http_client_handle_t>(1);
}
int esp_http_client_set_header(esp_http_client_handle_t,const char* key,const char* value){
 using namespace fixture;
 if(!strcmp(key,"Cookie")){assert(media_redirect && strstr(value,"wr_vid=accountA"));sent_cookie=true;}
 else if(!strcmp(key,"Accept"))assert(strstr(value,"image/png") && strstr(value,"image/jpeg"));
 else if(!strcmp(key,"Accept-Encoding"))assert(!strcmp(value,"identity"));
 else if(!strcmp(key,"Origin"))assert(!strcmp(value,"https://weread.qq.com"));
 else assert(!strcmp(key,"Referer") && strstr(value,"https://weread.qq.com/web/reader/"));
 return 0;
}
int esp_http_client_set_timeout_ms(esp_http_client_handle_t,int ms){assert(ms==2000);return 0;}
int esp_http_client_close(esp_http_client_handle_t){return 0;}
int esp_http_client_cleanup(esp_http_client_handle_t){return 0;}
int esp_http_client_open(esp_http_client_handle_t,int){return 0;}
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t){using namespace fixture;
 if(media_request){if(media_redirect){assert(sent_cookie);esp_http_client_event_t event{HTTP_EVENT_ON_HEADER,media_cfg->user_data,"Location","//fixture.myqcloud.com/image.tar"};assert(media_cfg->event_handler(&event)==ESP_OK);}else assert(!sent_cookie);return media_data.size();}
 if(cover_header_waits-->0)return -ESP_ERR_HTTP_EAGAIN;return cover_data.size();}
int esp_http_client_get_status_code(esp_http_client_handle_t){return fixture::media_request && fixture::media_redirect?(fixture::media_status?fixture::media_status:302):200;}
int esp_http_client_read(esp_http_client_handle_t,char* out,int size){
 if(fixture::media_request){using namespace fixture;size_t n=std::min<size_t>(size,media_data.size()-cover_at);memcpy(out,media_data.data()+cover_at,n);cover_at+=n;return (int)n;}
 if(fixture::cover_body_waits-->0)return -ESP_ERR_HTTP_EAGAIN;
 size_t n=std::min<size_t>(size,fixture::cover_data.size()-fixture::cover_at);memcpy(out,fixture::cover_data.data()+fixture::cover_at,n);fixture::cover_at+=n;return n;
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t){return fixture::cover_at==(fixture::media_request?fixture::media_data:fixture::cover_data).size();}

}
static void test_saved_login_lifecycle(){
 using namespace fixture;
 char error[192]; Session saved;
 stopping=false;requested_sync_path[0]=0;station=true;
 begin_login();rotate_on_shelf=true;poll_login(nullptr);rotate_on_shelf=false;
 assert(status.state==FOLIO_WR_SHELF && LoadSession(&saved)==SessionLoad::Loaded);
 assert(!strcmp(saved.skey,"NEXT") && !strcmp(saved.rt,"NEXT_REFRESH"));
 int requests=network_calls, commits=nvs_commits;
 for(int boot=0;boot<3;++boot){
     // Reopen first in RAM and then with only the saved NVS record.
     if(boot){client.Logout();session_loaded=false;}
     assert(folio_weread_start(error,sizeof(error)));
     stop_worker_on_receive=true;worker(nullptr);stop_worker_on_receive=false;
     assert(status.state==FOLIO_WR_SHELF && status.logged_in && status.item_count==1);
     assert(folio_weread_stop() && network_calls==requests && nvs_commits==commits);
     assert(client.ExportSession(&saved) && !strcmp(saved.skey,"NEXT") && !strcmp(saved.rt,"NEXT_REFRESH"));
 }
 // Exercise the UI command queue without racing the simulated worker.
 stopping=false;worker_alive=true;status.running=true;
 int starts=station_starts;
 Command cmd{};
 assert(folio_weread_command(FOLIO_WR_PAGE,0,nullptr) && xQueueReceive(commands,&cmd,0));
 assert(station_starts==starts && !station && !cmd.restarted_station);
 status.busy=false;reject_station=true;
 assert(!folio_weread_command(FOLIO_WR_REFRESH,0,nullptr) && status.state==FOLIO_WR_ERROR);
 assert(!status.busy && status.logged_in && !status.login_required && network_calls==requests);
 reject_station=false;
 assert(folio_weread_command(FOLIO_WR_RETRY,0,nullptr) && xQueueReceive(commands,&cmd,0));
 assert(station_starts==starts+2 && station && cmd.restarted_station);
 execute(cmd);++requests;assert(status.state==FOLIO_WR_SHELF && network_calls==requests);
 assert(folio_weread_command(FOLIO_WR_REFRESH,0,nullptr) && xQueueReceive(commands,&cmd,0));
 assert(station_starts==starts+2 && !cmd.restarted_station);
 execute(cmd);++requests;assert(status.state==FOLIO_WR_SHELF && network_calls==requests);
 worker_alive=false;status.running=false;
 // An asset rejection is still a hard stop. Even across a reboot it must
 // not erase the unrelated confirmed session on manual resume.
 choose_book(0);media_status=401;requests=network_calls;
 assert(!fetch_media(chapters[3].resource_tar,chapters[3],FOLIO_SD_ROOT "/failed-image",65536));
 media_status=0;
 assert(status.state==FOLIO_WR_PAUSED && !status.login_required && access_pause==AccessPause::Denied);
 client.Logout();session_loaded=false;access_pause=AccessPause::None;
 assert(folio_weread_start(error,sizeof(error)));
 stop_worker_on_receive=true;worker(nullptr);stop_worker_on_receive=false;
 assert(status.state==FOLIO_WR_PAUSED && network_calls==requests && !status.login_required);
 stopping=false;execute({FOLIO_WR_RESUME,0,{}});
 assert(status.state==FOLIO_WR_SHELF && network_calls==requests+1 && client.LoggedIn());
 assert(LoadSession(&saved)==SessionLoad::Loaded && !strcmp(saved.skey,"NEXT"));
 // A rejected replacement attempt does not invalidate the previous account.
 begin_login();block_url="getLoginInfo";block_http=401;poll_login(nullptr);block_http=0;
 assert(status.state==FOLIO_WR_PAUSED && !status.login_required && !client.LoggedIn());
 requests=network_calls;execute({FOLIO_WR_RESUME,0,{}});
 assert(network_calls==requests+1 && status.state==FOLIO_WR_SHELF);
 assert(client.ExportSession(&saved) && !strcmp(saved.skey,"NEXT"));
 // The account was confirmed, but the book's sync cache disappeared.
 copy(requested_sync_path,FOLIO_SD_ROOT "/books/Missing [wr-6d697373696e67].epub");
 begin_login();poll_login(nullptr);requests=network_calls;
 assert(status.state==FOLIO_WR_ERROR && status.logged_in);
 execute({FOLIO_WR_RETRY,0,{}});
 assert(status.state==FOLIO_WR_ERROR && status.logged_in && network_calls==requests);
 requested_sync_path[0]=0;
 std::puts("Saved login survives cookie rotation, service re-entry, reboot, offline retry, resource and provisional QR denials");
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
 folio_weread_record(portable,0,0);
 assert(folio_weread_flush());
 assert(!record_loaded&&!record_dirty&&!record_error&&!record_path[0]);
 folio_weread_record(portable,3,1);assert(folio_weread_flush());
 assert(!record_loaded&&!record_dirty&&!record_error&&!record_path[0]);
 assert(access(hidden,F_OK)!=0&&errno==ENOENT&&read_posts==0);
 assert(folio_weread_start(error,sizeof(error))&&tasks_created==1);
 worker_alive=false;assert(folio_weread_stop());stopping=false;station=true;
 // A healthy local download must still record after reading the portable copy.
 login("accountA");select_book();download(0,true);assert(status.can_read);
 const std::string healthy=book_path;
 folio_weread_record(healthy.c_str(),3,1);
 assert(record_dirty);
 rename_failure=true;folio_weread_record(portable,6,2);assert(record_dirty&&!record_error);
 folio_weread_record(portable,6,2);assert(!record_dirty&&folio_weread_flush());
 auto t=ledger();assert(t.position==3);
 assert(!record_error&&!record_dirty);
 assert(access(hidden,F_OK)!=0&&errno==ENOENT&&read_posts==0);
 assert(folio_weread_start(error,sizeof(error))&&tasks_created==2);
 worker_alive=false;assert(folio_weread_stop());stopping=false;station=true;
 // Existing but corrupt ledgers remain fail-closed, even with no cache manifest.
 assert(mkdir(hidden,0700)==0);
 char slot[288];assert(folio_wr_aux(portable,"time.a",slot,sizeof(slot)));
 {std::ofstream out(slot,std::ios::binary);out<<"corrupt acknowledgement";assert(out.good());}
 const std::string corrupt=load(slot);assert(!folio_weread_cache_revision(portable));
 folio_weread_record(portable,0,0);assert(record_error&&!folio_weread_flush());
 assert(!folio_weread_start(error,sizeof(error))&&tasks_created==2);
 folio_weread_record(healthy.c_str(),9,3);assert(record_error&&!folio_weread_flush());
 assert(load(slot)==corrupt);t=ledger();assert(t.position==3);
 assert(read_posts==0);
 folio_weread_forget_card();assert(!record_error && !record_loaded);
 folio_weread_record(healthy.c_str(),11,4);assert(record_dirty);
 copy(open_path,healthy.c_str());folio_weread_forget_card();
 uint32_t anchor=0;char handoff[256];
 assert(folio_weread_flush() && !folio_weread_take_open(handoff,sizeof(handoff),&anchor));
 t=ledger();assert(t.position==3);
 std::puts("Standalone EPUB isolation, position persistence and corrupt legacy slot checks passed");
}
static void test_partial_image_repair() {
    using namespace fixture;
    login("accountA");
    select_book();
    download(3, false);
    assert(status.can_read && status.downloaded == 1 && status.partial);
    char error[192], image[256];
    folio_epub_t epub{};
    assert(folio_epub_prepare(book_path, &epub, error, sizeof(error)));
    const std::string text = load(epub.text_path);
    folio_epub_free(&epub);
    size_t pos = text.find('\x1e');
    assert(pos != std::string::npos);
    const std::string key = text.substr(pos + 1, 16);
    assert(folio_weread_image_file(book_path, key.c_str(), image, sizeof(image)));
    const std::string png = load(image);
    assert(unlink(image) == 0);
    int before = media_requests;
    shard_failures = 2;
    download(0, true);
    assert(status.state == FOLIO_WR_DOWNLOAD_ERROR && media_requests == before);
    assert(load(book_path).find("插图暂不可用") != std::string::npos);
    execute({FOLIO_WR_RETURN_TOC, 0, {}});
    const uint64_t revision = folio_weread_cache_revision(book_path);
    const int reads = network_calls;
    commands = xQueueCreate(1, sizeof(Command));
    station = false; worker_alive = true; status.running = true; reject_station = true;
    assert(!folio_weread_command(FOLIO_WR_REPAIR_IMAGES, 0, nullptr));
    assert(status.state == FOLIO_WR_DOWNLOAD_ERROR && !status.busy);
    reject_station = false;
    Command retry{};
    assert(folio_weread_command(FOLIO_WR_RETRY_DOWNLOAD, 0, nullptr) && xQueueReceive(commands, &retry, 0));
    execute(retry);
    assert(station && status.state == FOLIO_WR_BOOK && status.partial && status.downloaded == 1);
    assert(status.completed == status.total && network_calls == reads && media_requests == before + 2);
    assert(load(image) == png && load(book_path).find("插图暂不可用") == std::string::npos);
    assert(revision == folio_weread_cache_revision(book_path) && read_posts == 0);
    std::puts("Partial download: reconnected and repaired images without requesting missing chapters or changing progress");
}
int main(int argc,char** argv){
 using namespace fixture;assert(argc==2||argc==3);directory=argv[1];for(int i=0;i<4;++i)raw.push_back(load(directory+"/raw"+std::to_string(i)));
 assert(mkdir(FOLIO_SD_ROOT,0700)==0);client.SetCancelCheck({cancelled,nullptr});
 if(argc==3 && !strcmp(argv[2],"--repair")){test_partial_image_repair();return 0;}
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
 copy(remembered.skey,"previous_confirmed");
 assert(SaveSession(remembered) && client.RestoreSession(remembered));
 begin_login();assert(status.state==FOLIO_WR_LOGIN);int poll_before=network_calls;
 assert(LoadSession(&restored)==SessionLoad::Loaded && !strcmp(restored.skey,"previous_confirmed"));
 login_timeout=true;poll_login(nullptr);assert(status.state==FOLIO_WR_ERROR&&network_calls==poll_before+1);
 assert(persist_login() && !client.LoggedIn() && restore_login() && client.LoggedIn());
 assert(client.ExportSession(&restored) && !strcmp(restored.skey,"previous_confirmed"));
 // Confirmation for a replacement is not durable if its commit failed.
 begin_login();login_timeout=false;nvs_fail_commit=true;poll_login(nullptr);
 assert(status.state==FOLIO_WR_ERROR && !client.LoggedIn());
 nvs_fail_commit=false;assert(restore_login() && client.ExportSession(&restored));
 assert(!strcmp(restored.skey,"previous_confirmed"));
 login_timeout=true;
 begin_login();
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
 const std::string path=book_path;
 assert(path==FOLIO_SD_ROOT "/books/Service Fixture（鲁迅）.epub");
 {
     char id[64];
     assert(folio_wr_path_id(book_path,id,sizeof(id)) && !strcmp(id,"book1"));
     folio_book_t downloaded{};
     copy(downloaded.path,book_path);
     copy(downloaded.title,"Service Fixture");
     auto* catalog=folio_catalog_open();
     assert(catalog && folio_catalog_sync(catalog,&downloaded,1,10,false));
     assert(folio_catalog_save(catalog));
     folio_catalog_free(catalog);
     catalog=folio_catalog_open();
     const auto* entry=folio_catalog_metadata(catalog,book_path);
     assert(entry && !strcmp(entry->title,"Service Fixture") && !strcmp(entry->author,"鲁迅"));
     folio_catalog_free(catalog);
 }
 assert(status.completed==1 && status.total==1);
 const char* presence_ids[]={"c0","c1","missing"};bool hints[3]={};
 assert(folio_weread_cache_presence(book_path,presence_ids,3,hints)&&hints[0]&&!hints[1]&&!hints[2]);
 int no_cover=cover_requests;choose_book(0);book_page(0);assert(cover_requests==no_cover && status.can_read);
 assert(status.items[0].cached&&!status.items[1].cached);
 assert(folio_weread_cache_chapter_available(book_path,chapters[0].uid.c_str()));
 assert(!folio_weread_cache_chapter_available(book_path,chapters[1].uid.c_str()));
 assert(!folio_weread_cache_chapter_available(book_path,chapters[2].uid.c_str()));
 char identity[256],legacy_slot[256];uint8_t owner_a[32];
 assert(folio_wr_identity(book_path,identity,sizeof(identity)) && folio_wr_aux(book_path,"time.a",legacy_slot,sizeof(legacy_slot)));
 assert(owner_digest(owner_a));
 const auto legacy=legacy_record(identity,folio_weread_cache_revision(book_path),owner_a);
 {std::ofstream f(legacy_slot,std::ios::binary);assert(f.write(legacy.data(),legacy.size()));}
 uint32_t migrated_position=0;assert(folio_weread_local_position(book_path,&migrated_position) && migrated_position==3);
 int prior_writes=read_posts;unsigned prior_gets=progress_reads;
 check_sync();assert(status.sync_local && read_posts==prior_writes && progress_reads==prior_gets+1);
 forget_record();folio_weread_record(path.c_str(),0,0);assert(folio_weread_flush());
 forget_record();folio_weread_record(path.c_str(),3,1);assert(folio_weread_flush());
 // Open directly from the local shelf after a cold boot, with Wi-Fi off.
 forget_record();client.Logout();session_loaded=false;station=false;requests_before=network_calls;
 folio_weread_record(path.c_str(),3,1);assert(folio_weread_flush());
 folio_weread_record(path.c_str(),3,1);assert(!record_dirty);
 assert(!client.LoggedIn() && network_calls==requests_before);
 station=true;assert(restore_login());
 auto t=ledger();assert(t.position==3);assert(!memcmp(t.owner,owner_a,32));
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
 // Logout and a different account preserve local position, while the bookmark remains bound to its original account.
 execute({FOLIO_WR_LOGOUT,0,{}});forget_record();folio_weread_record(path.c_str(),6,2);assert(folio_weread_flush());
 copy(book_path,path.c_str());t=ledger();assert(t.position==6);
 login("accountB");select_book();forget_record();folio_weread_record(path.c_str(),9,3);assert(folio_weread_flush());
 t=ledger();assert(t.position==9&&!memcmp(t.owner,owner_a,32));
 // A partial download uses the entire catalog for percent, and the exact chapter for position.
 login("accountA");select_book();forget_record();folio_weread_record(path.c_str(),0,0);assert(folio_weread_flush());
 folio_weread_position_t anchor{};char error[192];assert(folio_weread_cache_local_to_cloud(book_path,0,&anchor,error,sizeof(error)));
 uid=anchor.chapter_uid;offset=anchor.offset_utf16;updated=10;
 check_sync();assert(status.sync_local&&status.sync_cloud);
 chapters.back().has_word_count=false;check_sync();assert(!status.sync_local&&status.sync_cloud);
 int sent=read_posts;upload_position();assert(read_posts==sent);
 chapters.back().has_word_count=true;
 forget_record();folio_weread_record(path.c_str(),12,99);assert(folio_weread_flush());
 check_sync();assert(status.sync_local);upload_position();
 assert(read_posts==sent+1 && uid=="c0" && percent>0 && percent<25);
 // Fetch the remaining chapter and reselect via the encoded cache-path API.
 assert(media_url("/wrepub/web/book1/image.jpg")=="https://res.weread.qq.com/wrepub/web/book1/image.jpg");
 assert(media_url("../Images/图 1.jpg")=="https://res.weread.qq.com/wrepub/web/book1/Images/%E5%9B%BE%201.jpg");
 assert(media_url("../art.jpg","https://img.qpic.cn/books/1/chapter")=="https://img.qpic.cn/books/art.jpg");
 assert(media_url("//evil.example/a","https://res.weread.qq.com/wrco/a").empty());
 assert(media_url("http://img.qpic.cn@evil.example/b").empty());
 assert(media_url("javascript:bad").empty());
 // A persistent interruption saves the first chapter. Retry restarts Wi-Fi,
 // skips saved shards and survives one more transient read failure.
 first_before=shard_calls[0];shard_failures=2;
 download(0,true);
 assert(status.state==FOLIO_WR_DOWNLOAD_ERROR && status.downloaded==1 && status.partial);
 assert(shard_calls[0]==first_before+2 && !shard_failures);
 commands=xQueueCreate(1,sizeof(Command));assert(commands);
 station=false;worker_alive=true;status.running=true;reject_station=true;
 assert(!folio_weread_command(FOLIO_WR_RETRY_DOWNLOAD,0,nullptr));
 assert(!status.busy && status.state==FOLIO_WR_DOWNLOAD_ERROR && !station);
 reject_station=false;Command resume{};
 assert(folio_weread_command(FOLIO_WR_RETRY_DOWNLOAD,0,nullptr) && xQueueReceive(commands,&resume,0));
 assert(station && resume.restarted_station);
 first_before=shard_calls[0];shard_failures=1;
 execute(resume);assert(shard_calls[0]==first_before+4 && !shard_failures);
 worker_alive=false;status.running=false;
 select_book();assert(status.can_read&&complete_cache_size());
 chapters.back().has_word_count=false;
 check_sync();assert(status.sync_local && local_percent==(int)(ledger().position*100/complete_cache_size()));
 chapters.back().has_word_count=true;
 {
     folio_epub_t portable{};assert(folio_epub_prepare(path.c_str(),&portable,error,sizeof(error)));
     const std::string text=load(portable.text_path);const size_t at=text.find('\x1e');assert(at!=std::string::npos);
     std::string key=text.substr(at+1,16);size_t size=0;uint8_t* art=folio_epub_illustration(path.c_str(),key.c_str(),&size);
     assert(art && std::string((char*)art,size)==load("tools/tests/fixtures/ui-cover-light.png"));
     free(art);folio_epub_free(&portable);
     // A stale completion bit cannot hide a lost image. Rebuild once without
     // it, then retry the same book using only saved chapter sources.
     char cached_image[256];
     assert(folio_weread_image_file(path.c_str(),key.c_str(),cached_image,sizeof(cached_image)));
     assert(!unlink(cached_image));
     assert(folio_weread_cache_export(path.c_str(),exported,sizeof(exported),error,sizeof(error)));
     assert(load(exported).find("插图暂不可用")!=std::string::npos);
     int before=media_requests, prior_shards=shard_calls[0];
     download(0,true);
     assert(media_requests==before+2 && shard_calls[0]==prior_shards && status.can_read);
     assert(load(exported).find("插图暂不可用")==std::string::npos);
     // Keep a valid PNG header but lose the end of the file. A retry must
     // repair the cached file and the published EPUB without fetching text.
     const std::string png=load(cached_image);
     assert(png.size()>100 && !truncate(cached_image,(off_t)png.size()-1));
     char resolved[256];
     assert(!folio_weread_image_file(path.c_str(),key.c_str(),resolved,sizeof(resolved)));
     assert(folio_weread_cache_export(path.c_str(),exported,sizeof(exported),error,sizeof(error)));
     assert(load(exported).find("插图暂不可用")!=std::string::npos);
     before=media_requests;
     const int previous_calls=network_calls;
     execute({FOLIO_WR_REPAIR_IMAGES,0,{}});
     assert(network_calls==previous_calls && status.state==FOLIO_WR_BOOK);
     assert(media_requests==before+2 && shard_calls[0]==prior_shards && status.can_read);
     assert(load(cached_image)==png && load(exported).find("插图暂不可用")==std::string::npos);
     art=folio_epub_illustration(exported,key.c_str(),&size);
     assert(art && std::string((char*)art,size)==png);
     free(art);
     before=media_requests;
     download(0,true);
     assert(media_requests==before && shard_calls[0]==prior_shards && status.can_read);
 }
 forget_record();folio_weread_record(path.c_str(),0,0);assert(folio_weread_flush());t=ledger();assert(t.position==0);
 check_sync();assert(status.sync_local&&status.sync_cloud);
 time_only=true;check_sync();assert(!status.sync_cloud&&!status.sync_local);
 int untouched=read_posts;upload_position();use_cloud();assert(!open_path[0]&&read_posts==untouched);
 time_only=false;offset=0;check_sync();use_cloud();assert(open_path[0]&&open_byte==0);open_path[0]=0;
 empty_web_record=true;keep_empty_after_write=true;check_sync();assert(status.sync_local&&!status.sync_cloud);
 upload_position();assert(status.state==FOLIO_WR_BOOK && read_posts==untouched+1);
 keep_empty_after_write=false;check_sync();empty_web_record=false;upload_position();
 assert(status.state==FOLIO_WR_ERROR && read_posts==untouched+1);
 empty_web_record=true;check_sync();upload_position();
 assert(!empty_web_record && read_posts==untouched+2 && status.state==FOLIO_WR_SYNC && status.sync_cloud);
 untouched=read_posts;
 offset=anchor.offset_utf16;check_sync();phone_moves_during_verify=true;upload_position();
 assert(!phone_moves_during_verify&&status.state==FOLIO_WR_ERROR&&read_posts==untouched);
 offset=anchor.offset_utf16;check_sync();
 // Manual direction: viewing sync sends no writes; stale cloud state blocks either direction.
 int manual_posts=read_posts;++updated;upload_position();
 assert(read_posts==manual_posts&&status.state==FOLIO_WR_ERROR);
 check_sync();++updated;use_cloud();assert(!open_path[0]&&status.state==FOLIO_WR_ERROR);
 check_sync();assert(read_posts==manual_posts);upload_position();
 assert(read_posts==manual_posts&&status.state!=FOLIO_WR_ERROR); // Already equal: no redundant write.
 offset+=3;++updated;check_sync();upload_position();
 assert(read_posts==manual_posts+1&&status.state!=FOLIO_WR_ERROR);
 check_sync();use_cloud();assert(open_path[0]);open_path[0]=0;
 check_sync();
 // Preview uses only the progress GET: source downloads are deferred until a direction is chosen.
 int shards_before=shard_calls[0]+shard_calls[1]+shard_calls[2];check_sync();
 assert(shards_before==shard_calls[0]+shard_calls[1]+shard_calls[2]);
 use_cloud();open_path[0]=0;assert(ledger().position==0);
 // Expiry has a finite error state and cannot keep writing or spinning until an explicit relogin.
 expire_progress=true;check_sync();assert(status.state==FOLIO_WR_PAUSED && status.login_required && !status.busy);
 requests_before=network_calls;execute({FOLIO_WR_UPLOAD_POSITION,0,{}});assert(network_calls==requests_before);
 copy(requested_sync_path,path.c_str());execute({FOLIO_WR_RELOGIN,0,{}});assert(network_calls==requests_before);
 execute({FOLIO_WR_RESUME,0,{}});
 assert(status.state==FOLIO_WR_LOGIN && !status.login_required && shelf.order.empty());
 expire_progress=false;int before_direct_shelf=shelf_calls;poll_login(nullptr);
 assert(status.state==FOLIO_WR_SYNC && shelf_calls==before_direct_shelf && !strcmp(requested_sync_path,path.c_str()));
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
     for(auto cmd:{FOLIO_WR_RELOGIN,FOLIO_WR_NEW_QR,FOLIO_WR_REFRESH,FOLIO_WR_RETRY,FOLIO_WR_UPLOAD_POSITION})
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
     if(http==401){
         assert(status.state==FOLIO_WR_LOGIN && LoadSession(&restored)==SessionLoad::Missing);
         poll_login(nullptr);
     }
     assert(access_pause==AccessPause::None && network_calls>requests_before+1);
 }
 assert(load(legacy_slot)==legacy);
 test_saved_login_lifecycle();
 std::puts("Legacy account, position and file bytes verified before and after both sync directions");
 std::puts("HTTP 401/403/429: one request, zero repeats after queued actions, re-entry and simulated reboot");
 std::printf("WeRead service integration passed: position-only client/cache/storage; account isolation, partial-cache gate, verified position readback, and stale handoff lifecycle (%d mock requests)\n",network_calls);
}
