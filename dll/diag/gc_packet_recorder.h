#ifndef GBE_GC_PACKET_RECORDER_H
#define GBE_GC_PACKET_RECORDER_H

#include <cstddef>
#include <cstdint>

namespace gbe {
namespace diag {

enum class PacketDir : uint8_t {
    SendToGc   = 0,
    RecvFromGc = 1,
};

// Returns human-readable symbolic name for known Valve Base / Dota 2 / CS:GO GC EMsgs, or "UNKNOWN_EMSG".
const char *LookupGcEMsgName(uint32_t app_id, uint32_t masked_emsg) noexcept;

// True when GBE_TRACE_PACKETS=1 (or GBE_LOG=trace or SetPacketRecorderEnabled(true)) is active.
bool IsPacketRecorderEnabled() noexcept;
void SetPacketRecorderEnabled(bool enabled) noexcept;

// Flight recorder for GC packets: logs direction, role (CLIENT_GC / SERVER_GC), symbolic EMsg name,
// JobID, and decoded Protobuf ShortDebugString() when schema is known (with hex preview fallback).
void RecordGcPacket(
    PacketDir dir,
    bool is_server,
    const void *gc_instance,
    uint32_t app_id,
    uint32_t raw_or_masked_emsg,
    bool wrapped,
    bool has_job,
    uint64_t job_id,
    const void *body_data,
    size_t body_size) noexcept;

} // namespace diag
} // namespace gbe

#endif // GBE_GC_PACKET_RECORDER_H
