#pragma once
#include "folio_weread_client.h"
namespace folio::weread {
enum class SessionLoad { Missing, Loaded, Invalid, Failed };
SessionLoad LoadSession(Session* out);
bool SaveSession(const Session& session);
bool EraseSession();
enum class AccessPause : uint8_t { None, Expired, Denied, RateLimited };
bool LoadAccessPause(AccessPause* out, uint32_t* retry_after);
bool SaveAccessPause(AccessPause pause, uint32_t retry_after);
}
