/* Dota 2 Low-Level Proto Wire Helpers, Diagnostics & Donor Capture Runtime Byte Patchers */

#include "dota2/dota_so_proto_builders.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_session_hub.h"
#include "gc_common/gc_wire_envelope.h"
#include "dll/lan_ip_filter.h"
#include "dll/steam_game_coordinator.h"
#include "dll/dll.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <random>
#include <sstream>
#include <unordered_set>
#include <steammessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>

using namespace gamecoordinator::tf2;
std::string GBE_NormalizeDotaPracticeLobbyConnect(const std::string &connect)
{
    const size_t first = connect.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return std::string();

    const size_t last = connect.find_first_of(" \t\r\n", first);
    return connect.substr(first, last == std::string::npos ? std::string::npos : last - first);
}
static std::string GBE_BuildDotaPracticeLobbyConnectPair(const std::string &endpoint)
{
    return GBE_NormalizeDotaPracticeLobbyConnect(endpoint);
}
static std::string GBE_FormatDotaPracticeLobbyLoopbackConnect()
{
    return GBE_BuildDotaPracticeLobbyConnectPair(GBE_kLocalDotaPracticeLobbyLoopbackEndpoint);
}
static std::string GBE_FormatDotaPracticeLobbyConnectFromEndpoint(const char *endpoint)
{
    if (!endpoint || endpoint[0] == '\0')
        return GBE_FormatDotaPracticeLobbyLoopbackConnect();

    return GBE_BuildDotaPracticeLobbyConnectPair(endpoint);
}
std::string GBE_FormatDotaPracticeLobbyConnectFromIp(uint32 ip)
{
    if (ip == 0)
        return GBE_FormatDotaPracticeLobbyLoopbackConnect();

    const uint32 octet1 = (ip >> 24) & 0xFFu;
    const uint32 octet2 = (ip >> 16) & 0xFFu;
    const uint32 octet3 = (ip >> 8) & 0xFFu;
    const uint32 octet4 = ip & 0xFFu;

    char endpoint[32] = {};
    std::snprintf(
        endpoint,
        sizeof(endpoint),
        "%u.%u.%u.%u:27015",
        octet1,
        octet2,
        octet3,
        octet4
    );

    return GBE_FormatDotaPracticeLobbyConnectFromEndpoint(endpoint);
}
uint32 GBE_ParseDotaPracticeLobbyConnectIPv4(const std::string &connect)
{
    const std::string endpoint = GBE_NormalizeDotaPracticeLobbyConnect(connect);
    unsigned int octet1 = 0;
    unsigned int octet2 = 0;
    unsigned int octet3 = 0;
    unsigned int octet4 = 0;
    unsigned int port = 0;
    if (std::sscanf(endpoint.c_str(), "%u.%u.%u.%u:%u", &octet1, &octet2, &octet3, &octet4, &port) != 5)
        return 0;

    if (octet1 > 255u || octet2 > 255u || octet3 > 255u || octet4 > 255u || port == 0u || port > 65535u)
        return 0;

    return (octet1 << 24) | (octet2 << 16) | (octet3 << 8) | octet4;
}
std::string GBE_GetDotaPracticeLobbyFirstConnectEndpoint(const std::string &connect)
{
    return GBE_NormalizeDotaPracticeLobbyConnect(connect);
}
uint64 GBE_BuildDotaPracticeLobbyIpServerId(uint32 ip)
{
    if (ip == 0u)
        return 0ull;

    // Build an AnonGameServer-style CSteamID (Type=4) using the IP as the
    // account ID.  Real Steam servers get a similar SteamID assigned by the
    // backend during SERVERSETUP; we synthesize one locally so that Dota can
    // resolve the game server via [I:0:account_id] Steam networking address.
    CSteamID server_id(ip, k_unSteamUserDefaultInstance, k_EUniversePublic, k_EAccountTypeAnonGameServer);
    return server_id.ConvertToUint64();
}
bool GBE_ReadVarUint64(const uint8 *data, size_t size, size_t &offset, uint64 &value, size_t *raw_begin, size_t *raw_end)
{
    if (!data || offset >= size)
        return false;

    const size_t begin = offset;
    value = 0;
    int shift = 0;

    while (offset < size && shift <= 63) {
        const uint8 byte = data[offset++];
        if (shift == 63 && byte > 1u)
            return false;
        value |= static_cast<uint64>(byte & 0x7Fu) << shift;

        if ((byte & 0x80u) == 0) {
            if (raw_begin)
                *raw_begin = begin;
            if (raw_end)
                *raw_end = offset;
            return true;
        }

        shift += 7;
    }

    return false;
}
bool GBE_ReadNextProtoField(
    const uint8 *data,
    size_t size,
    size_t &offset,
    uint32 &field_number,
    uint32 &wire_type,
    size_t &field_offset,
    size_t &value_offset,
    size_t &value_size,
    size_t &field_end)
{
    if (!data || offset >= size)
        return false;

    field_offset = offset;

    uint64 key = 0;
    if (!GBE_ReadVarUint64(data, size, offset, key))
        return false;

    field_number = static_cast<uint32>(key >> 3);
    if (field_number == 0u)
        return false;
    wire_type = static_cast<uint32>(key & 0x7u);
    value_offset = offset;
    value_size = 0;

    switch (wire_type) {
        case 0: {
            size_t raw_begin = offset;
            size_t raw_end = offset;
            uint64 ignored = 0;
            if (!GBE_ReadVarUint64(data, size, offset, ignored, &raw_begin, &raw_end))
                return false;
            value_offset = raw_begin;
            value_size = raw_end - raw_begin;
            break;
        }
        case 1:
            if (size - offset < 8u)
                return false;
            value_size = 8u;
            offset += 8u;
            break;
        case 2: {
            uint64 length = 0;
            if (!GBE_ReadVarUint64(data, size, offset, length))
                return false;
            if (length > size - offset)
                return false;
            value_offset = offset;
            value_size = static_cast<size_t>(length);
            offset += static_cast<size_t>(length);
            break;
        }
        case 5:
            if (size - offset < 4u)
                return false;
            value_size = 4u;
            offset += 4u;
            break;
        default:
            return false;
    }

    field_end = offset;
    return true;
}
GBE_ProtoFieldView GBE_FindProtoField(const uint8 *data, size_t size, uint32 wanted_field)
{
    if (!data || wanted_field == 0u)
        return {};

    size_t offset = 0;
    while (offset < size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                data,
                size,
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return {};

        if (field_number == wanted_field) {
            GBE_ProtoFieldView view{};
            view.found = true;
            view.field_number = field_number;
            view.wire_type = wire_type;
            view.value_offset = value_offset;
            view.value_size = value_size;
            return view;
        }
    }

    return {};
}
void GBE_AppendVarUint64(std::string &buffer, uint64 value)
{
    gbe::gc::AppendVarUint64(buffer, value);
}
void GBE_AppendLittleEndian32(std::string &buffer, uint32 value)
{
    gbe::gc::AppendFixed32LE(buffer, value);
}
void GBE_AppendLittleEndian64(std::string &buffer, uint64 value)
{
    gbe::gc::AppendFixed64LE(buffer, value);
}
void GBE_AppendProtoVarIntField(std::string &buffer, uint32 field_number, uint64 value)
{
    gbe::gc::AppendProtoVarInt(buffer, field_number, value);
}
void GBE_AppendProtoFixed64Field(std::string &buffer, uint32 field_number, uint64 value)
{
    gbe::gc::AppendProtoFixed64(buffer, field_number, value);
}
void GBE_AppendProtoBytesField(std::string &buffer, uint32 field_number, const std::string &value)
{
    gbe::gc::AppendProtoString(buffer, field_number, value);
}
void GBE_AppendProtoFixed32Field(std::string &buffer, uint32 field_number, uint32 value)
{
    gbe::gc::AppendVarUint64(buffer, (static_cast<uint64>(field_number) << 3) | 5u);
    gbe::gc::AppendFixed32LE(buffer, value);
}
bool GBE_RewriteProtoVarIntFields(
    const std::string &input,
    const std::vector<uint32> &field_numbers,
    uint64 value,
    std::string &output,
    bool *rewrote)
{
    output.clear();
    if (rewrote)
        *rewrote = false;

    size_t offset = 0;
    while (offset < input.size()) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(input.data()),
                input.size(),
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return false;

        if (wire_type == 0u && std::find(field_numbers.begin(), field_numbers.end(), field_number) != field_numbers.end()) {
            GBE_AppendProtoVarIntField(output, field_number, value);
            if (rewrote)
                *rewrote = true;
            continue;
        }

        output.append(input.data() + field_offset, field_end - field_offset);
    }

    return true;
}
std::vector<uint8> GBE_VectorFromBytes(const uint8 *data, size_t size)
{
    return std::vector<uint8>(data, data + size);
}
static size_t GBE_CountBytePatternMatches(const std::string &buffer, const std::vector<uint8> &needle)
{
    if (needle.empty() || needle.size() > buffer.size())
        return 0;

    size_t matches = 0;
    for (size_t offset = 0; offset <= buffer.size() - needle.size(); ++offset) {
        bool matched = true;
        for (size_t i = 0; i < needle.size(); ++i) {
            if (static_cast<uint8>(buffer[offset + i]) != needle[i]) {
                matched = false;
                break;
            }
        }

        if (!matched)
            continue;

        ++matches;
        offset += needle.size() - 1;
    }

    return matches;
}
std::string GBE_FormatHexPrefix(const uint8 *data, size_t size, size_t max_bytes)
{
    if (!data || size == 0 || max_bytes == 0)
        return std::string();

    const size_t bytes_to_dump = std::min(size, max_bytes);
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (size_t i = 0; i < bytes_to_dump; ++i) {
        if (i != 0)
            stream << ' ';
        stream << std::setw(2) << static_cast<unsigned int>(data[i]);
    }
    if (size > bytes_to_dump)
        stream << " ...";
    return stream.str();
}
// Raw binary template patch helper. Replacement must keep the exact same byte length.
bool GBE_FindAndOverwriteBytes(std::string &buffer, const std::vector<uint8> &needle, const std::vector<uint8> &replacement)
{
    if (needle.empty() || needle.size() != replacement.size() || needle.size() > buffer.size())
        return false;

    bool replaced = false;
    for (size_t offset = 0; offset <= buffer.size() - needle.size(); ++offset) {
        bool matched = true;
        for (size_t i = 0; i < needle.size(); ++i) {
            if (static_cast<uint8>(buffer[offset + i]) != needle[i]) {
                matched = false;
                break;
            }
        }

        if (!matched)
            continue;

        for (size_t i = 0; i < replacement.size(); ++i) {
            buffer[offset + i] = static_cast<char>(replacement[i]);
        }

        offset += replacement.size() - 1;
        replaced = true;
    }

    return replaced;
}
bool GBE_DecodeHexString(const char *hex, std::string &decoded)
{
    return gbe::gc::DecodeHexString(hex, decoded);
}
static bool GBE_FindAndOverwriteString(std::string &buffer, const std::string &needle, const std::string &replacement)
{
    if (needle.empty() || needle.size() != replacement.size())
        return false;

    bool replaced = false;
    size_t offset = 0;
    while ((offset = buffer.find(needle, offset)) != std::string::npos) {
        buffer.replace(offset, replacement.size(), replacement);
        offset += replacement.size();
        replaced = true;
    }

    return replaced;
}
bool GBE_EncodeVarUint64WithExpectedSize(uint64 value, size_t expected_size, std::vector<uint8> &encoded)
{
    std::string encoded_raw;
    GBE_AppendVarUint64(encoded_raw, value);
    if (encoded_raw.size() != expected_size)
        return false;

    encoded.assign(encoded_raw.begin(), encoded_raw.end());
    return true;
}
static bool GBE_RewriteProtoVarintBytesRecursive(
    const std::string &input,
    const std::vector<uint8> &old_encoded,
    uint32 target_field_number,
    uint64 new_value,
    std::string &output,
    size_t &replacement_count,
    uint32 depth = 0u)
{
    output.clear();
    replacement_count = 0;
    if (depth > 16u)
        return false;

    size_t offset = 0;
    while (offset < input.size()) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(input.data()),
                input.size(),
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return false;

        if (wire_type == 0u) {
            GBE_AppendVarUint64(output, (static_cast<uint64>(field_number) << 3) | wire_type);

            const uint8 *raw_value = reinterpret_cast<const uint8 *>(input.data() + value_offset);
            if (field_number == target_field_number
                && value_size == old_encoded.size()
                && std::memcmp(raw_value, old_encoded.data(), value_size) == 0) {
                GBE_AppendVarUint64(output, new_value);
                ++replacement_count;
            } else {
                output.append(input.data() + value_offset, value_size);
            }

            continue;
        }

        if (wire_type == 2u) {
            std::string nested_input(input.data() + value_offset, value_size);
            std::string nested_output;
            size_t nested_replacement_count = 0;
            if (GBE_RewriteProtoVarintBytesRecursive(
                    nested_input,
                    old_encoded,
                    target_field_number,
                    new_value,
                    nested_output,
                    nested_replacement_count,
                    depth + 1u)
                && nested_replacement_count > 0) {
                GBE_AppendProtoBytesField(output, field_number, nested_output);
                replacement_count += nested_replacement_count;
                continue;
            }
        }

        output.append(input.data() + field_offset, field_end - field_offset);
    }

    return true;
}
static bool GBE_PatchCacheSubscribedEconItemAccountIds(
    std::string &body,
    const std::vector<uint8> &old_encoded,
    uint32 account_id,
    size_t &replacement_count)
{
    std::string rewritten_body;
    size_t patched = 0;
    size_t offset = 0;
    while (offset < body.size()) {
        uint32 fn = 0;
        uint32 wt = 0;
        size_t fo = 0, vo = 0, vs = 0, fe = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(body.data()),
                body.size(),
                offset,
                fn,
                wt,
                fo,
                vo,
                vs,
                fe)) {
            return false;
        }

        if (fn != 2u || wt != 2u) {
            rewritten_body.append(body.data() + fo, fe - fo);
            continue;
        }

        const uint8 *sub_ptr = reinterpret_cast<const uint8 *>(body.data() + vo);
        uint64 type_id = 0;
        if (!GBE_ExtractProtoFieldUint64(sub_ptr, vs, GBE_FindProtoField(sub_ptr, vs, 1u), type_id) || type_id != 1u) {
            rewritten_body.append(body.data() + fo, fe - fo);
            continue;
        }

        std::string rewritten_sub;
        size_t sub_off = 0;
        size_t sub_patched = 0;
        while (sub_off < vs) {
            uint32 sfn = 0, swt = 0;
            size_t sfo = 0, svo = 0, svs = 0, sfe = 0;
            if (!GBE_ReadNextProtoField(sub_ptr, vs, sub_off, sfn, swt, sfo, svo, svs, sfe))
                return false;

            if (sfn == 2u && swt == 2u) {
                std::string item_bytes(reinterpret_cast<const char *>(sub_ptr + svo), svs);
                std::string rewritten_item;
                size_t item_replacements = 0;
                // CSOEconItem stores account_id on field 2 (uint32 varint).
                if (GBE_RewriteProtoVarintBytesRecursive(
                        item_bytes,
                        old_encoded,
                        2u,
                        account_id,
                        rewritten_item,
                        item_replacements,
                        16u) &&
                    item_replacements > 0) {
                    GBE_AppendProtoBytesField(rewritten_sub, 2u, rewritten_item);
                    sub_patched += item_replacements;
                    continue;
                }
            }

            rewritten_sub.append(reinterpret_cast<const char *>(sub_ptr + sfo), sfe - sfo);
        }

        if (sub_patched > 0) {
            GBE_AppendProtoBytesField(rewritten_body, 2u, rewritten_sub);
            patched += sub_patched;
        } else {
            rewritten_body.append(body.data() + fo, fe - fo);
        }
    }

    if (patched > 0) {
        body.swap(rewritten_body);
        replacement_count += patched;
    }
    return true;
}
static bool GBE_RewriteAccountIdVarintInDirectProtoBody(
    std::string &message,
    uint32 account_id,
    uint32 response_emsg,
    size_t &replacement_count)
{
    replacement_count = 0;

    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));

    if (hdr.m_cubProtoBufExtHdr > message.size() - sizeof(hdr))
        return false;
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;

    const std::vector<uint8> old_encoded =
        GBE_VectorFromBytes(GBE_kOldDotaAccountIdVarint.data(), GBE_kOldDotaAccountIdVarint.size());
    const std::string body = message.substr(body_offset);
    std::string rewritten_body;
    if (!GBE_RewriteProtoVarintBytesRecursive(
            body,
            old_encoded,
            1u,
            account_id,
            rewritten_body,
            replacement_count))
        return false;

    const uint32 masked_hdr_emsg = GBE_GC_MaskedEMsg(hdr.m_EMsgFlagged);
    if (response_emsg == GBE_kDotaCacheSubscribed || masked_hdr_emsg == GBE_kDotaCacheSubscribed) {
        (void)GBE_PatchCacheSubscribedEconItemAccountIds(rewritten_body, old_encoded, account_id, replacement_count);
    }

    if (replacement_count == 0)
        return true;

    message.resize(body_offset);
    message.append(rewritten_body);
    return true;
}
static bool GBE_TryPatchDotaAccountIdVarint(
    std::string &message,
    uint32 account_id,
    const char *log_scope,
    uint32 request_emsg,
    uint32 response_emsg,
    size_t body_size,
    const char *context_note)
{
    std::string encoded_account_raw;
    GBE_AppendVarUint64(encoded_account_raw, account_id);

    size_t direct_body_replacements = 0;
    if (GBE_RewriteAccountIdVarintInDirectProtoBody(message, account_id, response_emsg, direct_body_replacements) &&
        direct_body_replacements > 0) {
        GBE_GC_DebugLog(
            log_scope,
            "rewrote semantic account_id varint req=%u resp=%u body_size=%zu note=%s account_id=%u encoded_size=%zu donor_size=%zu replacements=%zu scope=direct_body",
            request_emsg,
            response_emsg,
            body_size,
            context_note ? context_note : "",
            account_id,
            encoded_account_raw.size(),
            GBE_kOldDotaAccountIdVarint.size(),
            direct_body_replacements
        );
        return true;
    }

    GBE_GC_DebugLog(
        log_scope,
        "no semantic account_id varint replacements req=%u resp=%u body_size=%zu note=%s account_id=%u encoded_size=%zu donor_size=%zu",
        request_emsg,
        response_emsg,
        body_size,
        context_note ? context_note : "",
        account_id,
        encoded_account_raw.size(),
        GBE_kOldDotaAccountIdVarint.size()
    );
    return true;
}
static bool GBE_TryPatchDotaAccountIdFixed32(std::string &message, uint32 account_id, const char *log_scope)
{
    std::string encoded_account_raw;
    GBE_AppendLittleEndian32(encoded_account_raw, account_id);

    const std::vector<uint8> old_account_id_fixed32 = GBE_VectorFromBytes(GBE_kOldDotaAccountIdFixed32.data(), GBE_kOldDotaAccountIdFixed32.size());
    const size_t match_count = GBE_CountBytePatternMatches(message, old_account_id_fixed32);
    if (match_count == 0)
        return true;

    if (!GBE_FindAndOverwriteBytes(
            message,
            old_account_id_fixed32,
            GBE_VectorFromBytes(reinterpret_cast<const uint8 *>(encoded_account_raw.data()), encoded_account_raw.size()))) {
        GBE_GC_DebugLog(log_scope, "failed replacing account_id fixed32 bytes account_id=%u matches=%zu", account_id, match_count);
        return false;
    }

    return true;
}
bool GBE_ExtractProtoFieldUint64(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, uint64 &value)
{
    if (!data || !view.found || view.value_offset > size || view.value_size > size - view.value_offset)
        return false;

    if (view.wire_type == 0u) {
        size_t offset = view.value_offset;
        return GBE_ReadVarUint64(data, size, offset, value);
    }

    if (view.wire_type == 1u && view.value_size == 8u) {
        std::memcpy(&value, data + view.value_offset, sizeof(value));
        return true;
    }

    return false;
}
bool GBE_ExtractProtoFieldUint32(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, uint32 &value)
{
    uint64 wide_value = 0;
    if (!data || !view.found || view.value_offset > size || view.value_size > size - view.value_offset)
        return false;

    if (view.wire_type == 0u) {
        if (!GBE_ExtractProtoFieldUint64(data, size, view, wide_value))
            return false;
        value = static_cast<uint32>(wide_value > 0xFFFFFFFFull ? 0xFFFFFFFFu : wide_value);
        return true;
    }

    if (view.wire_type == 5u && view.value_size == 4u) {
        std::memcpy(&value, data + view.value_offset, sizeof(value));
        return true;
    }

    return false;
}
std::string GBE_FormatIPv4(uint32 value)
{
    std::ostringstream stream;
    stream
        << ((value >> 24) & 0xFFu)
        << '.'
        << ((value >> 16) & 0xFFu)
        << '.'
        << ((value >> 8) & 0xFFu)
        << '.'
        << (value & 0xFFu);
    return stream.str();
}

bool GBE_IsPoisonDotaConnectIPv4(uint32 host_order_ip) noexcept
{
    return ::gbe::net::IsPoisonConnectIPv4(host_order_ip);
}
bool GBE_ExtractProtoFieldBytes(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, std::string &value)
{
    if (!data || !view.found || view.wire_type != 2u || view.value_offset > size || view.value_size > size - view.value_offset)
        return false;

    value.assign(reinterpret_cast<const char *>(data + view.value_offset), view.value_size);
    return true;
}
bool GBE_ExtractProtoPackedUint32Field(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, std::vector<uint32> &values)
{
    values.clear();
    if (!data || !view.found || view.wire_type != 2u || view.value_offset > size || view.value_size > size - view.value_offset)
        return false;

    size_t offset = view.value_offset;
    const size_t end = view.value_offset + view.value_size;
    while (offset < end) {
        uint64 value = 0;
        if (!GBE_ReadVarUint64(data, end, offset, value))
            return false;
        values.push_back(static_cast<uint32>(value > 0xFFFFFFFFull ? 0xFFFFFFFFu : value));
    }

    return true;
}
static std::string GBE_FormatDotaStaticLobbyMemberSummary(const std::string &input)
{
    const uint8 *data = reinterpret_cast<const uint8 *>(input.data());
    const size_t size = input.size();

    std::string name;
    uint64 party_id = 0;

    const bool has_name = GBE_ExtractProtoFieldBytes(data, size, GBE_FindProtoField(data, size, 1u), name);
    const bool has_party_id = GBE_ExtractProtoFieldUint64(data, size, GBE_FindProtoField(data, size, 2u), party_id);

    char buffer[320];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "name=%s party_id=%llu flags[name=%u party_id=%u]",
        has_name ? name.c_str() : "",
        static_cast<unsigned long long>(party_id),
        has_name ? 1u : 0u,
        has_party_id ? 1u : 0u);
    return std::string(buffer);
}
static std::string GBE_FormatDotaServerStaticLobbyMemberSummary(const std::string &input)
{
    const uint8 *data = reinterpret_cast<const uint8 *>(input.data());
    const size_t size = input.size();

    uint64 steam_id = 0;
    uint32 rank_tier = 0;
    uint32 coach_rating = 0;
    uint32 favorite_team_packed_lo = 0;

    const bool has_steam_id = GBE_ExtractProtoFieldUint64(data, size, GBE_FindProtoField(data, size, 1u), steam_id);
    const bool has_rank_tier = GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 3u), rank_tier);
    const bool has_coach_rating = GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 7u), coach_rating);
    const bool has_favorite_team_packed = GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 12u), favorite_team_packed_lo);

    char buffer[256];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "steam_id=%llu rank_tier=%u coach_rating=%u favorite_team_packed_lo=%u flags[steam_id=%u rank_tier=%u coach_rating=%u favorite_team_packed=%u]",
        static_cast<unsigned long long>(steam_id),
        rank_tier,
        coach_rating,
        favorite_team_packed_lo,
        has_steam_id ? 1u : 0u,
        has_rank_tier ? 1u : 0u,
        has_coach_rating ? 1u : 0u,
        has_favorite_team_packed ? 1u : 0u);
    return std::string(buffer);
}
static uint32 GBE_CountProtoRepeatedBytesField(const std::string &input, uint32 target_field)
{
    const uint8 *data = reinterpret_cast<const uint8 *>(input.data());
    const size_t size = input.size();

    uint32 count = 0;
    size_t offset = 0;
    while (offset < size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(data, size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end))
            break;

        if (field_number == target_field && wire_type == 2u)
            ++count;

        offset = field_end;
    }

    return count;
}
bool GBE_PatchDotaTemplateIdentifiers(
    std::string &message,
    uint32 account_id,
    uint64 steam_id,
    bool replace_account,
    bool replace_steam_id,
    uint32 request_emsg,
    uint32 response_emsg,
    size_t body_size,
    const char *context_note)
{
    if (replace_account) {
        if (!GBE_TryPatchDotaAccountIdVarint(message, account_id, "GC_DOTA_PATCH", request_emsg, response_emsg, body_size, context_note))
            return false;
        if (!GBE_TryPatchDotaAccountIdFixed32(message, account_id, "GC_DOTA_PATCH"))
            return false;
    }

    if (replace_steam_id) {
        std::vector<uint8> encoded_steam_id;
        if (!GBE_EncodeVarUint64WithExpectedSize(steam_id, GBE_kOldDotaSteamIdVarint.size(), encoded_steam_id)) {
            GBE_GC_DebugLog(
                "GC_DOTA_PATCH",
                "steam_id template rewrite skipped due to size mismatch req=%u resp=%u note=%s steam_id=%llu encoded_expected=%zu",
                request_emsg,
                response_emsg,
                context_note ? context_note : "",
                static_cast<unsigned long long>(steam_id),
                GBE_kOldDotaSteamIdVarint.size());
            return false;
        }

        const std::vector<uint8> old_steam_id_varint = GBE_VectorFromBytes(GBE_kOldDotaSteamIdVarint.data(), GBE_kOldDotaSteamIdVarint.size());
        const size_t steam_id_match_count = GBE_CountBytePatternMatches(message, old_steam_id_varint);
        if (steam_id_match_count != 0 && !GBE_FindAndOverwriteBytes(message, old_steam_id_varint, encoded_steam_id))
            return false;

        if (steam_id_match_count == 0) {
            GBE_GC_DebugLog(
                "GC_DOTA_PATCH",
                "steam_id template rewrite skipped; donor does not expose expected varint req=%u resp=%u note=%s steam_id=%llu expected_size=%zu",
                request_emsg,
                response_emsg,
                context_note ? context_note : "",
                static_cast<unsigned long long>(steam_id),
                GBE_kOldDotaSteamIdVarint.size());
        }
    }

    return true;
}
bool GBE_PatchDotaLobbyTemplateIdentifiers(std::string &message, uint32 account_id, uint64 steam_id, uint64 lobby_id)
{
    (void)account_id;
    std::vector<uint8> encoded_lobby_id;
    if (!GBE_EncodeVarUint64WithExpectedSize(lobby_id, GBE_kOldDotaLobbyIdVarint.size(), encoded_lobby_id))
        return false;
    const std::vector<uint8> old_lobby_id = GBE_VectorFromBytes(GBE_kOldDotaLobbyIdVarint.data(), GBE_kOldDotaLobbyIdVarint.size());
    const size_t lobby_id_match_count = GBE_CountBytePatternMatches(message, old_lobby_id);
    if (!GBE_FindAndOverwriteBytes(message, GBE_VectorFromBytes(GBE_kOldDotaLobbyIdVarint.data(), GBE_kOldDotaLobbyIdVarint.size()), encoded_lobby_id)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed replacing lobby_id bytes lobby_id=%llu", static_cast<unsigned long long>(lobby_id));
        return false;
    }

    std::string steam_id_fixed64_raw;
    GBE_AppendLittleEndian64(steam_id_fixed64_raw, steam_id);
    const std::vector<uint8> old_steam_id_fixed64 = GBE_VectorFromBytes(GBE_kOldDotaSteamIdFixed64.data(), GBE_kOldDotaSteamIdFixed64.size());
    const size_t steam_id_fixed64_match_count = GBE_CountBytePatternMatches(message, old_steam_id_fixed64);
    if (!GBE_FindAndOverwriteBytes(message, GBE_VectorFromBytes(GBE_kOldDotaSteamIdFixed64.data(), GBE_kOldDotaSteamIdFixed64.size()), GBE_VectorFromBytes(reinterpret_cast<const uint8 *>(steam_id_fixed64_raw.data()), steam_id_fixed64_raw.size()))) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed replacing steam_id fixed64 bytes steam_id=%llu", static_cast<unsigned long long>(steam_id));
        return false;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Patched template LobbyID matches=%zu SteamIDFixed64 matches=%zu body_prefix=%s",
        lobby_id_match_count,
        steam_id_fixed64_match_count,
        GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(message.data()), message.size(), 32).c_str()
    );
    return true;
}
static bool GBE_PatchDotaLobbyTemplateIdentifiersIfPresent(std::string &message, uint64 steam_id, uint64 lobby_id)
{
    std::vector<uint8> encoded_lobby_id;
    if (!GBE_EncodeVarUint64WithExpectedSize(lobby_id, GBE_kOldDotaLobbyIdVarint.size(), encoded_lobby_id))
        return false;

    const std::vector<uint8> old_lobby_id = GBE_VectorFromBytes(GBE_kOldDotaLobbyIdVarint.data(), GBE_kOldDotaLobbyIdVarint.size());
    const size_t lobby_id_match_count = GBE_CountBytePatternMatches(message, old_lobby_id);
    if (lobby_id_match_count != 0 && !GBE_FindAndOverwriteBytes(message, old_lobby_id, encoded_lobby_id)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed replacing optional lobby_id bytes lobby_id=%llu", static_cast<unsigned long long>(lobby_id));
        return false;
    }

    std::string steam_id_fixed64_raw;
    GBE_AppendLittleEndian64(steam_id_fixed64_raw, steam_id);
    const std::vector<uint8> old_steam_id_fixed64 = GBE_VectorFromBytes(GBE_kOldDotaSteamIdFixed64.data(), GBE_kOldDotaSteamIdFixed64.size());
    const size_t steam_id_fixed64_match_count = GBE_CountBytePatternMatches(message, old_steam_id_fixed64);
    if (steam_id_fixed64_match_count != 0 && !GBE_FindAndOverwriteBytes(
            message,
            old_steam_id_fixed64,
            GBE_VectorFromBytes(reinterpret_cast<const uint8 *>(steam_id_fixed64_raw.data()), steam_id_fixed64_raw.size()))) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Failed replacing optional steam_id fixed64 bytes steam_id=%llu", static_cast<unsigned long long>(steam_id));
        return false;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Patched optional template identifiers LobbyID matches=%zu SteamIDFixed64 matches=%zu body_prefix=%s",
        lobby_id_match_count,
        steam_id_fixed64_match_count,
        GBE_FormatHexPrefix(reinterpret_cast<const uint8 *>(message.data()), message.size(), 32).c_str()
    );
    return true;
}
static bool GBE_ForceDotaLobbyCacheOwnerSOID(std::string &message, uint64 lobby_id)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (hdr.m_cubProtoBufExtHdr > message.size() - sizeof(hdr))
        return false;
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;

    CMsgSOCacheSubscribed protomsg;
    if (!protomsg.ParseFromArray(message.data() + body_offset, static_cast<int>(message.size() - body_offset)))
        return false;

    protomsg.clear_owner();
    CMsgSOIDOwner *owner_soid = protomsg.mutable_owner_soid();
    owner_soid->set_type(3u);
    owner_soid->set_id(lobby_id);

    std::string updated = message.substr(0, body_offset);
    if (!protomsg.AppendToString(&updated))
        return false;
    message.swap(updated);
    return true;
}
static bool GBE_ForceDotaLobbyUpdateOwnerSOID(std::string &message, uint64 lobby_id)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (hdr.m_cubProtoBufExtHdr > message.size() - sizeof(hdr))
        return false;
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;

    CMsgSOMultipleObjects protomsg;
    if (!protomsg.ParseFromArray(message.data() + body_offset, static_cast<int>(message.size() - body_offset)))
        return false;

    protomsg.clear_owner();
    CMsgSOIDOwner *owner_soid = protomsg.mutable_owner_soid();
    owner_soid->set_type(3u);
    owner_soid->set_id(lobby_id);

    std::string updated = message.substr(0, body_offset);
    if (!protomsg.AppendToString(&updated))
        return false;
    message.swap(updated);
    return true;
}
void GBE_LogDotaSOCacheSubscribedSummary(const char *tag, const char *label, const std::string &message)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (hdr.m_cubProtoBufExtHdr > message.size() - sizeof(hdr))
        return;
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;

    CMsgSOCacheSubscribed protomsg;
    if (!protomsg.ParseFromArray(message.data() + body_offset, static_cast<int>(message.size() - body_offset)))
        return;

    GBE_GC_DebugLog(
        tag,
        "%s owner_type=%u owner_id=%llu objects=%d version_present=%u version=%llu service_id_present=%u service_id=%u service_list_count=%d sync_version_present=%u sync_version=%llu",
        label ? label : "dota_cache_subscribed_summary",
        protomsg.has_owner_soid() ? protomsg.owner_soid().type() : 0u,
        static_cast<unsigned long long>(protomsg.has_owner_soid() ? protomsg.owner_soid().id() : 0ull),
        protomsg.objects_size(),
        protomsg.has_version() ? 1u : 0u,
        static_cast<unsigned long long>(protomsg.has_version() ? protomsg.version() : 0ull),
        protomsg.has_service_id() ? 1u : 0u,
        protomsg.has_service_id() ? protomsg.service_id() : 0u,
        protomsg.service_list_size(),
        protomsg.has_sync_version() ? 1u : 0u,
        static_cast<unsigned long long>(protomsg.has_sync_version() ? protomsg.sync_version() : 0ull)
    );

    for (int object_index = 0; object_index < protomsg.objects_size(); ++object_index) {
        const auto &object = protomsg.objects(object_index);
        GBE_GC_DebugLog(
            tag,
            "%s object[%d] type=%d object_data_count=%d",
            label ? label : "dota_cache_subscribed_summary",
            object_index,
            object.type_id(),
            object.object_data_size()
        );

        for (int data_index = 0; data_index < object.object_data_size(); ++data_index) {
            const std::string &object_data = object.object_data(data_index);
            GBE_GC_DebugLog(
                tag,
                "%s object[%d] data[%d] size=%zu",
                label ? label : "dota_cache_subscribed_summary",
                object_index,
                data_index,
                object_data.size()
            );

            if (object.type_id() == 2004) {
                const uint8 *object_bytes = reinterpret_cast<const uint8 *>(object_data.data());
                const size_t object_size = object_data.size();
                uint64 lobby_id = 0;
                uint32 lobby_state = 0;
                std::string connect;
                uint64 server_id = 0;
                uint32 game_state = 0;
                uint64 match_id = 0;
                uint32 game_start_time = 0;
                const uint32 team_details_count = GBE_CountProtoRepeatedBytesField(object_data, 17u);
                const bool has_connect = GBE_ExtractProtoFieldBytes(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 5u), connect);
                GBE_ExtractProtoFieldUint64(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 1u), lobby_id);
                GBE_ExtractProtoFieldUint32(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 4u), lobby_state);
                GBE_ExtractProtoFieldUint64(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 6u), server_id);
                GBE_ExtractProtoFieldUint32(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 22u), game_state);
                GBE_ExtractProtoFieldUint64(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 30u), match_id);
                GBE_ExtractProtoFieldUint32(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 87u), game_start_time);
                GBE_GC_DebugLog(
                    tag,
                    "%s object[%d] data[%d] type=2004 lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu game_start_time=%u connect=%s team_details=%u",
                    label ? label : "dota_cache_subscribed_summary",
                    object_index,
                    data_index,
                    static_cast<unsigned long long>(lobby_id),
                    lobby_state,
                    game_state,
                    static_cast<unsigned long long>(match_id),
                    static_cast<unsigned long long>(server_id),
                    game_start_time,
                    has_connect ? connect.c_str() : "",
                    team_details_count
                );
                continue;
            }

            if (object.type_id() == 2014) {
                const uint8 *object_bytes = reinterpret_cast<const uint8 *>(object_data.data());
                const size_t object_size = object_data.size();
                const uint32 member_count = GBE_CountProtoRepeatedBytesField(object_data, 1u);
                GBE_GC_DebugLog(
                    tag,
                    "%s object[%d] data[%d] type=2014 member_count=%u",
                    label ? label : "dota_cache_subscribed_summary",
                    object_index,
                    data_index,
                    member_count
                );
                size_t offset = 0;
                uint32 logged_idx = 0;
                while (offset < object_size && logged_idx < 10u) {
                    uint32 field_number = 0;
                    uint32 wire_type = 0;
                    size_t field_offset = 0;
                    size_t value_offset = 0;
                    size_t value_size = 0;
                    size_t field_end = 0;
                    if (!GBE_ReadNextProtoField(object_bytes, object_size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end))
                        break;
                    if (field_number == 1u && wire_type == 2u) {
                        const std::string member_raw(object_data.data() + value_offset, value_size);
                        GBE_GC_DebugLog(
                            tag,
                            "%s object[%d] data[%d] type=2014 member[%u]{%s}",
                            label ? label : "dota_cache_subscribed_summary",
                            object_index,
                            data_index,
                            logged_idx,
                            GBE_FormatDotaStaticLobbyMemberSummary(member_raw).c_str()
                        );
                        ++logged_idx;
                    }
                    offset = field_end;
                }
                continue;
            }

            if (object.type_id() == 2016) {
                const uint8 *object_bytes = reinterpret_cast<const uint8 *>(object_data.data());
                const size_t object_size = object_data.size();
                uint32 member_count = 0;
                std::string first_member;
                size_t offset = 0;
                while (offset < object_size) {
                    uint32 field_number = 0;
                    uint32 wire_type = 0;
                    size_t field_offset = 0;
                    size_t value_offset = 0;
                    size_t value_size = 0;
                    size_t field_end = 0;
                    if (!GBE_ReadNextProtoField(object_bytes, object_size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end))
                        break;
                    if (field_number == 1u && wire_type == 2u) {
                        ++member_count;
                        if (first_member.empty())
                            first_member.assign(object_data.data() + value_offset, value_size);
                    }
                    offset = field_end;
                }

                GBE_GC_DebugLog(
                    tag,
                    "%s object[%d] data[%d] type=2016 member_count=%u",
                    label ? label : "dota_cache_subscribed_summary",
                    object_index,
                    data_index,
                    member_count
                );
                if (!first_member.empty()) {
                    GBE_GC_DebugLog(
                        tag,
                        "%s object[%d] data[%d] type=2016 member[0]{%s}",
                        label ? label : "dota_cache_subscribed_summary",
                        object_index,
                        data_index,
                        GBE_FormatDotaServerStaticLobbyMemberSummary(first_member).c_str()
                    );
                }
            }
        }
    }
}
uint32 GBE_GetDotaPracticeLobbyStartupAccountIdForState(uint32 account_id, uint32 lobby_state, uint32 lobby_game_state)
{
    if (account_id == 0)
        return 0;

    if (lobby_state == 1u && lobby_game_state == 0u)
        return account_id;

    if (lobby_state == 2u && lobby_game_state == 0u)
        return account_id;

    return 0;
}
bool GBE_PatchDotaPracticeLobbyCacheSubscribedTemplateState(
    std::string &message,
    const gbe::dota::DotaLobbyState &lobby,
    const std::string &player_name,
    bool rewrite_runtime_fields,
    bool rewrite_2015,
    uint32 extra_startup_account_id)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (hdr.m_cubProtoBufExtHdr > message.size() - sizeof(hdr))
        return false;
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;

    const std::string body = message.substr(body_offset);
    std::string rewritten_body;
    const uint32 scratch_startup_account_id = rewrite_2015 ? extra_startup_account_id : 0u;

    std::string object_2015;
    std::string object_2016;
    std::string object_2004;
    std::string object_2014;
    GBE_BuildDotaPracticeLobbySOObjectData(
        lobby,
        player_name,
        scratch_startup_account_id,
        object_2015,
        object_2016,
        object_2004,
        object_2014);

    size_t offset = 0;
    while (offset < body.size()) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(body.data()),
                body.size(),
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return false;

        if (field_number != 2u || wire_type != 2u) {
            rewritten_body.append(body.data() + field_offset, field_end - field_offset);
            continue;
        }

        const std::string subscribed = body.substr(value_offset, value_size);
        uint64 type_id = 0;
        if (!GBE_ExtractProtoFieldUint64(
                reinterpret_cast<const uint8 *>(subscribed.data()),
                subscribed.size(),
                GBE_FindProtoField(reinterpret_cast<const uint8 *>(subscribed.data()), subscribed.size(), 1u),
                type_id)) {
            rewritten_body.append(body.data() + field_offset, field_end - field_offset);
            continue;
        }

        const bool should_rewrite_type = rewrite_runtime_fields
            ? (type_id == 2004u || type_id == 2014u || type_id == 2015u || type_id == 2016u)
            : (type_id == 2004u || type_id == 2014u);
        if (!should_rewrite_type) {
            rewritten_body.append(body.data() + field_offset, field_end - field_offset);
            continue;
        }

        std::string rewritten_subscribed;
        size_t subscribed_offset = 0;
        while (subscribed_offset < subscribed.size()) {
            uint32 subscribed_field = 0;
            uint32 subscribed_wire = 0;
            size_t subscribed_field_offset = 0;
            size_t subscribed_value_offset = 0;
            size_t subscribed_value_size = 0;
            size_t subscribed_field_end = 0;
            if (!GBE_ReadNextProtoField(
                    reinterpret_cast<const uint8 *>(subscribed.data()),
                    subscribed.size(),
                    subscribed_offset,
                    subscribed_field,
                    subscribed_wire,
                    subscribed_field_offset,
                    subscribed_value_offset,
                    subscribed_value_size,
                    subscribed_field_end))
                return false;

            if (subscribed_field == 2u && subscribed_wire == 2u) {
                std::string rewritten_object;
                switch (type_id) {
                case 2004u:
                    rewritten_object = object_2004;
                    break;
                case 2014u:
                    rewritten_object = object_2014;
                    break;
                case 2015u:
                    rewritten_object = object_2015;
                    break;
                case 2016u:
                    rewritten_object = object_2016;
                    break;
                default:
                    rewritten_object.assign(subscribed.data() + subscribed_value_offset, subscribed_value_size);
                    break;
                }
                GBE_AppendProtoBytesField(rewritten_subscribed, 2u, rewritten_object);
                continue;
            }

            rewritten_subscribed.append(subscribed.data() + subscribed_field_offset, subscribed_field_end - subscribed_field_offset);
        }

        GBE_AppendProtoBytesField(rewritten_body, 2u, rewritten_subscribed);
    }

    message.resize(body_offset);
    message.append(rewritten_body);
    return true;
}
static bool GBE_ExtractWrappedClientFromGCPayload(
    const std::string &wrapped_message,
    uint32 expected_inner_emsg,
    std::string &inner_payload)
{
    return gbe::gc::ExtractWrappedClientFromGcPayload(wrapped_message, expected_inner_emsg, inner_payload);
}
static bool GBE_PatchDotaPracticeLobbyLaunchTemplate(
    std::string &message,
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
    bool patch_server_id,
    bool patch_game_start_time,
    bool patch_connect,
    const char *stage_note)
{
    if (!GBE_TryPatchDotaAccountIdVarint(message, account_id, "GC_DOTA_PATCH", GBE_kDotaPracticeLobbyLaunch, GBE_kDotaPracticeLobbyDetailsUpdate, 0, stage_note)) {
        GBE_GC_DebugLog("GC_DOTA_LOBBY", "[LOBBY] Launch account_id varint patch failed stage=%s", stage_note ? stage_note : "");
        return false;
    }

    std::string steam_id_fixed64_raw;
    GBE_AppendLittleEndian64(steam_id_fixed64_raw, steam_id);
    if (!GBE_FindAndOverwriteBytes(
            message,
            GBE_VectorFromBytes(GBE_kOldDotaSteamIdFixed64.data(), GBE_kOldDotaSteamIdFixed64.size()),
            GBE_VectorFromBytes(reinterpret_cast<const uint8 *>(steam_id_fixed64_raw.data()), steam_id_fixed64_raw.size()))) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Launch steam_id fixed64 patch skipped stage=%s steam_id=%llu; donor does not expose expected template bytes",
            stage_note ? stage_note : "",
            static_cast<unsigned long long>(steam_id)
        );
    }

    if (!GBE_TryPatchDotaAccountIdFixed32(message, account_id, "GC_DOTA_PATCH")) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Launch account_id fixed32 patch skipped stage=%s account_id=%u; donor does not expose expected template bytes",
            stage_note ? stage_note : "",
            account_id
        );
    }

    std::vector<uint8> encoded_lobby_id;
    if (!GBE_EncodeVarUint64WithExpectedSize(lobby_id, GBE_kOldDotaPracticeLobbyLobbyIdVarint.size(), encoded_lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Launch lobby_id size mismatch skipped stage=%s lobby_id=%llu; donor varint width differs",
            stage_note ? stage_note : "",
            static_cast<unsigned long long>(lobby_id)
        );
    } else if (!GBE_FindAndOverwriteBytes(message, GBE_VectorFromBytes(GBE_kOldDotaPracticeLobbyLobbyIdVarint.data(), GBE_kOldDotaPracticeLobbyLobbyIdVarint.size()), encoded_lobby_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Launch lobby_id patch skipped stage=%s lobby_id=%llu; donor does not expose expected template bytes",
            stage_note ? stage_note : "",
            static_cast<unsigned long long>(lobby_id)
        );
    }

    std::vector<uint8> encoded_match_id;
    if (!GBE_EncodeVarUint64WithExpectedSize(match_id, GBE_kOldDotaPracticeLobbyMatchIdVarint.size(), encoded_match_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Launch match_id size mismatch skipped stage=%s match_id=%llu; donor varint width differs",
            stage_note ? stage_note : "",
            static_cast<unsigned long long>(match_id)
        );
    } else if (!GBE_FindAndOverwriteBytes(message, GBE_VectorFromBytes(GBE_kOldDotaPracticeLobbyMatchIdVarint.data(), GBE_kOldDotaPracticeLobbyMatchIdVarint.size()), encoded_match_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Launch match_id patch skipped stage=%s match_id=%llu; donor does not expose expected template bytes",
            stage_note ? stage_note : "",
            static_cast<unsigned long long>(match_id)
        );
    }

    if (patch_server_id) {
        std::string server_id_raw;
        GBE_AppendLittleEndian64(server_id_raw, server_id);
        if (!GBE_FindAndOverwriteBytes(
                message,
                GBE_VectorFromBytes(GBE_kOldDotaPracticeLobbyServerIdFixed64.data(), GBE_kOldDotaPracticeLobbyServerIdFixed64.size()),
                GBE_VectorFromBytes(reinterpret_cast<const uint8 *>(server_id_raw.data()), server_id_raw.size()))) {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Launch server_id patch skipped stage=%s server_id=%llu; donor does not expose expected template bytes",
                stage_note ? stage_note : "",
                static_cast<unsigned long long>(server_id)
            );
        }
    }

    if (patch_game_start_time) {
        std::vector<uint8> encoded_game_start_time;
        if (!GBE_EncodeVarUint64WithExpectedSize(game_start_time, GBE_kOldDotaPracticeLobbyGameStartTimeVarint.size(), encoded_game_start_time)) {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Launch game_start_time size mismatch skipped stage=%s game_start_time=%u; donor varint width differs",
                stage_note ? stage_note : "",
                game_start_time
            );
        } else if (!GBE_FindAndOverwriteBytes(
                message,
                GBE_VectorFromBytes(GBE_kOldDotaPracticeLobbyGameStartTimeVarint.data(), GBE_kOldDotaPracticeLobbyGameStartTimeVarint.size()),
                encoded_game_start_time)) {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Launch game_start_time patch skipped stage=%s game_start_time=%u; donor does not expose expected template bytes",
                stage_note ? stage_note : "",
                game_start_time
            );
        }
    }

    if (patch_connect) {
        if (connect.size() == std::strlen(GBE_kOldDotaPracticeLobbyConnect)) {
            if (!GBE_FindAndOverwriteString(message, GBE_kOldDotaPracticeLobbyConnect, connect)) {
                GBE_GC_DebugLog(
                    "GC_DOTA_LOBBY",
                    "[LOBBY] Launch connect patch skipped stage=%s connect=%s; donor does not expose expected template string",
                    stage_note ? stage_note : "",
                    connect.c_str()
                );
            }
        } else {
            GBE_GC_DebugLog(
                "GC_DOTA_LOBBY",
                "[LOBBY] Launch connect size changed stage=%s size=%zu expected=%zu; skipping fixed-width overwrite and relying on proto rewrite",
                stage_note ? stage_note : "",
                connect.size(),
                std::strlen(GBE_kOldDotaPracticeLobbyConnect)
            );
        }
    }

    return true;
}
bool GBE_BuildDotaPracticeLobbyOfficial26ReplayPayload(
    const char *wrapped_template_hex,
    const char *stage_note,
    const gbe::dota::DotaLobbyState &lobby,
    const std::string &player_name,
    bool rewrite_2015,
    uint32 extra_startup_account_id,
    std::string &message)
{
    if (!wrapped_template_hex)
        return false;

    const uint64 owner_steam_id = lobby.owner_steam_id;
    const uint32 owner_account_id = lobby.owner_account_id != 0u
        ? lobby.owner_account_id
        : (owner_steam_id != 0ull ? CSteamID(static_cast<uint64>(owner_steam_id)).GetAccountID() : 0u);
    if (owner_steam_id == 0ull || owner_account_id == 0u || lobby.lobby_id == 0ull)
        return false;

    std::string wrapped_message;
    if (!GBE_DecodeHexString(wrapped_template_hex, wrapped_message))
        return false;

    std::string inner_payload;
    if (!GBE_ExtractWrappedClientFromGCPayload(wrapped_message, GBE_kDotaPracticeLobbyDetailsUpdate, inner_payload))
        return false;

    if (!GBE_PatchDotaPracticeLobbyLaunchTemplate(
            inner_payload,
            owner_account_id,
            owner_steam_id,
            lobby.lobby_id,
            lobby.server_id,
            lobby.match_id,
            lobby.game_start_time,
            lobby.connect,
            true,
            true,
            true,
            stage_note))
        return false;

    if (!GBE_PatchDotaPracticeLobbyCacheSubscribedTemplateState(
            inner_payload,
            lobby,
            player_name,
            true,
            rewrite_2015,
            extra_startup_account_id))
        return false;

    message.swap(inner_payload);
    return GBE_ForceDotaLobbyUpdateOwnerSOID(message, lobby.lobby_id);
}
static bool GBE_BuildDotaPracticeLobbyLaunchPeripheralMessage(
    const char *template_hex,
    uint64 steam_id,
    uint64 lobby_id,
    uint64 server_id,
    bool patch_server_id,
    std::string &message)
{
    if (!GBE_DecodeHexString(template_hex, message))
        return false;

    std::string steam_id_fixed64_raw;
    GBE_AppendLittleEndian64(steam_id_fixed64_raw, steam_id);
    const std::vector<uint8> steam_id_fixed64_replacement = GBE_VectorFromBytes(reinterpret_cast<const uint8 *>(steam_id_fixed64_raw.data()), steam_id_fixed64_raw.size());
    const bool patched_steam_id =
        GBE_FindAndOverwriteBytes(
            message,
            GBE_VectorFromBytes(GBE_kOldDotaSteamIdFixed64.data(), GBE_kOldDotaSteamIdFixed64.size()),
            steam_id_fixed64_replacement) ||
        GBE_FindAndOverwriteBytes(
            message,
            GBE_VectorFromBytes(GBE_kOldDotaPersonaSteamIdFixed64.data(), GBE_kOldDotaPersonaSteamIdFixed64.size()),
            steam_id_fixed64_replacement);
    if (!patched_steam_id)
        return false;

    if (patch_server_id) {
        std::string server_id_raw;
        GBE_AppendLittleEndian64(server_id_raw, server_id);
        if (!GBE_FindAndOverwriteBytes(
                message,
                GBE_VectorFromBytes(GBE_kOldDotaPracticeLobbyServerIdFixed64.data(), GBE_kOldDotaPracticeLobbyServerIdFixed64.size()),
                GBE_VectorFromBytes(reinterpret_cast<const uint8 *>(server_id_raw.data()), server_id_raw.size())))
            return false;
    }

    const std::string new_lobby_id_text = std::to_string(lobby_id);
    const std::array<std::string, 2> old_lobby_id_texts = {
        GBE_kOldDotaPracticeLobbyLobbyIdText,
        GBE_kOldDotaPracticeLobbyLobbyIdTextAlt,
    };
    for (const std::string &old_lobby_id_text : old_lobby_id_texts) {
        if (old_lobby_id_text.size() == new_lobby_id_text.size())
            GBE_FindAndOverwriteString(message, old_lobby_id_text, new_lobby_id_text);
    }

    return true;
}
bool GBE_BuildDotaPersonaStatePeripheralMessage(
    const char *template_hex,
    uint64 steam_id,
    uint64 lobby_id,
    std::string &message)
{
    return GBE_BuildDotaPracticeLobbyLaunchPeripheralMessage(template_hex, steam_id, lobby_id, 0u, false, message);
}
bool GBE_BuildDotaZeroHeaderPayload(uint32 emsg, const std::string &body, std::string &message)
{
    return gbe::gc::BuildInnerGcProtoPayload(emsg, false, 0ull, body, message);
}
bool GBE_BuildDotaJobReplyPayload(uint32 emsg, uint64 request_job_id, const std::string &body, std::string &message)
{
    return gbe::gc::BuildInnerGcProtoPayload(emsg, true, request_job_id, body, message);
}
bool GBE_BuildDotaJobReplyOrZeroHeaderPayload(uint32 emsg, bool has_request_job, uint64 request_job_id, const std::string &body, std::string &message)
{
    return gbe::gc::BuildInnerGcProtoPayload(emsg, has_request_job, request_job_id, body, message);
}
static bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplayFromWrappedTemplate(
    const char *wrapped_template_hex,
    const char *template_note,
    bool require_lobby_identifiers,
    bool rewrite_runtime_fields,
    bool force_lobby_owner_soid,
    bool rewrite_2015,
    const gbe::dota::DotaLobbyState &lobby,
    const std::string &player_name,
    uint32 extra_startup_account_id,
    std::string &message)
{
    const uint64 owner_steam_id = lobby.owner_steam_id;
    const uint32 owner_account_id = lobby.owner_account_id != 0u
        ? lobby.owner_account_id
        : (owner_steam_id != 0ull ? CSteamID(static_cast<uint64>(owner_steam_id)).GetAccountID() : 0u);
    if (owner_steam_id == 0ull || owner_account_id == 0u || lobby.lobby_id == 0ull)
        return false;

    std::string wrapped_message;
    if (!wrapped_template_hex || !GBE_DecodeHexString(wrapped_template_hex, wrapped_message)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache template decode failed note=%s has_template=%u", template_note ? template_note : "unknown", wrapped_template_hex ? 1u : 0u);
        return false;
    }

    // Unwrap 5453 (k_EMsgClientFromGC) FIRST so GBE_PatchDotaTemplateIdentifiers parses the inner Direct 24 payload!
    if (!GBE_ExtractWrappedClientFromGCPayload(wrapped_message, GBE_kDotaCacheSubscribed, message)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache template inner extraction failed note=%s wrapped_size=%zu", template_note ? template_note : "unknown", wrapped_message.size());
        return false;
    }

    if (!GBE_PatchDotaTemplateIdentifiers(
            message,
            owner_account_id,
            owner_steam_id,
            true,
            true,
            GBE_kDotaPracticeLobbyLaunch,
            GBE_kDotaCacheSubscribed,
            0,
            template_note ? template_note : "practice lobby launch cache template")) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache template identifier patch failed note=%s", template_note ? template_note : "unknown");
        return false;
    }

    if (require_lobby_identifiers) {
        if (!GBE_PatchDotaLobbyTemplateIdentifiers(message, owner_account_id, owner_steam_id, lobby.lobby_id)) {
            GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache required lobby identifier patch failed note=%s lobby_id=%llu", template_note ? template_note : "unknown", static_cast<unsigned long long>(lobby.lobby_id));
            return false;
        }
    } else {
        if (!GBE_PatchDotaLobbyTemplateIdentifiersIfPresent(message, owner_steam_id, lobby.lobby_id)) {
            GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache optional lobby identifier patch failed note=%s lobby_id=%llu", template_note ? template_note : "unknown", static_cast<unsigned long long>(lobby.lobby_id));
            return false;
        }
    }

    if (!rewrite_runtime_fields) {
        if (!force_lobby_owner_soid)
            return true;

        return GBE_ForceDotaLobbyCacheOwnerSOID(message, lobby.lobby_id);
    }

    if (!GBE_PatchDotaPracticeLobbyCacheSubscribedTemplateState(
            message,
            lobby,
            player_name,
            rewrite_runtime_fields,
            rewrite_2015,
            extra_startup_account_id)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "launch cache runtime state patch failed note=%s lobby_id=%llu state=%u game_state=%u server_id=%llu match_id=%llu body_size=%zu",
            template_note ? template_note : "unknown",
            static_cast<unsigned long long>(lobby.lobby_id),
            lobby.state,
            lobby.game_state,
            static_cast<unsigned long long>(lobby.server_id),
            static_cast<unsigned long long>(lobby.match_id),
            message.size());
        return false;
    }

    if (!GBE_ForceDotaLobbyCacheOwnerSOID(message, lobby.lobby_id)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache owner soid patch failed note=%s lobby_id=%llu body_size=%zu", template_note ? template_note : "unknown", static_cast<unsigned long long>(lobby.lobby_id), message.size());
        return false;
    }

    return true;
}
bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplay(
    const gbe::dota::DotaLobbyState &lobby,
    const std::string &player_name,
    uint32 extra_startup_account_id,
    std::string &message)
{
    return GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplayFromWrappedTemplate(
        GBE_kDotaPracticeLobbyLaunchCacheSubscribedOfficialHex,
        "practice lobby launch official cache template",
        false,
        true,
        true,
        false,
        lobby,
        player_name,
        extra_startup_account_id,
        message);
}
