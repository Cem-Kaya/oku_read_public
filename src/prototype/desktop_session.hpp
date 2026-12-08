#pragma once
#include <windows.h>
#include <wtsapi32.h>

namespace okuread::prototype {
// Read only the local session's state. No polling, foreign window queries,
// settings changes or session/user identifiers are persisted.
inline bool desktop_session_available(DWORD session_id) {
    LPWSTR buffer{};DWORD bytes{};
    const auto queried=WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,session_id,WTSSessionInfoEx,&buffer,&bytes);
    bool available=false;
    if(queried && buffer && bytes>=sizeof(WTSINFOEXW)) {
        const auto& info=*reinterpret_cast<const WTSINFOEXW*>(buffer);
        available=info.Level==1 && info.Data.WTSInfoExLevel1.SessionId==session_id &&
            info.Data.WTSInfoExLevel1.SessionState==WTSActive && info.Data.WTSInfoExLevel1.SessionFlags==WTS_SESSIONSTATE_UNLOCK;
    }
    if(buffer)WTSFreeMemory(buffer);return available;
}
}
