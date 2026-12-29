#include "gc_common/gc_wire_envelope.h"

#include <cctype>
#include <cstdio>
#include <cstring>

namespace gbe {
namespace gc {

namespace {

struct ProtoFieldSpan {
    bool found{false};
    uint32_t wire_type{0};
    size_t value_offset{0};
    size_t value_size{0};
};

ProtoFieldSpan FindProtoField(const uint8_t *data, size_t size, uint32_t wanted_field) noexcept {
    size_t offset = 0;
    while (offset < size) {
        uint64_t key = 0;
        if (!ReadVarUint64(data, size, offset, key))
            return {};

        const uint32_t field_number = static_cast<uint32_t>(key >> 3);
        if (field_number == 0u)
            return {};
        const uint32_t wire_type = static_cast<uint32_t>(key & 0x7u);
        const size_t value_offset = offset;
        size_t value_size = 0;

        switch (wire_type) {
            case 0: { // Varint
                const size_t begin = offset;
                uint64_t ignored = 0;
                if (!ReadVarUint64(data, size, offset, ignored))
                    return {};
                value_size = offset - begin;
                break;
            }
            case 1: { // Fixed64
                if (size - offset < 8u)
                    return {};
                offset += 8u;
                value_size = 8u;
                break;
            }
            case 2: { // Length-delimited
                uint64_t len = 0;
                if (!ReadVarUint64(data, size, offset, len) || len > size - offset)
                    return {};
                const size_t payload_begin = offset;
                offset += static_cast<size_t>(len);
                if (field_number == wanted_field) {
                    return ProtoFieldSpan{true, wire_type, payload_begin, static_cast<size_t>(len)};
                }
                continue;
            }
            case 5: { // Fixed32
                if (size - offset < 4u)
                    return {};
                offset += 4u;
                value_size = 4u;
                break;
            }
            default:
                return {};
        }

        if (field_number == wanted_field) {
            return ProtoFieldSpan{true, wire_type, value_offset, value_size};
        }
    }
    return {};
}

bool ExtractFieldUint64(const uint8_t *data, size_t size, const ProtoFieldSpan &span, uint64_t &out_val) noexcept {
    if (!data || !span.found || span.value_offset > size || span.value_size > size - span.value_offset)
        return false;
    if (span.wire_type == 0) {
        size_t off = span.value_offset;
        return ReadVarUint64(data, size, off, out_val);
    }
    if (span.wire_type == 1 && span.value_size == 8) {
        uint64_t v = 0;
        std::memcpy(&v, data + span.value_offset, 8);
        out_val = v;
        return true;
    }
    if (span.wire_type == 5 && span.value_size == 4) {
        uint32_t v = 0;
        std::memcpy(&v, data + span.value_offset, 4);
        out_val = v;
        return true;
    }
    return false;
}

} // namespace

bool ReadVarUint64(const uint8_t *data, size_t size, size_t &offset, uint64_t &value) noexcept {
    if (!data || offset >= size)
        return false;

    value = 0;
    int shift = 0;
    while (offset < size && shift <= 63) {
        const uint8_t byte = data[offset++];
        if (shift == 63 && byte > 1u)
            return false;
        value |= static_cast<uint64_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0)
            return true;
        shift += 7;
    }
    return false;
}

void AppendVarUint64(std::string &buf, uint64_t value) {
    do {
        uint8_t byte = static_cast<uint8_t>(value & 0x7Fu);
        value >>= 7;
        if (value != 0)
            byte |= 0x80u;
        buf.push_back(static_cast<char>(byte));
    } while (value != 0);
}

void AppendFixed32LE(std::string &buf, uint32_t value) {
    char raw[4];
    std::memcpy(raw, &value, sizeof(raw));
    buf.append(raw, sizeof(raw));
}

void AppendFixed64LE(std::string &buf, uint64_t value) {
    char raw[8];
    std::memcpy(raw, &value, sizeof(raw));
    buf.append(raw, sizeof(raw));
}

void AppendProtoVarInt(std::string &buf, uint32_t field_number, uint64_t value) {
    AppendVarUint64(buf, (static_cast<uint64_t>(field_number) << 3) | 0u);
    AppendVarUint64(buf, value);
}

void AppendProtoFixed64(std::string &buf, uint32_t field_number, uint64_t value) {
    AppendVarUint64(buf, (static_cast<uint64_t>(field_number) << 3) | 1u);
    AppendFixed64LE(buf, value);
}

void AppendProtoBytes(std::string &buf, uint32_t field_number, const void *data, size_t size) {
    AppendVarUint64(buf, (static_cast<uint64_t>(field_number) << 3) | 2u);
    AppendVarUint64(buf, size);
    if (data && size > 0) {
        buf.append(static_cast<const char *>(data), size);
    }
}

std::string FormatHex(const uint8_t *data, size_t size) {
    if (!data || size == 0)
        return {};

    static constexpr char kHexDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2u);
    for (size_t i = 0; i < size; ++i) {
        const uint8_t b = data[i];
        out.push_back(kHexDigits[(b >> 4) & 0x0Fu]);
        out.push_back(kHexDigits[b & 0x0Fu]);
    }
    return out;
}

bool DecodeHexString(const char *hex, std::string &decoded) {
    decoded.clear();
    if (!hex)
        return false;

    auto hex_nibble = [](unsigned char ch, uint8_t &out) noexcept -> bool {
        if (ch >= '0' && ch <= '9') {
            out = static_cast<uint8_t>(ch - '0');
            return true;
        }
        if (ch >= 'a' && ch <= 'f') {
            out = static_cast<uint8_t>(10 + (ch - 'a'));
            return true;
        }
        if (ch >= 'A' && ch <= 'F') {
            out = static_cast<uint8_t>(10 + (ch - 'A'));
            return true;
        }
        return false;
    };

    uint8_t high_nibble = 0;
    bool have_high = false;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(hex); *p != '\0'; ++p) {
        if (std::isspace(*p) != 0)
            continue;
        uint8_t nib = 0;
        if (!hex_nibble(*p, nib)) {
            decoded.clear();
            return false;
        }
        if (!have_high) {
            high_nibble = nib;
            have_high = true;
        } else {
            decoded.push_back(static_cast<char>((high_nibble << 4) | nib));
            have_high = false;
        }
    }
    if (have_high) {
        decoded.clear();
        return false;
    }
    return true;
}

bool ExtractWrappedClientFromGcPayload(
    const std::string &wrapped_message,
    uint32_t expected_inner_emsg,
    std::string &out_inner_payload) {
    out_inner_payload.clear();
    if (wrapped_message.size() < 8u)
        return false;

    const auto *bytes = reinterpret_cast<const uint8_t *>(wrapped_message.data());
    uint32_t outer_raw_emsg = 0;
    uint32_t outer_hdr_len = 0;
    std::memcpy(&outer_raw_emsg, bytes, 4);
    std::memcpy(&outer_hdr_len, bytes + 4, 4);
    if (MaskEMsg(outer_raw_emsg) != kEMsgClientFromGC)
        return false;

    if (outer_hdr_len > wrapped_message.size() - 8u)
        return false;
    const size_t outer_body_offset = 8u + static_cast<size_t>(outer_hdr_len);

    const uint8_t *outer_body = bytes + outer_body_offset;
    const size_t outer_body_size = wrapped_message.size() - outer_body_offset;

    const ProtoFieldSpan payload_span = FindProtoField(outer_body, outer_body_size, 3u);
    if (!payload_span.found || payload_span.wire_type != 2u || payload_span.value_size < 8u)
        return false;

    const uint8_t *inner_frame = outer_body + payload_span.value_offset;
    uint32_t inner_raw_emsg = 0;
    std::memcpy(&inner_raw_emsg, inner_frame, 4);
    if (expected_inner_emsg != 0u && MaskEMsg(inner_raw_emsg) != MaskEMsg(expected_inner_emsg))
        return false;

    out_inner_payload.assign(reinterpret_cast<const char *>(inner_frame), payload_span.value_size);
    return true;
}

bool DecodeDirectGcPacket(
    uint32_t app_id,
    uint64_t local_steam_id,
    uint32_t raw_msg_type,
    const void *pub_data,
    uint32_t cub_data,
    GcDecodedPacket &out_packet) {
    out_packet = GcDecodedPacket{};
    if ((raw_msg_type & kProtoMask) == 0 || !pub_data || cub_data < 8)
        return false;

    const auto *bytes = static_cast<const uint8_t *>(pub_data);
    uint32_t raw_emsg = 0;
    uint32_t hdr_len = 0;
    std::memcpy(&raw_emsg, bytes, 4);
    std::memcpy(&hdr_len, bytes + 4, 4);

    if (hdr_len > cub_data - 8u)
        return false;

    const uint8_t *hdr_ptr = bytes + 8;
    const size_t body_offset = 8u + static_cast<size_t>(hdr_len);

    // CMsgProtoBufHeader: field 10 = job_id_source (fixed64), field 11 = job_id_target (fixed64)
    const ProtoFieldSpan job_src_span = FindProtoField(hdr_ptr, hdr_len, 10u);
    uint64_t src_job = kJobIdNil;
    if (ExtractFieldUint64(hdr_ptr, hdr_len, job_src_span, src_job) && src_job != kJobIdNil) {
        out_packet.has_source_job = true;
        out_packet.source_job_id = src_job;
    }
    const ProtoFieldSpan job_tgt_span = FindProtoField(hdr_ptr, hdr_len, 11u);
    uint64_t tgt_job = kJobIdNil;
    if (ExtractFieldUint64(hdr_ptr, hdr_len, job_tgt_span, tgt_job)) {
        out_packet.has_target_job = true;
        out_packet.target_job_id = tgt_job;
    }

    out_packet.valid = true;
    out_packet.inner_emsg = MaskEMsg(raw_msg_type != 0 ? raw_msg_type : raw_emsg);
    out_packet.body.assign(reinterpret_cast<const char *>(bytes + body_offset), cub_data - body_offset);
    out_packet.delivery = GcDeliveryContext::Direct(app_id, local_steam_id);
    return true;
}

bool DecodeWrappedClientToGcPacket(
    uint32_t default_app_id,
    uint64_t local_steam_id,
    const void *pub_data,
    uint32_t cub_data,
    GcDecodedPacket &out_packet) {
    out_packet = GcDecodedPacket{};
    if (!pub_data || cub_data < 8)
        return false;

    const auto *bytes = static_cast<const uint8_t *>(pub_data);
    uint32_t outer_raw_emsg = 0;
    uint32_t outer_hdr_len = 0;
    std::memcpy(&outer_raw_emsg, bytes, 4);
    std::memcpy(&outer_hdr_len, bytes + 4, 4);

    if (MaskEMsg(outer_raw_emsg) != kEMsgClientToGC)
        return false;

    if (outer_hdr_len > cub_data - 8u)
        return false;
    const size_t outer_body_offset = 8u + static_cast<size_t>(outer_hdr_len);

    const uint8_t *outer_hdr = bytes + 8;
    const uint8_t *outer_body = bytes + outer_body_offset;
    const size_t outer_body_size = cub_data - outer_body_offset;

    // Outer CMsgProtoBufHeader field 2 = client_sessionid (preserve exact raw varint bytes).
    const ProtoFieldSpan outer_sess = FindProtoField(outer_hdr, outer_hdr_len, 2u);
    if (!outer_sess.found)
        return false;

    std::string outer_session_raw(
        reinterpret_cast<const char *>(outer_hdr + outer_sess.value_offset),
        outer_sess.value_size);

    // Outer CMsgGCClient: field 1 = appid, field 3 = payload
    uint32_t resolved_app_id = default_app_id;
    uint64_t parsed_app_id = 0;
    if (ExtractFieldUint64(outer_body, outer_body_size, FindProtoField(outer_body, outer_body_size, 1u), parsed_app_id) && parsed_app_id != 0) {
        resolved_app_id = static_cast<uint32_t>(parsed_app_id);
    }

    const ProtoFieldSpan payload_span = FindProtoField(outer_body, outer_body_size, 3u);
    if (!payload_span.found || payload_span.wire_type != 2u || payload_span.value_size < 8u)
        return false;

    const uint8_t *inner_frame = outer_body + payload_span.value_offset;
    uint32_t inner_raw_emsg = 0;
    uint32_t inner_hdr_len = 0;
    std::memcpy(&inner_raw_emsg, inner_frame, 4);
    std::memcpy(&inner_hdr_len, inner_frame + 4, 4);

    if (inner_hdr_len > payload_span.value_size - 8u)
        return false;
    const size_t inner_body_offset = 8u + static_cast<size_t>(inner_hdr_len);

    const uint8_t *inner_hdr = inner_frame + 8;
    ProtoFieldSpan req_job_span = FindProtoField(inner_hdr, inner_hdr_len, 10u);
    if (!req_job_span.found) {
        req_job_span = FindProtoField(inner_hdr, inner_hdr_len, 11u);
    }
    uint64_t req_job = kJobIdNil;
    if (ExtractFieldUint64(inner_hdr, inner_hdr_len, req_job_span, req_job) && req_job != kJobIdNil) {
        out_packet.has_source_job = true;
        out_packet.source_job_id = req_job;
    }

    out_packet.valid = true;
    out_packet.inner_emsg = MaskEMsg(inner_raw_emsg);
    out_packet.body.assign(
        reinterpret_cast<const char *>(inner_frame + inner_body_offset),
        payload_span.value_size - inner_body_offset);
    out_packet.delivery = GcDeliveryContext::Wrapped(resolved_app_id, local_steam_id, std::move(outer_session_raw));
    return true;
}

bool BuildInnerGcProtoPayload(
    uint32_t inner_emsg,
    bool has_target_job,
    uint64_t target_job_id,
    const std::string &body,
    std::string &out_inner_payload) {
    out_inner_payload.clear();
    AppendFixed32LE(out_inner_payload, inner_emsg | kProtoMask);
    if (has_target_job) {
        // CMsgProtoBufHeader field 11 (job_id_target, fixed64) -> tag = (11 << 3) | 1 = 0x59 (9 bytes total)
        AppendFixed32LE(out_inner_payload, 9u);
        out_inner_payload.push_back(static_cast<char>(0x59));
        AppendFixed64LE(out_inner_payload, target_job_id);
    } else {
        AppendFixed32LE(out_inner_payload, 0u);
    }
    out_inner_payload.append(body);
    return true;
}

bool WrapOutboundGcPayload(
    const GcDeliveryContext &delivery,
    uint32_t inner_emsg,
    const std::string &inner_payload,
    uint32_t &out_wire_msg_type,
    std::string &out_wire_payload) {
    if (!delivery.wrapped) {
        out_wire_msg_type = inner_emsg | kProtoMask;
        out_wire_payload = inner_payload;
        return true;
    }

    if (delivery.outer_session_field_raw.empty() || inner_payload.size() < sizeof(uint32_t))
        return false;

    uint32_t inner_emsg_flagged = 0;
    std::memcpy(&inner_emsg_flagged, inner_payload.data(), sizeof(inner_emsg_flagged));

    std::string outer_body;
    AppendProtoVarInt(outer_body, 1u, delivery.app_id);
    AppendProtoVarInt(outer_body, 2u, inner_emsg_flagged);
    AppendProtoString(outer_body, 3u, inner_payload);

    std::string outer_header;
    AppendProtoFixed64(outer_header, 1u, delivery.steam_id);
    AppendVarUint64(outer_header, (static_cast<uint64_t>(2u) << 3) | 0u);
    outer_header.append(delivery.outer_session_field_raw);

    out_wire_payload.clear();
    AppendFixed32LE(out_wire_payload, kEMsgClientFromGC | kProtoMask);
    AppendFixed32LE(out_wire_payload, static_cast<uint32_t>(outer_header.size()));
    out_wire_payload.append(outer_header);
    out_wire_payload.append(outer_body);
    out_wire_msg_type = kEMsgClientFromGC | kProtoMask;
    return true;
}

bool BuildOutboundGcReply(
    const GcDeliveryContext &delivery,
    uint32_t response_emsg,
    bool has_target_job,
    uint64_t target_job_id,
    const std::string &response_body,
    uint32_t &out_wire_msg_type,
    std::string &out_wire_payload) {
    std::string inner_payload;
    if (!BuildInnerGcProtoPayload(response_emsg, has_target_job, target_job_id, response_body, inner_payload))
        return false;
    return WrapOutboundGcPayload(delivery, response_emsg, inner_payload, out_wire_msg_type, out_wire_payload);
}

} // namespace gc
} // namespace gbe
