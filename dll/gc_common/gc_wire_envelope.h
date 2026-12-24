#ifndef GBE_GC_WIRE_ENVELOPE_H
#define GBE_GC_WIRE_ENVELOPE_H

#include <cstddef>
#include <cstdint>
#include <string>

namespace gbe {
namespace gc {

inline constexpr uint32_t kProtoMask        = 0x80000000u;
inline constexpr uint32_t kEMsgClientToGC   = 5452u;
inline constexpr uint32_t kEMsgClientFromGC = 5453u;
inline constexpr uint64_t kJobIdNil         = 0xFFFFFFFFFFFFFFFFULL;

constexpr uint32_t MaskEMsg(uint32_t msg_type) noexcept {
    return msg_type & (~kProtoMask);
}

// Transport-agnostic delivery context shared across Valve GC games (Dota 2 570, CS:GO/CS2 730, TF2 440).
struct GcDeliveryContext {
    uint32_t app_id{0};
    uint64_t steam_id{0};
    bool wrapped{false};
    std::string outer_session_field_raw;

    static GcDeliveryContext Direct(uint32_t app_id, uint64_t steam_id) {
        GcDeliveryContext ctx;
        ctx.app_id = app_id;
        ctx.steam_id = steam_id;
        ctx.wrapped = false;
        return ctx;
    }

    static GcDeliveryContext Wrapped(uint32_t app_id, uint64_t steam_id, std::string outer_session_raw) {
        GcDeliveryContext ctx;
        ctx.app_id = app_id;
        ctx.steam_id = steam_id;
        ctx.wrapped = true;
        ctx.outer_session_field_raw = std::move(outer_session_raw);
        return ctx;
    }
};

struct GcDecodedPacket {
    bool valid{false};
    uint32_t inner_emsg{0};
    bool has_source_job{false};
    uint64_t source_job_id{kJobIdNil};
    bool has_target_job{false};
    uint64_t target_job_id{kJobIdNil};
    std::string body;
    GcDeliveryContext delivery;
};

// Lightweight protobuf wire helpers for envelope header inspection/construction.
bool ReadVarUint64(const uint8_t *data, size_t size, size_t &offset, uint64_t &value) noexcept;
void AppendVarUint64(std::string &buf, uint64_t value);
void AppendFixed32LE(std::string &buf, uint32_t value);
void AppendFixed64LE(std::string &buf, uint64_t value);
void AppendProtoVarInt(std::string &buf, uint32_t field_number, uint64_t value);
void AppendProtoFixed64(std::string &buf, uint32_t field_number, uint64_t value);
void AppendProtoBytes(std::string &buf, uint32_t field_number, const void *data, size_t size);
inline void AppendProtoString(std::string &buf, uint32_t field_number, const std::string &str) {
    AppendProtoBytes(buf, field_number, str.data(), str.size());
}

// Hex encoding/decoding utilities shared by GC persistence & template patchers.
std::string FormatHex(const uint8_t *data, size_t size);
bool DecodeHexString(const char *hex, std::string &decoded);

// Extract inner GC protobuf frame from a Wrapped 5453 (k_EMsgClientFromGC -> CMsgGCClient) message.
// If `expected_inner_emsg != 0`, verifies the inner masked EMsg matches.
bool ExtractWrappedClientFromGcPayload(
    const std::string &wrapped_message,
    uint32_t expected_inner_emsg,
    std::string &out_inner_payload);

// Decode a Direct GC protobuf frame (ProtoBufMsgHeader_t + CMsgProtoBufHeader + body).
bool DecodeDirectGcPacket(
    uint32_t app_id,
    uint64_t local_steam_id,
    uint32_t raw_msg_type,
    const void *pub_data,
    uint32_t cub_data,
    GcDecodedPacket &out_packet);

// Decode a Wrapped 5452 (k_EMsgClientToGC -> CMsgGCClient) frame into the same GcDecodedPacket representation.
bool DecodeWrappedClientToGcPacket(
    uint32_t default_app_id,
    uint64_t local_steam_id,
    const void *pub_data,
    uint32_t cub_data,
    GcDecodedPacket &out_packet);

// Build inner GC protobuf payload (8-byte ProtoBufMsgHeader_t + optional target_job header + body).
bool BuildInnerGcProtoPayload(
    uint32_t inner_emsg,
    bool has_target_job,
    uint64_t target_job_id,
    const std::string &body,
    std::string &out_inner_payload);

// Wrap an already-built inner GC payload for final delivery (either Direct or 5453 k_EMsgClientFromGC).
bool WrapOutboundGcPayload(
    const GcDeliveryContext &delivery,
    uint32_t inner_emsg,
    const std::string &inner_payload,
    uint32_t &out_wire_msg_type,
    std::string &out_wire_payload);

// One-step helper: build inner GC reply + wrap according to delivery context.
bool BuildOutboundGcReply(
    const GcDeliveryContext &delivery,
    uint32_t response_emsg,
    bool has_target_job,
    uint64_t target_job_id,
    const std::string &response_body,
    uint32_t &out_wire_msg_type,
    std::string &out_wire_payload);

} // namespace gc
} // namespace gbe

#endif // GBE_GC_WIRE_ENVELOPE_H
