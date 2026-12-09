#include "folio_weread_session.h"
#include <nvs.h>
#include <nvs_flash.h>
#include <cstdint>
#include <cstring>
#include <cstddef>
namespace folio::weread {
namespace {
constexpr uint32_t session_magic=0x46575331,session_version=1;
struct Record {uint32_t magic=session_magic,version=session_version;Session session;uint32_t checksum=0;};
static_assert(sizeof(Session)==2112,"Update stored session format if fields change");
uint32_t checksum(const Record& r){
    uint32_t h=2166136261u;const auto* p=reinterpret_cast<const unsigned char*>(&r);
    for(size_t i=0;i<offsetof(Record,checksum);++i)h=(h^p[i])*16777619u;
    return h;
}
struct Handle {nvs_handle_t h=0;bool opened=false;~Handle(){if(opened)nvs_close(h);}
    esp_err_t open(nvs_open_mode_t mode){esp_err_t e=nvs_flash_init();if(e!=ESP_OK)return e;
        e=nvs_open("folio_weread",mode,&h);opened=e==ESP_OK;return e;}};
}
SessionLoad LoadSession(Session* out){
    if(!out)return SessionLoad::Failed;
    *out=Session{};
    Handle h;esp_err_t e=h.open(NVS_READONLY);
    if(e==ESP_ERR_NVS_NOT_FOUND)return SessionLoad::Missing;
    if(e!=ESP_OK)return SessionLoad::Failed;
    size_t size=0;e=nvs_get_blob(h.h,"session",nullptr,&size);
    if(e==ESP_ERR_NVS_NOT_FOUND)return SessionLoad::Missing;
    if(e!=ESP_OK)return SessionLoad::Failed;
    if(size!=sizeof(Record))return SessionLoad::Invalid;
    Record r;e=nvs_get_blob(h.h,"session",&r,&size);
    if(e!=ESP_OK)return SessionLoad::Failed;
    if(size!=sizeof(r)||r.magic!=session_magic||r.version!=session_version||r.checksum!=checksum(r)||!r.session.Valid())return SessionLoad::Invalid;
    *out=r.session;return SessionLoad::Loaded;
}
bool SaveSession(const Session& session){
    if(!session.Valid())return false;
    Handle h;if(h.open(NVS_READWRITE)!=ESP_OK)return false;
    Record r;
    size_t size=0;
    esp_err_t err=nvs_get_blob(h.h,"session",nullptr,&size);
    if(err!=ESP_OK && err!=ESP_ERR_NVS_NOT_FOUND)return false;
    if(err==ESP_OK && size==sizeof(r)){
        if(nvs_get_blob(h.h,"session",&r,&size)!=ESP_OK)return false;
        if(size==sizeof(r) && r.magic==session_magic && r.version==session_version &&
           r.checksum==checksum(r) && !memcmp(&session,&r.session,sizeof(session)))return true;
    }
    r.magic=session_magic;r.version=session_version;r.session=session;r.checksum=checksum(r);
    return nvs_set_blob(h.h,"session",&r,sizeof(r))==ESP_OK&&nvs_commit(h.h)==ESP_OK;
}
bool EraseSession(){
    Handle h;esp_err_t e=h.open(NVS_READWRITE);
    if(e!=ESP_OK)return false;
    e=nvs_erase_key(h.h,"session");
    if(e==ESP_ERR_NVS_NOT_FOUND)return true;
    return e==ESP_OK&&nvs_commit(h.h)==ESP_OK;
}

struct PauseRecord { uint32_t reason, retry_after; };
bool LoadAccessPause(AccessPause* out, uint32_t* retry_after) {
    Handle h;
    esp_err_t err = h.open(NVS_READONLY);
    PauseRecord saved{};
    size_t size = sizeof(saved);
    if (err == ESP_OK) err = nvs_get_blob(h.h, "access_pause", &saved, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) { *out = AccessPause::None; *retry_after = 0; return true; }
    if (err != ESP_OK || size != sizeof(saved) || saved.reason > static_cast<uint32_t>(AccessPause::RateLimited)) return false;
    *out = static_cast<AccessPause>(saved.reason);
    *retry_after = saved.retry_after;
    return true;
}
bool SaveAccessPause(AccessPause pause, uint32_t retry_after) {
    const PauseRecord saved{static_cast<uint32_t>(pause), retry_after};
    Handle h;
    return h.open(NVS_READWRITE) == ESP_OK &&
        nvs_set_blob(h.h, "access_pause", &saved, sizeof(saved)) == ESP_OK &&
        nvs_commit(h.h) == ESP_OK;
}
}
