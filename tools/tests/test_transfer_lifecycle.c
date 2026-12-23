#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "transfer_sdk.h"
const char WIFI_EVENT[]="wifi";
const char IP_EVENT[]="ip";
#define settimeofday fake_settimeofday
#define time fake_time
static int fake_settimeofday(const struct timeval* value,const void* zone);
static time_t fake_time(time_t* out);
#define ESP_PLATFORM 1
#include "../../main/net/folio_transfer.c"
#undef ESP_PLATFORM

static sntp_sync_time_cb_t ntp_callback;
static unsigned ntp_starts,ntp_stops;
static const char* ntp_servers[3];
void esp_sntp_setoperatingmode(int mode){assert(mode==SNTP_OPMODE_POLL);}
void esp_sntp_setservername(unsigned index,const char* name){assert(index<3);ntp_servers[index]=name;}
void esp_sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t cb){ntp_callback=cb;}
void esp_sntp_init(void){++ntp_starts;}
void esp_sntp_stop(void){++ntp_stops;}

static int fail_http_stop,fail_wifi_stop,fail_wifi_deinit,fail_unregister,fail_loop_delete,fail_set_clock,fail_connect;
static bool fail_http_task,fail_route,defer_stop;
static bool fail_scan_start,fail_scan_read;
static unsigned scan_index,scan_clears;
static void (*deferred_stop)(void*);
static unsigned stop_tasks,delay_ticks;
int xTaskCreate(void (*entry)(void*),const char* name,unsigned stack,void* arg,unsigned priority,TaskHandle_t* handle) {
    assert(entry && name && stack && !arg && priority && !handle && !deferred_stop);
    if(fail_http_task)return 0;
    ++stop_tasks;
    if(defer_stop)deferred_stop=entry;
    else entry(arg);
    return pdPASS;
}
void vTaskDelay(unsigned ticks){delay_ticks+=ticks;}
void vTaskDelete(TaskHandle_t task){assert(!task);}
static void finish_pending_stop(void) {
    assert(deferred_stop);
    deferred_stop(NULL);
    deferred_stop=NULL;
}
static time_t test_utc;
static int64_t test_monotonic=1000000;
static uint32_t test_rtc;
static unsigned set_clock_calls,http_start_calls;
static unsigned narrow_attempts,connect_attempts;
static int selected_mode;
static unsigned netif_creates,netif_destroys,wifi_init_calls,wifi_stop_calls,wifi_deinit_calls,http_stop_calls,nvs_writes,random_counter,delete_calls;
static bool entropy,driver_started;
static event_callback_t callback;
static wifi_config_t configured_ap,configured_sta;
static const char* request_body;
static const char* request_query;
static const char* request_name;
static const char* request_directory;
static char last_delete_path[256],last_validation_path[256];
static unsigned receive_timeouts,receive_calls;
static bool stop_on_receive;
static char response_status[64];
static const char* request_token;
static const char* request_origin;
static const char* request_host;
static char response_body[TRANSFER_PAGE_BYTES + 1],last_list_path[256];
static const char* request_encoding;
static bool response_gzip, response_csp;
static size_t response_used;
static unsigned session_routes;
static uint8_t persisted_profiles[1024],pending_profiles[1024];
static size_t persisted_profile_size,pending_profile_size;
static uint8_t persisted_sta[128],pending_sta[128];
static size_t persisted_sta_size,pending_sta_size;
static size_t max_blob_size = sizeof(persisted_profiles);
static bool fail_nvs_read,fail_sta_read,fail_nvs_commit,drop_nvs_write,validation_ok;
static unsigned nvs_reads;
bool folio_transfer_saved_only(const char* path,folio_upload_kind_t kind){(void)path;return folio_upload_saved_only(kind);}

static int fake_settimeofday(const struct timeval* value,const void* zone){(void)zone;++set_clock_calls;if(fail_set_clock)return -1;test_utc=value->tv_sec;return 0;}
static time_t fake_time(time_t* out){if(out)*out=test_utc;return test_utc;}
uint32_t folio_power_unix_time(void){return test_rtc;}

esp_err_t esp_event_loop_create_default(void){return ESP_OK;}
esp_err_t esp_event_loop_delete_default(void){return fail_loop_delete?ESP_FAIL:ESP_OK;}
esp_err_t esp_event_handler_instance_register(esp_event_base_t b,int32_t id,event_callback_t cb,void* arg,esp_event_handler_instance_t* out){(void)id;(void)arg;if(b==WIFI_EVENT)callback=cb;*out=(void*)2;return ESP_OK;}
esp_err_t esp_event_handler_instance_unregister(esp_event_base_t b,int32_t id,esp_event_handler_instance_t p){(void)b;(void)id;(void)p;return fail_unregister?ESP_FAIL:ESP_OK;}
esp_err_t esp_netif_init(void){return ESP_OK;}
esp_netif_t* esp_netif_create_default_wifi_ap(void){++netif_creates;return calloc(1,sizeof(esp_netif_t));}
esp_netif_t* esp_netif_create_default_wifi_sta(void){++netif_creates;return calloc(1,sizeof(esp_netif_t));}
void esp_netif_destroy_default_wifi(esp_netif_t* p){++netif_destroys;free(p);}
esp_err_t esp_netif_get_ip_info(esp_netif_t* p,esp_netif_ip_info_t* info){assert(p);info->ip.addr=0xc0a80401;return ESP_OK;}
esp_err_t esp_wifi_init(const wifi_init_config_t* c){assert(!c->nvs_enable);++wifi_init_calls;return ESP_OK;}
esp_err_t esp_wifi_deinit(void){++wifi_deinit_calls;if(fail_wifi_deinit)return ESP_FAIL;return ESP_OK;}
esp_err_t esp_wifi_set_storage(int storage){assert(storage==WIFI_STORAGE_RAM);return ESP_OK;}
esp_err_t esp_wifi_set_mode(int mode){assert(mode==WIFI_MODE_APSTA||mode==WIFI_MODE_STA);selected_mode=mode;return ESP_OK;}
esp_err_t esp_wifi_set_config(int which,const wifi_config_t* c){if(which==WIFI_IF_AP)configured_ap=*c;else configured_sta=*c;return ESP_OK;}
esp_err_t esp_wifi_start(void){assert(!entropy);driver_started=true;if(callback)callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_START,NULL);return ESP_OK;}
esp_err_t esp_wifi_stop(void){++wifi_stop_calls;if(fail_wifi_stop)return ESP_FAIL;driver_started=false;return ESP_OK;}
esp_err_t esp_wifi_connect(void){++connect_attempts;return fail_connect?ESP_FAIL:ESP_OK;}
esp_err_t esp_wifi_set_bandwidth(int iface,int width){
    assert(iface==WIFI_IF_STA && width==WIFI_BW20 && driver_started);
    return ++narrow_attempts==1?ESP_FAIL:ESP_OK;
}
esp_err_t esp_wifi_disconnect(void){return ESP_OK;}
esp_err_t esp_wifi_set_ps(int m){assert(m==WIFI_PS_NONE);return ESP_OK;}
void esp_fill_random(void* ptr,size_t count){assert(entropy||driver_started);unsigned char* p=ptr;while(count--)*p++=(unsigned char)++random_counter;}
int64_t esp_timer_get_time(void){return test_monotonic;}
void bootloader_random_enable(void){assert(!driver_started);entropy=true;}
void bootloader_random_disable(void){entropy=false;}
esp_err_t nvs_flash_init(void){return ESP_OK;}
esp_err_t nvs_open(const char* name,int mode,nvs_handle_t* out) {
    assert(!strcmp(name,"folio_wifi"));
    *out=1;
    if(mode==NVS_READWRITE) {
        memcpy(pending_profiles,persisted_profiles,sizeof(pending_profiles));
        pending_profile_size=persisted_profile_size;
        memcpy(pending_sta,persisted_sta,sizeof(pending_sta));
        pending_sta_size=persisted_sta_size;
    }
    return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t h,const char* key,void* data,size_t* len) {
    (void)h;
    ++nvs_reads;
    if(fail_nvs_read)return ESP_FAIL;
    bool single=!strcmp(key,"sta");
    assert(single || !strcmp(key,"profiles"));
    if(single && fail_sta_read)return ESP_ERR_NVS_INVALID_LENGTH;
    size_t size=single?persisted_sta_size:persisted_profile_size;
    if(!size)return ESP_ERR_NVS_NOT_FOUND;
    size_t capacity=*len;
    *len=size;
    if(!data)return ESP_OK;
    if(capacity<size)return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(data,single?persisted_sta:persisted_profiles,size);
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h,const char* key,const void* data,size_t len) {
    (void)h;
    bool single=!strcmp(key,"sta");
    assert(single || !strcmp(key,"profiles"));
    assert(len==(single?sizeof(credentials_t):sizeof(wifi_profiles_t)));
    if(len>max_blob_size)return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    memcpy(single?pending_sta:pending_profiles,data,len);
    if(single)pending_sta_size=len;
    else pending_profile_size=len;
    ++nvs_writes;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) {
    (void)h;
    if(fail_nvs_commit)return ESP_FAIL;
    if(drop_nvs_write)return ESP_OK;
    memcpy(persisted_profiles,pending_profiles,sizeof(persisted_profiles));
    persisted_profile_size=pending_profile_size;
    memcpy(persisted_sta,pending_sta,sizeof(persisted_sta));
    persisted_sta_size=pending_sta_size;
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h,const char* key) {
    (void)h;
    bool single=!strcmp(key,"sta");
    assert(single || !strcmp(key,"profiles"));
    size_t* size=single?&pending_sta_size:&pending_profile_size;
    if(!*size)return ESP_ERR_NVS_NOT_FOUND;
    *size=0;
    return ESP_OK;
}
void nvs_close(nvs_handle_t h){(void)h;}
esp_err_t httpd_start(httpd_handle_t* out,const httpd_config_t* c){assert(c->max_req_hdr_len>=2048 && c->recv_wait_timeout==1 && c->send_wait_timeout==1);++http_start_calls;*out=(void*)3;return ESP_OK;}
esp_err_t httpd_stop(httpd_handle_t h){assert(h==(void*)3);++http_stop_calls;return fail_http_stop?ESP_FAIL:ESP_OK;}
esp_err_t httpd_register_uri_handler(httpd_handle_t h,const httpd_uri_t* r){assert(h&&r->handler);assert(strcmp(r->uri,"/api/login"));if(!strcmp(r->uri,"/api/session")){assert(r->method==HTTP_GET && r->handler==session_handler);++session_routes;}return fail_route?ESP_FAIL:ESP_OK;}
esp_err_t httpd_resp_set_hdr(httpd_req_t* r,const char* a,const char* b){
    (void)r;
    assert(strncmp(a,"Access-Control-",15));
    if(!strcmp(a,"Content-Encoding")) {assert(!strcmp(b,"gzip"));response_gzip=true;}
    if(!strcmp(a,"Content-Security-Policy")) response_csp=strstr(b,"frame-ancestors 'none'")!=NULL;
    return ESP_OK;
}
esp_err_t httpd_resp_set_status(httpd_req_t* r,const char* value){(void)r;snprintf(response_status,sizeof(response_status),"%s",value);return ESP_OK;}
esp_err_t httpd_resp_set_type(httpd_req_t* r,const char* t){(void)r;(void)t;return ESP_OK;}
esp_err_t httpd_resp_send_chunk(httpd_req_t* r,const char* p,ssize_t n){(void)r;if(!p)return ESP_OK;if(n==HTTPD_RESP_USE_STRLEN)n=(ssize_t)strlen(p);assert(response_used+(size_t)n<sizeof(response_body));memcpy(response_body+response_used,p,(size_t)n);response_used+=(size_t)n;response_body[response_used]=0;return ESP_OK;}
esp_err_t httpd_resp_send(httpd_req_t* r,const char* p,ssize_t n){response_used=0;return httpd_resp_send_chunk(r,p,n);}
size_t httpd_req_get_hdr_value_len(httpd_req_t* r,const char* name){(void)r;return !strcmp(name,"X-Folio-Token")?strlen(request_token?request_token:s_token):!strcmp(name,"Origin")&&request_origin?strlen(request_origin):!strcmp(name,"X-Folio-Directory")&&request_directory?strlen(request_directory):0;}
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t* r,const char* name,char* out,size_t cap){(void)r;const char* value=!strcmp(name,"Accept-Encoding")?request_encoding:!strcmp(name,"Host")?(request_host?request_host:"192.168.4.1"):!strcmp(name,"X-Folio-Token")?(request_token?request_token:s_token):!strcmp(name,"Origin")?request_origin:!strcmp(name,"X-Folio-Name")?request_name:!strcmp(name,"X-Folio-Directory")?request_directory:NULL;if(!value||strlen(value)>=cap)return ESP_FAIL;snprintf(out,cap,"%s",value);return ESP_OK;}
esp_err_t httpd_req_get_url_query_str(httpd_req_t* r,char* out,size_t cap){(void)r;if(!request_query||strlen(request_query)>=cap)return ESP_FAIL;snprintf(out,cap,"%s",request_query);return ESP_OK;}
esp_err_t httpd_query_key_value(const char* form,const char* key,char* out,size_t cap){size_t n=strlen(key);while(*form){if(!strncmp(form,key,n)&&form[n]=='='){form+=n+1;size_t len=strcspn(form,"&");if(len>=cap)return ESP_FAIL;memcpy(out,form,len);out[len]=0;return ESP_OK;}const char* next=strchr(form,'&');if(!next)break;form=next+1;}return ESP_FAIL;}
static size_t receive_limit;
static int64_t receive_interval;
int httpd_req_recv(httpd_req_t* r,char* out,size_t cap) {
    (void)r;
    ++receive_calls;
    test_monotonic += receive_interval;
    if(stop_on_receive){atomic_store(&s_stopping,true);return HTTPD_SOCK_ERR_TIMEOUT;}
    if(receive_timeouts){--receive_timeouts;return HTTPD_SOCK_ERR_TIMEOUT;}
    if(!request_body)return 0;
    size_t n=strlen(request_body);
    if(n>cap)n=cap;
    if(receive_limit && n>receive_limit)n=receive_limit;
    memcpy(out,request_body,n);
    request_body+=n;
    return (int)n;
}
bool folio_storage_lock(uint32_t ms){(void)ms;return true;}
void folio_storage_unlock(void){}
bool folio_storage_validate_parent(const char* p,char* error,size_t cap){(void)p;(void)error;(void)cap;return true;}
bool folio_storage_list(const char* p,size_t o,folio_storage_entry_t* entries,size_t limit,size_t* count,size_t* total,char* e,size_t cap){snprintf(last_list_path,sizeof(last_list_path),"%s",p);(void)o;(void)entries;(void)limit;(void)e;(void)cap;*count=*total=0;return true;}
bool folio_storage_preview_delete(const char* p,folio_storage_preview_t* preview,char* e,size_t cap){snprintf(last_delete_path,sizeof(last_delete_path),"%s",p);(void)e;(void)cap;++delete_calls;memset(preview,0,sizeof(*preview));return true;}
bool folio_storage_commit_delete(const folio_storage_preview_t* p,char* e,size_t cap){(void)p;(void)e;(void)cap;return true;}
void folio_storage_cancel_delete(void){}
bool folio_transfer_validate(const char* p,folio_upload_kind_t k,char* e,size_t cap){snprintf(last_validation_path,sizeof(last_validation_path),"%s",p);(void)k;(void)e;(void)cap;return validation_ok;}

static void check_wifi_profile_recovery(void) {
    char error[160],password[65];
    credentials_t selected;
    wifi_profiles_t mixed={
        .magic=WIFI_PROFILE_MAGIC,.count=6,.active=0,
        .items={{"Home","selected-pass"},{"Guest","guest-pass"},{"Home","stale-pass"},
                {"Office","office-pass"},{"Bad","short"},{"Office",""}}
    };
    memset(mixed.items[4].ssid,'x',sizeof(mixed.items[4].ssid));
    memcpy(persisted_profiles,&mixed,sizeof(mixed));
    persisted_profile_size=sizeof(mixed);
    unsigned before=nvs_writes;
    assert(folio_network_saved_password("Guest",password,sizeof(password)) && !strcmp(password,"guest-pass"));
    assert(folio_network_saved_password("Office",password,sizeof(password)) && !strcmp(password,"office-pass"));
    assert(credentials_load(&selected) && !strcmp(selected.password,"selected-pass"));
    assert(nvs_writes==before);
    assert(!folio_network_configure("Home","",error,sizeof(error)) && strstr(error,"忘记"));
    assert(nvs_writes==before && !memcmp(&mixed,persisted_profiles,sizeof(mixed)));
    assert(folio_network_configure("New","new-pass",error,sizeof(error)));
    memcpy(&mixed,persisted_profiles,sizeof(mixed));
    assert(mixed.count==4 && mixed.active==3 && !strcmp(mixed.items[3].ssid,"New"));
    assert(!mixed.items[4].ssid[0] && !mixed.items[5].ssid[0]);

    mixed.active=255;
    memcpy(persisted_profiles,&mixed,sizeof(mixed));
    assert(folio_network_saved_password("Home",password,sizeof(password)) && !strcmp(password,"selected-pass"));
    assert(folio_network_configure("Guest","updated-pass",error,sizeof(error)));
    wipe(&s_ram_credentials,sizeof(s_ram_credentials));s_have_credentials=false;
    assert(credentials_load(&selected) && !strcmp(selected.password,"updated-pass"));
    before=nvs_writes;
    fail_nvs_read=true;
    assert(!folio_network_configure("New","newer-pass",error,sizeof(error)) && strstr(error,"读取"));
    fail_nvs_read=false;
    --persisted_profile_size;
    assert(!folio_network_configure("New","newer-pass",error,sizeof(error)));
    ++persisted_profile_size;
    assert(nvs_writes==before);
    drop_nvs_write=true;
    assert(!folio_network_configure("Guest","unwritten",error,sizeof(error)));
    drop_nvs_write=false;
    assert(folio_network_saved_password("Guest",password,sizeof(password)) && !strcmp(password,"updated-pass"));
    assert(folio_transfer_forget_wifi());

    // A malformed legacy record must not block a fresh save.
    memset(persisted_sta,'x',sizeof(persisted_sta));
    persisted_sta_size=sizeof(credentials_t);
    assert(folio_network_configure("Home","password8",error,sizeof(error)));
    assert(!persisted_sta_size && persisted_profile_size==sizeof(wifi_profiles_t));
    assert(folio_transfer_forget_wifi());
    persisted_sta_size=sizeof(persisted_sta);
    assert(folio_network_configure("Home","password8",error,sizeof(error)));
    assert(!persisted_sta_size && folio_transfer_forget_wifi());
    assert(folio_network_configure("Open","",error,sizeof(error)));
    assert(!folio_network_saved_password("Open",NULL,0));
    assert(folio_network_saved_password("Open",password,sizeof(password)) && !password[0]);
    assert(folio_network_forget("Open",error,sizeof(error)));
    assert(!folio_network_saved_password("Open",password,sizeof(password)));
    assert(folio_transfer_forget_wifi());
}

static void check_saved_mask(void) {
    char error[160];
    assert(folio_network_configure("Home","password8",error,sizeof(error)));
    assert(folio_network_configure("Open","",error,sizeof(error)));
    assert(folio_network_configure("Office","office-pass",error,sizeof(error)));
    const folio_network_ap_t items[33] = {
        {.ssid="Home"}, {.ssid="Open"}, {.ssid="Unknown"}, {.ssid="Office"},
        {.ssid="home"}, {.ssid="Home"}, [31]={.ssid="Office"}, [32]={.ssid="Home"}
    };
    unsigned before = nvs_reads, writes = nvs_writes;
    assert(!folio_network_saved_mask(NULL,6) && !folio_network_saved_mask(items,0));
    assert(nvs_reads==before);
    assert(folio_network_saved_mask(items,6)==UINT32_C(0x29) && nvs_reads==before+1);
    assert(folio_network_saved_mask(items,33)==UINT32_C(0x80000029) && nvs_reads==before+2);
    fail_nvs_read=true;
    assert(!folio_network_saved_mask(items,6) && nvs_reads==before+3);
    fail_nvs_read=false;
    assert(nvs_writes==writes);
    assert(folio_network_forget("Home",error,sizeof(error)));
    assert(folio_network_saved_mask(items,6)==UINT32_C(0x08));
    assert(folio_transfer_forget_wifi());
}

static void check_wifi_limited_space(void) {
    char error[160],password[65];
    credentials_t selected;
    max_blob_size=sizeof(credentials_t);
    fail_nvs_commit=true;
    assert(!folio_network_configure("Home","password8",error,sizeof(error)));
    assert(!persisted_sta_size && !persisted_profile_size && !s_have_credentials);
    fail_nvs_commit=false;
    assert(folio_network_configure("Home","password8",error,sizeof(error)));
    assert(persisted_sta_size==sizeof(credentials_t) && !persisted_profile_size);
    const folio_network_ap_t legacy[]={{.ssid="Unknown"},{.ssid="Home"}};
    assert(folio_network_saved_mask(legacy,2)==2);
    wipe(&s_ram_credentials,sizeof(s_ram_credentials));s_have_credentials=false;
    assert(credentials_load(&selected) && !strcmp(selected.ssid,"Home") && !strcmp(selected.password,"password8"));
    fail_sta_read=true;
    assert(!folio_network_configure("Home","changed-pass",error,sizeof(error)) && strstr(error,"读取"));
    fail_sta_read=false;
    assert(!folio_network_configure("Home","",error,sizeof(error)) && strstr(error,"忘记"));
    assert(!folio_network_configure("Second","second-pass",error,sizeof(error)) && strstr(error,"空间不足"));
    assert(folio_network_saved_password("Home",password,sizeof(password)) && !strcmp(password,"password8"));
    assert(!folio_network_saved_password("Second",NULL,0));
    assert(folio_network_configure("Home","updated-pass",error,sizeof(error)));
    fail_nvs_commit=true;
    assert(!folio_network_forget("Home",error,sizeof(error)));
    assert(folio_network_saved_password("Home",password,sizeof(password)) && !strcmp(password,"updated-pass"));
    fail_nvs_commit=false;
    assert(folio_network_forget("Home",error,sizeof(error)));
    assert(!persisted_sta_size && !persisted_profile_size && !credentials_load(&selected));
    assert(folio_network_configure("Home","password8",error,sizeof(error)));

    // Never erase the only copy until the multi-network save is durable.
    max_blob_size=sizeof(persisted_profiles);
    fail_nvs_commit=true;
    assert(!folio_network_configure("Second","second-pass",error,sizeof(error)));
    fail_nvs_commit=false;
    assert(persisted_sta_size && !persisted_profile_size);
    drop_nvs_write=true;
    assert(!folio_network_configure("Second","second-pass",error,sizeof(error)));
    drop_nvs_write=false;
    assert(persisted_sta_size && !persisted_profile_size);
    assert(folio_network_configure("Second","second-pass",error,sizeof(error)));
    assert(!persisted_sta_size && persisted_profile_size==sizeof(wifi_profiles_t));
    assert(folio_network_forget("Home",error,sizeof(error)));
    assert(!folio_network_saved_password("Home",NULL,0));
    max_blob_size=sizeof(credentials_t);
    assert(!folio_network_configure("Second","updated-pass",error,sizeof(error)) && strstr(error,"空间不足"));
    assert(!persisted_sta_size);
    assert(folio_network_saved_password("Second",password,sizeof(password)) && !strcmp(password,"second-pass"));
    max_blob_size=sizeof(persisted_profiles);
    assert(folio_transfer_forget_wifi() && !credentials_load(&selected));
}

static void check_delayed_shutdown(void) {
    char error[160];
    assert(folio_transfer_start(NULL,error,sizeof(error)));
    unsigned started=stop_tasks,stops=http_stop_calls,wifi_stops=wifi_stop_calls;
    unsigned destroyed=netif_destroys;
    defer_stop=true;
    delay_ticks=0;
    assert(!folio_transfer_stop() && deferred_stop && delay_ticks==200);
    for(unsigned i=0;i<20;++i)assert(!folio_network_stop());
    assert(delay_ticks==200 && stop_tasks==started+1 && http_stop_calls==stops);
    assert(wifi_stop_calls==wifi_stops && netif_destroys==destroyed && driver_started);
    assert(!folio_transfer_start(NULL,error,sizeof(error)) && !folio_network_connect(error,sizeof(error)));
    assert(!folio_transfer_forget_wifi() && session_handler(&(httpd_req_t){0})==ESP_FAIL);
    // A failed worker preserves its handle. Even retry creation failure must be safe.
    fail_http_stop=1;
    finish_pending_stop();
    fail_http_stop=0;
    fail_http_task=true;
    assert(!folio_transfer_stop() && s_server && !deferred_stop && driver_started);
    fail_http_task=false;
    delay_ticks=0;
    assert(!folio_transfer_stop() && deferred_stop && !delay_ticks);
    finish_pending_stop();
    assert(!s_server && driver_started && netif_destroys==destroyed && http_stop_calls==stops+4);
    assert(!folio_transfer_start(NULL,error,sizeof(error)) && !folio_network_connect(error,sizeof(error)));
    assert(folio_transfer_stop() && folio_transfer_stop());
    assert(wifi_stop_calls==wifi_stops+1 && netif_destroys==destroyed+2 && !driver_started);

    // Partial startup still owns a live HTTP server when route registration fails.
    fail_route=true;
    assert(!folio_transfer_start(NULL,error,sizeof(error)) && deferred_stop && driver_started);
    fail_route=false;
    assert(!folio_transfer_stop() && !folio_transfer_start(NULL,error,sizeof(error)));
    finish_pending_stop();
    assert(folio_transfer_stop() && netif_destroys==netif_creates);
    defer_stop=false;
}

static void check_scan_cleanup(void) {
    char error[160];
    folio_network_ap_t aps[2];
    size_t count;
    fail_scan_start=true;
    assert(!folio_network_scan_start(error,sizeof(error)) && !driver_started && netif_creates==netif_destroys);
    fail_scan_start=false;
    unsigned before=scan_clears;
    assert(folio_network_scan_start(error,sizeof(error)));
    callback(NULL,WIFI_EVENT,WIFI_EVENT_SCAN_DONE,NULL);
    assert(folio_network_scan_result(aps,1,&count) && count==1 && scan_clears==before+1);
    assert(!strcmp(aps[0].ssid,"Home") && aps[0].signal==-40);
    assert(folio_network_scan_start(error,sizeof(error)));
    callback(NULL,WIFI_EVENT,WIFI_EVENT_SCAN_DONE,NULL);
    fail_scan_read=true;
    assert(folio_network_scan_result(aps,2,&count) && count==0 && scan_clears==before+2);
    fail_scan_read=false;
    assert(folio_network_scan_start(error,sizeof(error)));
    callback(NULL,WIFI_EVENT,WIFI_EVENT_SCAN_DONE,NULL);
    assert(folio_network_stop() && !folio_network_scan_result(aps,2,&count));
}

static void test_page_encoding(httpd_req_t* request) {
    char html[TRANSFER_PAGE_BYTES];
    FILE* file = fopen("main/net/folio_transfer_page.html","rb");
    assert(file && fread(html,1,sizeof(html),file)==sizeof(html) && fgetc(file)==EOF && !ferror(file));
    assert(!fclose(file));
    const char* headers[]={"gzip, deflate, br","br,\tGZiP  ",NULL,"gzip;q=0","xgzip","identity","  , "};
    for (size_t i=0;i<sizeof(headers)/sizeof(headers[0]);++i) {
        request_encoding=headers[i];
        response_csp=response_gzip=false;
        assert(page_handler(request)==ESP_OK && response_csp && response_gzip==(i<2));
        if (response_gzip) {
            assert(response_used==sizeof(transfer_page_gzip) && !memcmp(response_body,transfer_page_gzip,response_used));
        } else {
            assert(response_used==sizeof(html) && !memcmp(response_body,html,response_used));
        }
    }
    request_encoding=NULL;
    puts("Transfer HTML: gzip negotiation, CSP and byte-exact uncompressed fallback passed");
}

int main(void){
    assert(mkdir(FOLIO_SD_ROOT,0700)==0);char error[160];folio_transfer_status_t state;
    assert(folio_transfer_stop());
    assert(!folio_network_start_station(error,sizeof(error)) && !wifi_init_calls);
    // First boot/default unencrypted NVS must still offer a protected hotspot.
    folio_transfer_config_t automatic={.use_saved=true};
    assert(folio_transfer_start(&automatic,error,sizeof(error)));folio_transfer_get_status(&state);
    assert(state.running && !strcmp(state.ssid,"Folio") && !strcmp(state.ap_password,"foliomuki") && !strcmp(state.url,"http://192.168.4.1/"));
    assert(!state.access_code[0] && !strchr(state.url,'#'));
    httpd_req_t session_req={0};request_body=NULL;receive_calls=0;
    test_page_encoding(&session_req);
    request_origin="https://evil.example";
    assert(session_handler(&session_req)==ESP_FAIL);request_origin=NULL;
    assert(session_handler(&session_req)==ESP_OK && !receive_calls && session_routes==1);
    assert(strstr(response_body,s_token) && !strstr(response_body,"foliomuki"));
    const char* bad_origins[]={"null","http://evil.example","http://192.168.4.1.evil","http://192.168.4.1:81","http://192.168.4.1/"};
    for(unsigned i=0;i<sizeof(bad_origins)/sizeof(bad_origins[0]);++i){request_origin=bad_origins[i];assert(session_handler(&session_req)==ESP_FAIL && !strcmp(response_status,"403 Forbidden"));}
    request_origin=NULL;request_host="evil.example";assert(session_handler(&session_req)==ESP_FAIL);request_host=NULL;
    request_origin="http://192.168.4.1";assert(session_handler(&session_req)==ESP_OK);request_origin=NULL;
    session_req.content_len=1;assert(session_handler(&session_req)==ESP_FAIL && !receive_calls);session_req.content_len=0;
    esp_err_t (*protected[])(httpd_req_t*)={upload_handler,delete_handler,wifi_handler,time_handler,files_handler,status_handler};
    for(unsigned i=0;i<sizeof(protected)/sizeof(protected[0]);++i){request_token="";assert(protected[i](&session_req)==ESP_FAIL && !receive_calls);request_token="00000000000000000000000000000000";assert(protected[i](&session_req)==ESP_FAIL && !receive_calls);}
    request_token=NULL;
    char first_token[33];memcpy(first_token,s_token,sizeof(first_token));
    assert(configured_ap.ap.authmode==WIFI_AUTH_WPA2_PSK && configured_ap.ap.max_connection==2 && nvs_writes==0);
    char first_password[17];memcpy(first_password,state.ap_password,sizeof(first_password));unsigned before=netif_creates;
    assert(folio_transfer_start(NULL,error,sizeof(error)) && netif_creates==before);
    fail_http_stop=1;unsigned stopped=wifi_stop_calls,stop_attempts=http_stop_calls;
    assert(!folio_transfer_stop() && s_server && atomic_load(&s_stopping) && wifi_stop_calls==stopped);
    assert(http_stop_calls==stop_attempts+3);
    assert(!folio_transfer_start(NULL,error,sizeof(error)) && netif_creates==before);
    fail_http_stop=0;assert(folio_transfer_stop());assert(!s_server && !s_ap && !s_sta && !driver_started);
    assert(folio_transfer_start(NULL,error,sizeof(error)));folio_transfer_get_status(&state);assert(!strcmp(first_password,state.ap_password) && strcmp(first_token,s_token));
    before=netif_creates;fail_wifi_stop=1;assert(!folio_transfer_stop() && !s_server && s_ap && s_wifi_initialized);
    assert(!folio_transfer_start(NULL,error,sizeof(error)) && netif_creates==before);
    fail_wifi_stop=0;assert(folio_transfer_stop());
    assert(folio_transfer_start(NULL,error,sizeof(error)));before=netif_creates;fail_wifi_deinit=1;
    assert(!folio_transfer_stop() && !s_server && s_wifi_initialized && s_ap);
    assert(!folio_transfer_start(NULL,error,sizeof(error)) && netif_creates==before);fail_wifi_deinit=0;assert(folio_transfer_stop());
    folio_transfer_config_t saved={.ssid="Home",.password="test-password",.remember=true};
    assert(folio_transfer_start(&saved,error,sizeof(error)) && nvs_writes==1);
    assert(folio_transfer_stop() && folio_transfer_forget_wifi());nvs_writes=0;
    saved.remember=false;assert(folio_transfer_start(&saved,error,sizeof(error)));
    // A forged/misplaced category cannot redirect deletion into another folder.
    request_body="name=book.epub&kind=update";httpd_req_t req={.content_len=strlen(request_body)};
    assert(delete_handler(&req)==ESP_FAIL && !delete_calls && !strcmp(response_status,"400 Bad Request"));
    request_body="name=font.ttf&kind=fonts";req.content_len=strlen(request_body);
    assert(delete_handler(&req)==ESP_FAIL && !delete_calls && !strcmp(response_status,"403 Forbidden"));
    request_body="name=book.epub&kind=books";req.content_len=strlen(request_body);
    assert(delete_handler(&req)==ESP_OK && delete_calls==1);
    request_body="name=art.png&kind=wallpapers";req.content_len=strlen(request_body);
    assert(delete_handler(&req)==ESP_OK && !strcmp(last_delete_path,FOLIO_SD_ROOT "/picture/art.png"));
    request_directory="wallpapers";request_name="art.png";request_body="hello";req.content_len=5;
    assert(upload_handler(&req)==ESP_FAIL && !strcmp(response_status,"422 Unprocessable Content"));
    assert(strstr(last_validation_path,"/picture/.folio-upload-"));
    request_name="folio.bin";receive_calls=0;
    assert(upload_handler(&req)==ESP_FAIL && !receive_calls && !strcmp(response_status,"400 Bad Request"));
    request_directory="../wallpapers";request_name="art.png";
    assert(upload_handler(&req)==ESP_FAIL && !receive_calls && !strcmp(response_status,"400 Bad Request"));
    request_directory=NULL;
    // Receive timeout is a retry opportunity; cancellation still exits next loop.
    request_name="wire.txt";request_body="hello";req.content_len=5;receive_timeouts=2;receive_calls=0;
    assert(upload_handler(&req)==ESP_FAIL && receive_calls==3 && !strcmp(response_status,"422 Unprocessable Content"));
    // Full real path capacity, percent-expanded headers and form fields must agree.
    char long_name[256],encoded_name[FOLIO_UPLOAD_ENCODED_NAME_CAP],delete_form[FOLIO_UPLOAD_FORM_CAP];
    size_t max_name=255-strlen(FOLIO_SD_ROOT)-strlen("/picture/");assert(max_name>120);
    size_t used=0;while(used+3+8<=max_name){memcpy(long_name+used,"书",3);used+=3;}
    while(used+8<max_name)long_name[used++]='a';
    memcpy(long_name+used," %+.PNG",8);used+=7;assert(used==max_name-1);
    // Fill the last spare byte while retaining valid UTF-8.
    memmove(long_name+1,long_name,used+1);long_name[0]='a';++used;assert(used==max_name);
    for(size_t i=0;i<used;++i)snprintf(encoded_name+i*3,4,"%%%02X",(unsigned char)long_name[i]);
    validation_ok=true;request_name=encoded_name;request_directory="picture";request_body="hello";req.content_len=5;
    assert(upload_handler(&req)==ESP_OK && strstr(response_body,"\"saved_only\":true") && strstr(response_body,"已保存"));
    char actual[256];snprintf(actual,sizeof(actual),FOLIO_SD_ROOT "/picture/%s",long_name);assert(strlen(actual)==255 && access(actual,F_OK)==0);
    request_body="hello";assert(upload_handler(&req)==ESP_FAIL && !strcmp(response_status,"409 Conflict"));
    snprintf(delete_form,sizeof(delete_form),"name=%s&kind=wallpapers",encoded_name);request_body=delete_form;req.content_len=strlen(delete_form);
    assert(delete_handler(&req)==ESP_OK && !strcmp(last_delete_path,actual));
    request_query="kind=wallpapers";response_used=0;assert(files_handler(&req)==ESP_OK && !strcmp(last_list_path,FOLIO_SD_ROOT "/picture"));request_query=NULL;
    char overflow_name[257];snprintf(overflow_name,sizeof(overflow_name),"b%s",long_name);request_name=overflow_name;req.content_len=5;receive_calls=0;
    assert(upload_handler(&req)==ESP_FAIL && !receive_calls && !strcmp(response_status,"400 Bad Request"));
    request_name="%2e%2e%2fsecret.txt";assert(upload_handler(&req)==ESP_FAIL);folio_transfer_get_status(&state);
    assert(!strcmp(state.recent[0].name,"无效文件名") && state.recent[0].result==FOLIO_UPLOAD_BAD_NAME && state.recent[0].message[0]);
    assert(state.recent_count==5 && !strcmp(state.recent[3].name,long_name) && !state.recent[3].result && state.recent[3].saved_only);
    response_used=0;assert(status_handler(&req)==ESP_OK && strstr(response_body,"\"recent_count\":5") && strstr(response_body,"\"saved_only\":true") && !strstr(response_body,s_token));
    request_directory=NULL;request_name="wire-short.txt";request_body="he";req.content_len=5;
    assert(upload_handler(&req)==ESP_FAIL);folio_transfer_get_status(&state);assert(state.recent[0].result==FOLIO_UPLOAD_TRUNCATED);
    request_name="saved.MOBI";request_body="hello";req.content_len=5;assert(upload_handler(&req)==ESP_OK && strstr(response_body,"\"saved_only\":false"));
    request_name="saved.AZW3";request_body="hello";assert(upload_handler(&req)==ESP_OK && strstr(response_body,"\"saved_only\":true") && strstr(response_body,"暂不支持阅读"));
    static char body[32770], uploaded[sizeof(body)];
    for(size_t i=0;i<sizeof(body)-1;++i)body[i]=(char)('a'+i%26);
    receive_limit=731;request_body=body;request_name="batched.txt";req.content_len=sizeof(body)-1;
    assert(upload_handler(&req)==ESP_OK);
    FILE* upload_file=fopen(FOLIO_SD_ROOT "/books/batched.txt","rb");assert(upload_file);
    assert(fread(uploaded,1,sizeof(uploaded),upload_file)==sizeof(body)-1);
    assert(!memcmp(uploaded,body,sizeof(body)-1));fclose(upload_file);receive_limit=0;
    // Progress extends the idle deadline through validation, but never past 30 minutes.
    receive_limit=1;
    receive_interval=INT64_C(120000000);
    request_name="slow.txt";request_body="hello";req.content_len=5;
    assert(upload_handler(&req)==ESP_OK && access(FOLIO_SD_ROOT "/books/slow.txt",F_OK)==0);
    request_name="too-slow.txt";request_body="abcdefghijklmnop";req.content_len=16;
    assert(upload_handler(&req)==ESP_FAIL && access(FOLIO_SD_ROOT "/books/too-slow.txt",F_OK)!=0);
    folio_transfer_get_status(&state);assert(state.recent[0].result==FOLIO_UPLOAD_TRUNCATED);
    request_name="stalled.txt";request_body="hello";req.content_len=5;
    receive_timeouts=3;receive_calls=0;
    assert(upload_handler(&req)==ESP_FAIL && receive_calls==3 && access(FOLIO_SD_ROOT "/books/stalled.txt",F_OK)!=0);
    receive_limit=0;receive_interval=0;
    validation_ok=false;
    request_name="abort.txt";request_body="hello";req.content_len=5;stop_on_receive=true;receive_calls=0;
    assert(upload_handler(&req)==ESP_FAIL && receive_calls==1 && atomic_load(&s_stopping));stop_on_receive=false;
    assert(folio_transfer_stop());assert(netif_creates==netif_destroys);assert(folio_transfer_stop());
    folio_transfer_get_status(&state);assert(!state.running && !state.ap_password[0] && !state.url[0]);
    assert(folio_transfer_forget_wifi());folio_network_status_t network;folio_network_get_status(&network);
    assert(!network.has_credentials && !network.running && !folio_network_start_station(error,sizeof(error)));
    assert(folio_transfer_start(NULL,error,sizeof(error)));
    request_body="utc=1793102400";req.content_len=strlen(request_body);unsigned calls=set_clock_calls;
    request_token="00000000000000000000000000000000";
    assert(time_handler(&req)==ESP_FAIL && set_clock_calls==calls);request_token=NULL;
    request_origin="https://evil.example";
    assert(time_handler(&req)==ESP_FAIL && set_clock_calls==calls);request_origin=NULL;
    const char* bad_times[]={"utc=0","utc=-1793102400","utc=9999999999","utc=1704067199","utc=4102444800","utc=1793102400x","utc=1793102400%00"};
    for(unsigned i=0;i<sizeof(bad_times)/sizeof(bad_times[0]);++i){request_body=bad_times[i];req.content_len=strlen(request_body);assert(time_handler(&req)==ESP_FAIL && set_clock_calls==calls);}
    request_body="utc=1704067200";req.content_len=strlen(request_body);assert(time_handler(&req)==ESP_OK);
    request_body="utc=4102444799";req.content_len=strlen(request_body);assert(time_handler(&req)==ESP_OK);
    fail_set_clock=1;request_body="utc=1793102400";req.content_len=strlen(request_body);
    assert(time_handler(&req)==ESP_FAIL && !strcmp(response_status,"500 Internal Server Error"));fail_set_clock=0;
    request_body="ssid=ReadingRoom&password=private-pass&remember=x&utc=1793102400";req.content_len=strlen(request_body);
    assert(wifi_handler(&req)==ESP_FAIL && !s_have_credentials);
    request_body="ssid=ReadingRoom&password=private-pass&remember=0&utc=9999999999999";req.content_len=strlen(request_body);
    assert(wifi_handler(&req)==ESP_FAIL && !s_have_credentials);
    request_body="ssid=ReadingRoom&password=private-pass&remember=0&utc=1793102400";req.content_len=strlen(request_body);
    assert(wifi_handler(&req)==ESP_OK && test_utc==1793102400 && !nvs_writes);
    uint32_t pending;assert(folio_network_take_utc(&pending)==FOLIO_UTC_BROWSER && pending==1793102400 && !folio_network_take_utc(&pending));
    folio_network_get_status(&network);assert(network.has_credentials && network.connecting && network.clock_valid);
    before=netif_creates;assert(!folio_network_start_station(error,sizeof(error)) && netif_creates==before);
    assert(!folio_transfer_forget_wifi());
    assert(folio_transfer_stop());folio_network_get_status(&network);assert(network.has_credentials && !network.running);
    test_utc=0;test_rtc=0;assert(!folio_network_start_station(error,sizeof(error)) && !s_sta);
    test_rtc=1793102400;unsigned servers=http_start_calls;before=netif_creates;
    assert(folio_network_start_station(error,sizeof(error)) && selected_mode==WIFI_MODE_STA && !s_ap && !s_server);
    assert(netif_creates==before+1 && http_start_calls==servers && test_utc==test_rtc);
    assert(!strcmp((const char*)configured_sta.sta.ssid,"ReadingRoom") && !strcmp((const char*)configured_sta.sta.password,"private-pass"));
    before=netif_creates;assert(folio_network_start_station(error,sizeof(error)) && netif_creates==before);
    assert(!folio_transfer_start(NULL,error,sizeof(error)) && netif_creates==before);
    ip_event_got_ip_t ip={.esp_netif=s_sta,.ip_info.ip.addr=0xc0a80106};
    callback(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&ip);
    folio_network_get_status(&network);assert(network.connecting && !network.connected);
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_CONNECTED,NULL);
    ip_event_got_ip_t stale={.esp_netif=NULL,.ip_info.ip.addr=0xc0a80109};
    callback(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&stale);
    callback(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,NULL);
    folio_network_get_status(&network);assert(network.connecting && !network.connected);
    callback(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&ip);
    folio_network_get_status(&network);assert(network.running && network.connected && !network.connecting);
    ip.ip_info.ip.addr=0xc0a80107;
    callback(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&ip);
    assert(!strcmp(s_sta_ip,"192.168.1.7"));
    unsigned existing_inits=wifi_init_calls;test_utc=0;test_rtc=0;
    assert(!folio_network_start_station(error,sizeof(error)) && wifi_init_calls==existing_inits);
    test_rtc=1793102400;
    assert(folio_network_start_station(error,sizeof(error)) && wifi_init_calls==existing_inits && test_utc==test_rtc);
    assert(configured_sta.sta.scan_method==WIFI_ALL_CHANNEL_SCAN && configured_sta.sta.sort_method==WIFI_CONNECT_AP_BY_SIGNAL);
    assert(!folio_network_take_utc(&pending) && ntp_starts==1 && s_time_sync);
    assert(!folio_network_take_utc(&pending) && ntp_starts==1);
    assert(folio_network_sync_time(error,sizeof(error)) && ntp_starts==2 && s_time_sync);
    assert(!strcmp(ntp_servers[0],"ntp.aliyun.com") && !strcmp(ntp_servers[1],"ntp1.aliyun.com") && !strcmp(ntp_servers[2],"time.cloudflare.com"));
    struct timeval ntp_time={.tv_sec=1793102400};ntp_callback(&ntp_time);
    assert(folio_network_take_utc(&pending)==FOLIO_UTC_NTP && pending==1793102400);
    ntp_callback(&ntp_time);folio_network_cancel_time();assert(ntp_stops==2 && !folio_network_take_utc(&pending));
    ntp_callback(&ntp_time);assert(!folio_network_take_utc(&pending));
    folio_transfer_get_status(&state);assert(!state.running && !state.url[0] && !state.sta_url[0]);
    wifi_event_sta_disconnected_t disconnect={.reason=WIFI_REASON_HANDSHAKE_TIMEOUT};
    unsigned initial_connects=connect_attempts;
    for(unsigned i=0;i<4;++i)callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,&disconnect);
    folio_network_get_status(&network);assert(!network.connecting && !network.connected);
    assert(strstr(network.message,"204") && !strstr(network.message,"检查密码"));
    assert(narrow_attempts==3 && connect_attempts==initial_connects+3);
    assert(configured_sta.sta.threshold.authmode==WIFI_AUTH_WPA2_PSK);
    before=wifi_init_calls;assert(folio_network_connect(error,sizeof(error)) && wifi_init_calls==before+1);
    folio_network_get_status(&network);assert(network.connecting);
    fail_wifi_stop=1;assert(!folio_network_stop());before=netif_creates;
    assert(!folio_network_start_station(error,sizeof(error)) && !folio_transfer_start(NULL,error,sizeof(error)) && netif_creates==before);
    fail_wifi_stop=0;assert(folio_network_stop());
    assert(folio_network_start_station(error,sizeof(error)));fail_unregister=1;
    assert(!folio_network_stop() && s_wifi_handler && s_wifi_started);fail_unregister=0;
    fail_loop_delete=1;assert(!folio_network_stop() && s_own_loop && !s_wifi_started);
    assert(!folio_network_start_station(error,sizeof(error)));fail_loop_delete=0;assert(folio_network_stop());
    // A deadline in the middle of a retry must retain the link failure.
    assert(folio_network_start_station(error,sizeof(error)));
    disconnect.reason=WIFI_REASON_AUTH_EXPIRE;
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,&disconnect);
    test_monotonic+=INT64_C(31000000);
    folio_network_get_status(&network);
    assert(!network.connecting && strstr(network.message,"（2）") && narrow_attempts==4);
    assert(folio_network_stop() && folio_network_start_station(error,sizeof(error)));
    disconnect.reason=WIFI_REASON_NO_AP_FOUND;
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,&disconnect);
    assert(narrow_attempts==4);
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_CONNECTED,NULL);
    test_monotonic+=INT64_C(31000000);
    ip.esp_netif=s_sta;
    callback(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&ip);
    folio_network_get_status(&network);
    assert(!network.connecting && !network.connected && strstr(network.message,"DHCP") && !strstr(network.message,"201"));
    assert(folio_network_stop() && folio_network_start_station(error,sizeof(error)));
    test_monotonic+=INT64_C(31000000);
    folio_network_get_status(&network);assert(!network.connecting && !network.connected && !s_sta_requested);
    assert(strstr(network.message,"连接超时") && !strstr(network.message,"DHCP"));
    ip.esp_netif=s_sta;
    callback(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&ip);folio_network_get_status(&network);assert(!network.connected);
    assert(!folio_network_weak_signal(-127) && !folio_network_weak_signal(0));
    assert(folio_network_weak_signal(-126) && folio_network_weak_signal(-75) && !folio_network_weak_signal(-74));
    assert(folio_network_stop() && folio_network_start_station(error,sizeof(error)));
    disconnect.reason=WIFI_REASON_AUTH_EXPIRE;disconnect.rssi=-75;
    initial_connects=connect_attempts;
    for(unsigned i=0;i<4;++i){
        callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,&disconnect);
        ip.esp_netif=s_sta;
        callback(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&ip);
        callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,&disconnect);
        folio_network_get_status(&network);
        assert(network.connecting && network.weak_signal);
        test_monotonic+=999999;
        (void)folio_network_take_utc(&pending);
        assert(connect_attempts==initial_connects+i);
        ++test_monotonic;
        (void)folio_network_take_utc(&pending);
        assert(connect_attempts==initial_connects+i+1);
    }
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,&disconnect);
    folio_network_get_status(&network);
    assert(!network.connecting && !network.weak_signal && strstr(network.message,"-75 dBm"));
    assert(folio_network_stop() && folio_network_start_station(error,sizeof(error)));
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,&disconnect);
    assert(folio_network_stop());
    initial_connects=connect_attempts;
    test_monotonic+=INT64_C(2000000);
    (void)folio_network_take_utc(&pending);
    assert(connect_attempts==initial_connects);
    assert(folio_network_start_station(error,sizeof(error)));
    disconnect.rssi=-74;
    initial_connects=connect_attempts;
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,&disconnect);
    folio_network_get_status(&network);
    assert(network.connecting && !network.weak_signal && connect_attempts==initial_connects+1);
    assert(folio_network_stop());fail_connect=1;assert(folio_network_start_station(error,sizeof(error)));
    folio_network_get_status(&network);assert(!network.connecting && !network.connected);fail_connect=0;assert(folio_network_stop());
    assert(folio_transfer_forget_wifi());folio_network_get_status(&network);assert(!network.has_credentials);
    assert(!folio_network_start_station(error,sizeof(error)) && netif_creates==netif_destroys && !nvs_writes);
    test_rtc=test_utc=0;
    assert(folio_network_scan_start(error,sizeof(error)) && !s_ap && !s_server && !s_sta_requested);
    folio_network_ap_t aps[16];size_t ap_count=99;
    assert(!folio_network_scan_result(aps,16,&ap_count));
    callback(NULL,WIFI_EVENT,WIFI_EVENT_SCAN_DONE,NULL);
    assert(folio_network_scan_result(aps,16,&ap_count) && ap_count==2);
    assert(!strcmp(aps[0].ssid,"Home") && aps[0].secured && !aps[1].secured);
    assert(!folio_network_scan_result(aps,16,&ap_count));
    assert(!folio_network_configure("Home","short",error,sizeof(error)));
    before=wifi_init_calls;
    assert(folio_network_configure("Home","simple-pass",error,sizeof(error)) && s_wifi_initialized && wifi_init_calls==before);
    assert(folio_network_connect(error,sizeof(error)) && s_sta_requested && !s_ap && !s_server);
    test_monotonic+=INT64_C(31000000);
    assert(folio_network_configure("Home","simple-pass",error,sizeof(error)) && !s_wifi_initialized);
    assert(folio_network_connect(error,sizeof(error)) && wifi_init_calls==before+1);
    assert(folio_network_stop() && netif_creates==netif_destroys);
    char restored[65];assert(folio_network_saved_password("Home",restored,sizeof(restored)) && !strcmp(restored,"simple-pass"));
    // Simulated reboot loses RAM but reloads the selected network from NVS.
    wipe(&s_ram_credentials,sizeof(s_ram_credentials));s_have_credentials=false;
    assert(folio_network_connect(error,sizeof(error)) && !strcmp((char*)configured_sta.sta.ssid,"Home"));
    assert(!strcmp((char*)configured_sta.sta.password,"simple-pass"));
    disconnect.reason=WIFI_REASON_AUTH_EXPIRE;disconnect.rssi=-68;
    before=connect_attempts;
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,&disconnect);
    fail_connect=1;
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_START,NULL);
    fail_connect=0;
    folio_network_get_status(&network);
    assert(connect_attempts==before+1 && network.connecting && s_sta_requested);
    callback(NULL,WIFI_EVENT,WIFI_EVENT_STA_CONNECTED,NULL);
    ip.esp_netif=s_sta;
    callback(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&ip);
    folio_network_get_status(&network);assert(network.connected);
    assert(!folio_network_take_utc(&pending) && ntp_starts==2);
    test_monotonic+=INT64_C(3600000000);
    assert(!folio_network_take_utc(&pending) && ntp_starts==3);
    ntp_callback(&ntp_time);
    assert(folio_network_stop());
    test_monotonic+=2500000;
    assert(folio_network_take_utc(&pending) && pending==1793102402);
    assert(!folio_network_take_utc(&pending) && ntp_starts==3);
    assert(folio_network_configure("Guest","guest-pass",error,sizeof(error)));
    fail_nvs_commit=true;assert(!folio_network_configure("Home","changed-pass",error,sizeof(error)));fail_nvs_commit=false;
    assert(folio_network_saved_password("Home",restored,sizeof(restored)) && !strcmp(restored,"simple-pass"));
    assert(folio_network_forget("Home",error,sizeof(error)) && !folio_network_saved_password("Home",restored,sizeof(restored)));
    assert(folio_network_saved_password("Guest",restored,sizeof(restored)) && !strcmp(restored,"guest-pass"));
    for(unsigned i=0;i<7;++i){char name[16];snprintf(name,sizeof(name),"Saved%u",i);assert(folio_network_configure(name,"password8",error,sizeof(error)));}
    // Old releases kept the selected network at an arbitrary array position.
    wifi_profiles_t old_order;
    assert(persisted_profile_size == sizeof(old_order));
    memcpy(&old_order, persisted_profiles, sizeof(old_order));
    assert(old_order.count == WIFI_PROFILE_LIMIT && !strcmp(old_order.items[0].ssid, "Guest"));
    old_order.active = 0;
    memcpy(persisted_profiles, &old_order, sizeof(old_order));
    assert(!folio_network_configure("Ninth","short",error,sizeof(error)));
    fail_nvs_commit=true;
    assert(!folio_network_configure("Ninth","password8",error,sizeof(error)));
    fail_nvs_commit=false;
    assert(!memcmp(&old_order, persisted_profiles, sizeof(old_order)));
    assert(folio_network_configure("Ninth","password8",error,sizeof(error)));
    assert(!folio_network_saved_password("Saved0",NULL,0));
    assert(folio_network_saved_password("Guest",restored,sizeof(restored)) && !strcmp(restored,"guest-pass"));
    assert(folio_network_configure("Saved1","replaced-pass",error,sizeof(error)));
    before=nvs_writes;
    assert(folio_network_configure("Saved1","replaced-pass",error,sizeof(error)));
    assert(folio_network_saved_password("Saved2",NULL,0) && nvs_writes==before);
    assert(folio_network_configure("Tenth","password8",error,sizeof(error)));
    assert(!folio_network_saved_password("Saved2",NULL,0));
    assert(folio_network_saved_password("Saved1",restored,sizeof(restored)) && !strcmp(restored,"replaced-pass"));
    wifi_profiles_t recent;
    assert(profiles_load(&recent) && recent.count==WIFI_PROFILE_LIMIT);
    wipe(&s_ram_credentials,sizeof(s_ram_credentials));s_have_credentials=false;
    credentials_t selected;
    assert(credentials_load(&selected) && !strcmp(selected.ssid,"Tenth"));
    assert(folio_network_forget("Tenth",error,sizeof(error)));
    assert(credentials_load(&selected) && !strcmp(selected.ssid,"Saved1"));
    persisted_profiles[0]^=0x80;
    assert(!folio_network_saved_password("Guest",restored,sizeof(restored)) && !folio_network_configure("Guest","new-pass",error,sizeof(error)));
    persisted_profiles[0]^=0x80;
    assert(folio_transfer_forget_wifi() && !folio_network_saved_password("Guest",restored,sizeof(restored)));
    check_wifi_profile_recovery();
    check_saved_mask();
    check_wifi_limited_space();
    check_delayed_shutdown();
    check_scan_cleanup();
    printf("transfer lifecycle: no-code session/Host/Origin/token/no-CORS, fixed AP/rotating token, picture aliases, 255-byte UTF8 paths/percent-header/delete-form, save-only responses/recent ring, upload deadlines, delayed shutdown, disconnect, Wi-Fi scans/leases/persistence/SNTP/resource ownership passed\n");
    return 0;
}

esp_err_t esp_wifi_scan_start(const void* c,bool block){(void)c;assert(!block);scan_index=0;return fail_scan_start?ESP_FAIL:ESP_OK;}
esp_err_t esp_wifi_scan_get_ap_record(wifi_ap_record_t* record){
    // Repeated APs should not hide the next distinct network after row 16.
    if(fail_scan_read || scan_index>=18)return ESP_FAIL;
    memset(record,0,sizeof(*record));
    strcpy((char*)record->ssid,scan_index<17?"Home":"Guest");
    record->authmode=scan_index<17?WIFI_AUTH_WPA2_PSK:WIFI_AUTH_OPEN;
    record->rssi=-40-(int)scan_index++;
    return ESP_OK;
}
esp_err_t esp_wifi_clear_ap_list(void){++scan_clears;scan_index=18;return ESP_OK;}
uint32_t esp_random(void){uint32_t x;esp_fill_random(&x,sizeof(x));return x;}
