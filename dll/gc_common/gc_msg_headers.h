#ifndef GBE_GC_MSG_HEADERS_H
#define GBE_GC_MSG_HEADERS_H

#include "steam/steamtypes.h"
#include <cstring>
#include <string>

inline constexpr int GC_MIN_VERSION = 20091217;

#pragma pack(push, 1)
//-----------------------------------------------------------------------------
// Purpose: Header for messages from a client or gameserver to or from the GC
//-----------------------------------------------------------------------------
struct GCMsgHdr_t
{
    uint32 m_eMsg;      // The message type
    uint64 m_ulSteamID; // User's SteamID
};

//-----------------------------------------------------------------------------
// Purpose: Header for messages from a client or gameserver to or from the GC
//          That contains source and destination jobs for the purpose of
//          replying messages.
//-----------------------------------------------------------------------------
struct GCMsgHdrEx_t
{
    uint32 m_eMsg;      // The message type
    uint64 m_ulSteamID; // User's SteamID
    uint16 m_nHdrVersion;
    JobID_t m_JobIDTarget;
    JobID_t m_JobIDSource;
};

struct ProtoBufMsgHeader_t
{
    uint32 m_EMsgFlagged;       // High bit should be set to indicate this message header type is in use.
    uint32 m_cubProtoBufExtHdr; // Size of the extended CMsgProtoBufHeader before the body.
};
#pragma pack(pop)

template <class T>
inline void ser_var(std::string &buf, const T &input)
{
    buf.append(reinterpret_cast<const char *>(&input), sizeof(T));
}

inline void ser_varstring(std::string &buf, const std::string &input)
{
    uint16 len = static_cast<uint16>(input.size());
    if (len != 0) {
        ser_var<uint16>(buf, len + 1);
        buf.append(input + '\0');
    } else {
        ser_var<uint16>(buf, 0);
    }
}

template <class T>
inline T deser_var(const char *&p)
{
    T output;
    std::memcpy(&output, p, sizeof(T));
    p += sizeof(T);
    return output;
}

#endif // GBE_GC_MSG_HEADERS_H
