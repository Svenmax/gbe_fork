/* Dota 2 Low-Level Proto Wire Helpers, Diagnostics & Donor Capture Runtime Byte Patchers */

#include "dota2/dota_so_proto_builders.h"
#include "dota2/dota_capture_templates.h"
#include "dota2/dota_session_hub.h"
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
std::string GBE_BuildDotaPracticeLobbyConnectPair(const std::string &endpoint)
{
    return GBE_NormalizeDotaPracticeLobbyConnect(endpoint);
}
std::string GBE_FormatDotaPracticeLobbyLoopbackConnect()
{
    return GBE_BuildDotaPracticeLobbyConnectPair(GBE_kLocalDotaPracticeLobbyLoopbackEndpoint);
}
std::string GBE_FormatDotaPracticeLobbyConnectFromEndpoint(const char *endpoint)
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

    size_t begin = offset;
    value = 0;
    int shift = 0;

    while (offset < size && shift <= 63) {
        const uint8 byte = data[offset++];
        value |= static_cast<uint64>(byte & 0x7F) << shift;

        if ((byte & 0x80) == 0) {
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
GBE_ProtoFieldView GBE_FindProtoField(const uint8 *data, size_t size, uint32 wanted_field)
{
    GBE_ProtoFieldView view{};
    size_t offset = 0;

    while (offset < size) {
        uint64 key = 0;
        if (!GBE_ReadVarUint64(data, size, offset, key))
            return {};

        const uint32 field_number = static_cast<uint32>(key >> 3);
        const uint32 wire_type = static_cast<uint32>(key & 0x7);
        size_t value_offset = offset;
        size_t value_size = 0;

        switch (wire_type) {
            case 0: {
                size_t raw_begin = offset;
                size_t raw_end = offset;
                uint64 ignored = 0;
                if (!GBE_ReadVarUint64(data, size, offset, ignored, &raw_begin, &raw_end))
                    return {};
                value_size = raw_end - raw_begin;
                break;
            }
            case 1:
                if (offset + 8 > size)
                    return {};
                offset += 8;
                value_size = 8;
                break;
            case 2: {
                uint64 length = 0;
                if (!GBE_ReadVarUint64(data, size, offset, length))
                    return {};
                if (offset + length > size)
                    return {};
                value_offset = offset;
                value_size = static_cast<size_t>(length);
                offset += static_cast<size_t>(length);
                break;
            }
            case 5:
                if (offset + 4 > size)
                    return {};
                offset += 4;
                value_size = 4;
                break;
            default:
                return {};
        }

        if (field_number == wanted_field) {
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
    wire_type = static_cast<uint32>(key & 0x7);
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
            if (offset + 8 > size)
                return false;
            value_size = 8;
            offset += 8;
            break;
        case 2: {
            uint64 length = 0;
            if (!GBE_ReadVarUint64(data, size, offset, length))
                return false;
            if (offset + length > size)
                return false;
            value_offset = offset;
            value_size = static_cast<size_t>(length);
            offset += static_cast<size_t>(length);
            break;
        }
        case 5:
            if (offset + 4 > size)
                return false;
            value_size = 4;
            offset += 4;
            break;
        default:
            return false;
    }

    field_end = offset;
    return true;
}
void GBE_AppendVarUint64(std::string &buffer, uint64 value)
{
    do {
        uint8 byte = static_cast<uint8>(value & 0x7F);
        value >>= 7;
        if (value != 0)
            byte |= 0x80;
        buffer.push_back(static_cast<char>(byte));
    } while (value != 0);
}
void GBE_AppendLittleEndian32(std::string &buffer, uint32 value)
{
    ser_var<uint32>(buffer, value);
}
void GBE_AppendLittleEndian64(std::string &buffer, uint64 value)
{
    ser_var<uint64>(buffer, value);
}
void GBE_AppendRawBytes(std::string &buffer, const uint8 *data, size_t size)
{
    if (!data || size == 0)
        return;

    buffer.append(reinterpret_cast<const char *>(data), size);
}
void GBE_AppendProtoVarIntField(std::string &buffer, uint32 field_number, uint64 value)
{
    GBE_AppendVarUint64(buffer, (static_cast<uint64>(field_number) << 3) | 0u);
    GBE_AppendVarUint64(buffer, value);
}
void GBE_AppendProtoFixed64Field(std::string &buffer, uint32 field_number, uint64 value)
{
    GBE_AppendVarUint64(buffer, (static_cast<uint64>(field_number) << 3) | 1u);
    ser_var<uint64>(buffer, value);
}
void GBE_AppendProtoBytesField(std::string &buffer, uint32 field_number, const std::string &value)
{
    GBE_AppendVarUint64(buffer, (static_cast<uint64>(field_number) << 3) | 2u);
    GBE_AppendVarUint64(buffer, static_cast<uint64>(value.size()));
    buffer.append(value);
}
void GBE_AppendProtoFixed32Field(std::string &buffer, uint32 field_number, uint32 value)
{
    GBE_AppendVarUint64(buffer, (static_cast<uint64>(field_number) << 3) | 5u);
    ser_var<uint32>(buffer, value);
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
size_t GBE_CountBytePatternMatches(const std::string &buffer, const std::vector<uint8> &needle)
{
    if (needle.empty())
        return 0;

    size_t matches = 0;
    for (size_t offset = 0; offset + needle.size() <= buffer.size(); ++offset) {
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
std::string GBE_FormatHex(const uint8 *data, size_t size)
{
    if (!data || size == 0)
        return std::string();

    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (size_t i = 0; i < size; ++i) {
        if (i != 0)
            stream << ' ';
        stream << std::setw(2) << static_cast<unsigned int>(data[i]);
    }
    return stream.str();
}
void GBE_LogHexDump(const char *tag, const char *label, const std::string &message, size_t bytes_per_line)
{
    if (!tag || !label || message.empty() || bytes_per_line == 0)
        return;

    GBE_GC_DebugLog(tag, "%s size=%zu", label, message.size());
    for (size_t offset = 0; offset < message.size(); offset += bytes_per_line) {
        const size_t chunk_size = std::min(bytes_per_line, message.size() - offset);
        GBE_GC_DebugLog(
            tag,
            "%s chunk offset=%zu size=%zu hex=%s",
            label,
            offset,
            chunk_size,
            GBE_FormatHex(reinterpret_cast<const uint8 *>(message.data()) + offset, chunk_size).c_str()
        );
    }
}
// Raw binary template patch helper. Replacement must keep the exact same byte length.
bool GBE_FindAndOverwriteBytes(std::string &buffer, const std::vector<uint8> &needle, const std::vector<uint8> &replacement)
{
    if (needle.empty() || needle.size() != replacement.size())
        return false;

    bool replaced = false;
    for (size_t offset = 0; offset + needle.size() <= buffer.size(); ++offset) {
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
    decoded.clear();
    if (!hex)
        return false;

    int high_nibble = -1;
    for (const char *cursor = hex; *cursor != '\0'; ++cursor) {
        const unsigned char ch = static_cast<unsigned char>(*cursor);
        if (std::isspace(ch))
            continue;

        int value = -1;
        if (ch >= '0' && ch <= '9')
            value = ch - '0';
        else if (ch >= 'a' && ch <= 'f')
            value = 10 + (ch - 'a');
        else if (ch >= 'A' && ch <= 'F')
            value = 10 + (ch - 'A');
        else
            return false;

        if (high_nibble < 0) {
            high_nibble = value;
            continue;
        }

        decoded.push_back(static_cast<char>((high_nibble << 4) | value));
        high_nibble = -1;
    }

    return high_nibble < 0;
}
bool GBE_FindAndOverwriteString(std::string &buffer, const std::string &needle, const std::string &replacement)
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
bool GBE_RewriteProtoVarintBytesRecursive(
    const std::string &input,
    const std::vector<uint8> &old_encoded,
    uint32 target_field_number,
    uint64 new_value,
    std::string &output,
    size_t &replacement_count)
{
    output.clear();
    replacement_count = 0;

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
                    nested_replacement_count)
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
bool GBE_RewriteAccountIdVarintInDirectProtoBody(
    std::string &message,
    uint32 account_id,
    size_t &replacement_count)
{
    replacement_count = 0;

    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));

    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > message.size())
        return false;

    const std::string body = message.substr(body_offset);
    std::string rewritten_body;
    if (!GBE_RewriteProtoVarintBytesRecursive(
            body,
            GBE_VectorFromBytes(GBE_kOldDotaAccountIdVarint.data(), GBE_kOldDotaAccountIdVarint.size()),
            1u,
            account_id,
            rewritten_body,
            replacement_count))
        return false;

    if (replacement_count == 0)
        return true;

    message.resize(body_offset);
    message.append(rewritten_body);
    return true;
}
bool GBE_TryPatchDotaAccountIdVarint(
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

    std::string rewritten_message;
    size_t replacement_count = 0;
    const bool full_message_parse_ok = GBE_RewriteProtoVarintBytesRecursive(
            message,
            GBE_VectorFromBytes(GBE_kOldDotaAccountIdVarint.data(), GBE_kOldDotaAccountIdVarint.size()),
            1u,
            account_id,
            rewritten_message,
            replacement_count);
    if (full_message_parse_ok && replacement_count > 0) {
        message.swap(rewritten_message);
        GBE_GC_DebugLog(
            log_scope,
            "rewrote semantic account_id varint req=%u resp=%u body_size=%zu note=%s account_id=%u encoded_size=%zu donor_size=%zu replacements=%zu target_field=%u scope=full_message",
            request_emsg,
            response_emsg,
            body_size,
            context_note ? context_note : "",
            account_id,
            encoded_account_raw.size(),
            GBE_kOldDotaAccountIdVarint.size(),
            replacement_count,
            1u
        );
        return true;
    }

    size_t direct_body_replacements = 0;
    if (GBE_RewriteAccountIdVarintInDirectProtoBody(message, account_id, direct_body_replacements) && direct_body_replacements > 0) {
        GBE_GC_DebugLog(
            log_scope,
            "rewrote semantic account_id varint req=%u resp=%u body_size=%zu note=%s account_id=%u encoded_size=%zu donor_size=%zu replacements=%zu target_field=%u scope=direct_body",
            request_emsg,
            response_emsg,
            body_size,
            context_note ? context_note : "",
            account_id,
            encoded_account_raw.size(),
            GBE_kOldDotaAccountIdVarint.size(),
            direct_body_replacements,
            1u
        );
        return true;
    }

    if (!full_message_parse_ok) {
        GBE_GC_DebugLog(
            log_scope,
            "account_id semantic rewrite skipped full parse req=%u resp=%u note=%s account_id=%u encoded_size=%zu donor_size=%zu",
            request_emsg,
            response_emsg,
            context_note ? context_note : "",
            account_id,
            encoded_account_raw.size(),
            GBE_kOldDotaAccountIdVarint.size()
        );
    }

    GBE_GC_DebugLog(
        log_scope,
        "no semantic account_id varint replacements req=%u resp=%u body_size=%zu note=%s account_id=%u encoded_size=%zu donor_size=%zu target_field=%u",
        request_emsg,
        response_emsg,
        body_size,
        context_note ? context_note : "",
        account_id,
        encoded_account_raw.size(),
        GBE_kOldDotaAccountIdVarint.size(),
        1u
    );
    return true;
}
bool GBE_TryPatchDotaAccountIdFixed32(std::string &message, uint32 account_id, const char *log_scope)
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
    if (!view.found)
        return false;

    if (view.wire_type == 0) {
        size_t offset = view.value_offset;
        return GBE_ReadVarUint64(data, size, offset, value);
    }

    if (view.wire_type == 1 && view.value_size == 8) {
        std::memcpy(&value, data + view.value_offset, sizeof(value));
        return true;
    }

    return false;
}
bool GBE_ExtractProtoFieldUint32(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, uint32 &value)
{
    uint64 wide_value = 0;
    if (!view.found)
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
#include "dll/lan_ip_filter.h"

bool GBE_IsPoisonDotaConnectIPv4(uint32 host_order_ip) noexcept
{
    return ::gbe::net::IsPoisonConnectIPv4(host_order_ip);
}
bool GBE_ExtractProtoFieldBytes(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, std::string &value)
{
    if (!view.found || view.wire_type != 2)
        return false;

    if (view.value_offset + view.value_size > size)
        return false;

    value.assign(reinterpret_cast<const char *>(data + view.value_offset), view.value_size);
    return true;
}
bool GBE_ExtractProtoPackedUint32Field(const uint8 *data, size_t size, const GBE_ProtoFieldView &view, std::vector<uint32> &values)
{
    values.clear();
    if (!view.found || view.wire_type != 2u || !data || view.value_offset + view.value_size > size)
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
std::string GBE_FormatDota7034LeaverStateSummary(const std::string &input)
{
    uint32 lobby_state = 0;
    uint32 game_state = 0;
    uint32 leaver_detected = 0;
    uint32 first_blood_happened = 0;
    uint32 discard_match_results = 0;
    uint32 mass_disconnect = 0;

    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 1u), lobby_state);
    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 2u), game_state);
    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 3u), leaver_detected);
    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 4u), first_blood_happened);
    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 5u), discard_match_results);
    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 6u), mass_disconnect);

    char buffer[192];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "lobby_state=%u game_state=%u leaver_detected=%u first_blood=%u discard=%u mass_disconnect=%u",
        lobby_state,
        game_state,
        leaver_detected,
        first_blood_happened,
        discard_match_results,
        mass_disconnect);
    return std::string(buffer);
}
std::string GBE_FormatDota7034PlayerSummary(const std::string &input)
{
    uint64 steam_id = 0;
    uint32 hero_id = 0;
    uint32 disconnect_reason = 0;
    std::string leaver_state_raw;

    GBE_ExtractProtoFieldUint64(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 1u), steam_id);
    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 2u), hero_id);
    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 4u), disconnect_reason);
    GBE_ExtractProtoFieldBytes(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 3u), leaver_state_raw);

    std::ostringstream stream;
    stream << "steam_id=" << static_cast<unsigned long long>(steam_id)
           << " hero_id=" << hero_id
           << " disconnect_reason=" << disconnect_reason;
    if (!leaver_state_raw.empty())
        stream << " leaver_state{" << GBE_FormatDota7034LeaverStateSummary(leaver_state_raw) << '}';
    return stream.str();
}
std::string GBE_FormatDota7034DraftSummary(const std::string &input)
{
    uint64 steam_id = 0;
    uint32 team = 0;
    uint32 team_slot = 0;

    GBE_ExtractProtoFieldUint64(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 1u), steam_id);
    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 2u), team);
    GBE_ExtractProtoFieldUint32(reinterpret_cast<const uint8 *>(input.data()), input.size(), GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()), input.size(), 3u), team_slot);

    char buffer[128];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "steam_id=%llu team=%u team_slot=%u",
        static_cast<unsigned long long>(steam_id),
        team,
        team_slot);
    return std::string(buffer);
}
std::string GBE_FormatDotaLobbyMemberStateSummary(const std::string &input)
{
    const uint8 *data = reinterpret_cast<const uint8 *>(input.data());
    const size_t size = input.size();

    uint64 steam_id = 0;
    uint32 account_id = 0;
    uint32 hero_id = 0;
    uint32 team = 0;
    uint32 slot = 0;
    uint32 leaver_status = 0;
    uint32 leaver_actions = 0;

    const bool has_steam_id = GBE_ExtractProtoFieldUint64(data, size, GBE_FindProtoField(data, size, 1u), steam_id);
    const bool has_account_id = GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 55u), account_id);
    const bool has_hero_id = GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 2u), hero_id);
    const bool has_team = GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 3u), team);
    const bool has_slot = GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 7u), slot);
    const bool has_leaver_status = GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 16u), leaver_status);
    const bool has_leaver_actions = GBE_ExtractProtoFieldUint32(data, size, GBE_FindProtoField(data, size, 28u), leaver_actions);

    char buffer[320];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "steam_id=%llu account_id=%u hero_id=%u team=%u slot=%u leaver_status=%u leaver_actions=%u flags[steam_id=%u account_id=%u hero_id=%u team=%u slot=%u leaver_status=%u leaver_actions=%u]",
        static_cast<unsigned long long>(steam_id),
        account_id,
        hero_id,
        team,
        slot,
        leaver_status,
        leaver_actions,
        has_steam_id ? 1u : 0u,
        has_account_id ? 1u : 0u,
        has_hero_id ? 1u : 0u,
        has_team ? 1u : 0u,
        has_slot ? 1u : 0u,
        has_leaver_status ? 1u : 0u,
        has_leaver_actions ? 1u : 0u);
    return std::string(buffer);
}
std::string GBE_FormatDotaStaticLobbyMemberSummary(const std::string &input)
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
std::string GBE_FormatDotaServerStaticLobbyMemberSummary(const std::string &input)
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
std::string GBE_FormatProtoRepeatedVarIntFieldSummary(const std::string &input, uint32 target_field)
{
    const uint8 *data = reinterpret_cast<const uint8 *>(input.data());
    const size_t size = input.size();

    std::ostringstream stream;
    bool first = true;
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

        if (field_number == target_field && wire_type == 0u) {
            uint64 value = 0;
            size_t field_value_offset = value_offset;
            if (GBE_ReadVarUint64(data, size, field_value_offset, value)) {
                if (!first)
                    stream << ',';
                first = false;
                stream << value;
            }
        }
    }

    if (first)
        return "-";

    return stream.str();
}
std::string GBE_FormatDotaLobbyAuxFieldSummary(const std::string &input)
{
    std::ostringstream stream;
    stream << "121=[" << GBE_FormatProtoRepeatedVarIntFieldSummary(input, 121u)
           << "] 122=[" << GBE_FormatProtoRepeatedVarIntFieldSummary(input, 122u)
           << "] 123=[" << GBE_FormatProtoRepeatedVarIntFieldSummary(input, 123u)
           << "] 124=[" << GBE_FormatProtoRepeatedVarIntFieldSummary(input, 124u)
           << "] 132=[" << GBE_FormatProtoRepeatedVarIntFieldSummary(input, 132u)
           << ']';
    return stream.str();
}
uint32 GBE_CountProtoRepeatedBytesField(const std::string &input, uint32 target_field)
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
std::string GBE_FormatProtoTopLevelFieldSummary(const uint8 *data, size_t size)
{
    if (!data || size == 0)
        return "empty";

    std::ostringstream stream;
    bool first = true;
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

        if (!first)
            stream << ',';
        first = false;
        stream << field_number << ':' << wire_type << ':' << value_size;

        if (wire_type == 0u) {
            uint64 value = 0;
            size_t field_value_offset = value_offset;
            if (GBE_ReadVarUint64(data, size, field_value_offset, value))
                stream << '=' << value;
        } else if (wire_type == 1u && value_size == 8u) {
            uint64 value = 0;
            std::memcpy(&value, data + value_offset, sizeof(value));
            stream << '=' << value;
        } else if (wire_type == 5u && value_size == 4u) {
            uint32 value = 0;
            std::memcpy(&value, data + value_offset, sizeof(value));
            stream << '=' << value;
        }
    }

    if (first)
        return "empty";

    return stream.str();
}
std::string GBE_FormatProtoFieldLayoutSummary(const std::string &input)
{
    std::ostringstream stream;
    const uint8 *data = reinterpret_cast<const uint8 *>(input.data());
    const size_t size = input.size();

    size_t offset = 0;
    bool first = true;
    while (offset < size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(data, size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end))
            break;

        if (!first)
            stream << ',';
        first = false;
        stream << field_number << ':' << wire_type << ':' << value_size;
    }

    return stream.str();
}
std::string GBE_FormatDota7034Summary(const uint8 *data, size_t size)
{
    if (!data || size == 0)
        return "empty";

    uint32 game_state = 0;
    uint32 send_reason = 0;
    uint32 radiant_kills = 0;
    uint32 dire_kills = 0;
    uint32 radiant_lead = 0;
    uint32 building_state = 0;
    uint32 connected_count = 0;
    uint32 disconnected_count = 0;
    uint32 draft_count = 0;
    std::string first_connected;
    std::string first_disconnected;
    std::string first_draft;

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

        if (field_number == 1u && wire_type == 2u) {
            ++connected_count;
            if (first_connected.empty())
                first_connected = GBE_FormatDota7034PlayerSummary(std::string(reinterpret_cast<const char *>(data + value_offset), value_size));
            continue;
        }

        if (field_number == 7u && wire_type == 2u) {
            ++disconnected_count;
            if (first_disconnected.empty())
                first_disconnected = GBE_FormatDota7034PlayerSummary(std::string(reinterpret_cast<const char *>(data + value_offset), value_size));
            continue;
        }

        if (field_number == 16u && wire_type == 2u) {
            ++draft_count;
            if (first_draft.empty())
                first_draft = GBE_FormatDota7034DraftSummary(std::string(reinterpret_cast<const char *>(data + value_offset), value_size));
            continue;
        }

        GBE_ProtoFieldView view{ true, field_number, wire_type, value_offset, value_size };
        if (field_number == 2u)
            GBE_ExtractProtoFieldUint32(data, size, view, game_state);
        else if (field_number == 8u)
            GBE_ExtractProtoFieldUint32(data, size, view, send_reason);
        else if (field_number == 11u)
            GBE_ExtractProtoFieldUint32(data, size, view, radiant_kills);
        else if (field_number == 12u)
            GBE_ExtractProtoFieldUint32(data, size, view, dire_kills);
        else if (field_number == 14u)
            GBE_ExtractProtoFieldUint32(data, size, view, radiant_lead);
        else if (field_number == 15u)
            GBE_ExtractProtoFieldUint32(data, size, view, building_state);
    }

    std::ostringstream stream;
    stream << "game_state=" << game_state
           << " send_reason=" << send_reason
           << " connected=" << connected_count
           << " disconnected=" << disconnected_count
           << " drafts=" << draft_count
           << " radiant_kills=" << radiant_kills
           << " dire_kills=" << dire_kills
           << " radiant_lead=" << radiant_lead
           << " building_state=" << building_state;
    if (!first_connected.empty())
        stream << " connected0{" << first_connected << '}';
    if (!first_disconnected.empty())
        stream << " disconnected0{" << first_disconnected << '}';
    if (!first_draft.empty())
        stream << " draft0{" << first_draft << '}';
    return stream.str();
}
bool GBE_RewriteDotaLobbyTemplateMemberObject(
    const std::string &input,
    uint32 account_id,
    uint64 steam_id,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    bool force_connected_leaver_state,
    std::string &output)
{
    output.clear();
    bool saw_team = false;
    bool saw_slot = false;
    bool saw_hero_id = false;
    bool saw_leaver_status = false;
    bool saw_leaver_actions = false;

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

        if (field_number == 1u) {
            if (wire_type == 1u) {
                GBE_AppendProtoFixed64Field(output, 1u, steam_id);
                continue;
            }

            if (wire_type == 0u) {
                GBE_AppendProtoVarIntField(output, 1u, account_id);
                continue;
            }
        }

        if (field_number == 55u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 55u, account_id);
            continue;
        }

        if (field_number == 2u && wire_type == 0u) {
            saw_hero_id = true;
            if (owner_hero_id != 0u)
                GBE_AppendProtoVarIntField(output, 2u, owner_hero_id);
            continue;
        }

        if (field_number == 3u && wire_type == 0u) {
            saw_team = true;
            GBE_AppendProtoVarIntField(output, 3u, owner_team);
            continue;
        }

        if (field_number == 7u && wire_type == 0u) {
            saw_slot = true;
            GBE_AppendProtoVarIntField(output, 7u, owner_slot);
            continue;
        }

        if (field_number == 16u && wire_type == 5u) {
            saw_leaver_status = true;
            if (force_connected_leaver_state) {
                GBE_AppendProtoFixed32Field(output, 16u, 0u);
                continue;
            }
        }

        if (field_number == 28u && wire_type == 0u) {
            saw_leaver_actions = true;
            if (force_connected_leaver_state) {
                GBE_AppendProtoVarIntField(output, 28u, 0u);
                continue;
            }
        }

        output.append(input.data() + field_offset, field_end - field_offset);
    }

    if (!saw_team)
        GBE_AppendProtoVarIntField(output, 3u, owner_team);

    if (!saw_slot)
        GBE_AppendProtoVarIntField(output, 7u, owner_slot);

    if (!saw_hero_id && owner_hero_id != 0u)
        GBE_AppendProtoVarIntField(output, 2u, owner_hero_id);

    if (force_connected_leaver_state && !saw_leaver_status)
        GBE_AppendProtoFixed32Field(output, 16u, 0u);

    if (force_connected_leaver_state && !saw_leaver_actions)
        GBE_AppendProtoVarIntField(output, 28u, 0u);

    return true;
}
bool GBE_RewriteDotaServerStaticLobbyMemberObject(
    const std::string &input,
    uint32 account_id,
    uint64 steam_id,
    std::string &output)
{
    std::string account_rewritten_input = input;
    if (account_id != 0) {
        std::string rewritten_account_fields;
        size_t replacement_count = 0;
        if (!GBE_RewriteProtoVarintBytesRecursive(
                input,
                GBE_VectorFromBytes(GBE_kOldDotaAccountIdVarint.data(), GBE_kOldDotaAccountIdVarint.size()),
                1u,
                account_id,
                rewritten_account_fields,
                replacement_count))
            return false;
        if (replacement_count > 0)
            account_rewritten_input.swap(rewritten_account_fields);
    }

    output.clear();
    bool saw_steam_id = false;

    size_t offset = 0;
    while (offset < account_rewritten_input.size()) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(account_rewritten_input.data()),
                account_rewritten_input.size(),
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return false;

        if (field_number == 1u && wire_type == 1u) {
            saw_steam_id = true;
            GBE_AppendProtoFixed64Field(output, 1u, steam_id);
            continue;
        }

        // Force is_plus_subscriber = true (field 11, varint)
        if (field_number == 11u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 11u, 1u);
            continue;
        }

        output.append(account_rewritten_input.data() + field_offset, field_end - field_offset);
    }

    if (saw_steam_id)
        return true;

    GBE_AppendProtoFixed64Field(output, 1u, steam_id);
    return true;
}
bool GBE_ParseDirectProtoContext(const void *pubData, uint32 cubData, ProtoBufMsgHeader_t &hdr, CMsgProtoBufHeader &protohdr, const uint8 *&body, size_t &body_size)
{
    hdr = {};
    protohdr.Clear();
    body = nullptr;
    body_size = 0;

    if (!pubData || cubData < sizeof(ProtoBufMsgHeader_t))
        return false;

    const uint8 *bytes = reinterpret_cast<const uint8 *>(pubData);
    std::memcpy(&hdr, bytes, sizeof(hdr));

    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > cubData)
        return false;

    if (hdr.m_cubProtoBufExtHdr != 0 && !protohdr.ParseFromArray(bytes + sizeof(hdr), hdr.m_cubProtoBufExtHdr))
        return false;

    body = bytes + body_offset;
    body_size = static_cast<size_t>(cubData - body_offset);
    return true;
}
bool GBE_ShouldTraceGCProtoBoundary(uint32 emsg)
{
    switch (emsg) {
        case 24u:
        case 4005u:
        case 4511u:
        case 7034u:
        case 7450u:
        case 7451u:
            return true;
        default:
            return false;
    }
}
void GBE_LogGCProtoBoundary(const char *scope, const char *direction, void *self, bool is_server, uint32 emsg, const void *data, uint32 size)
{
    if (!scope || !direction || !data || size < sizeof(ProtoBufMsgHeader_t) || !GBE_ShouldTraceGCProtoBoundary(emsg))
        return;

    ProtoBufMsgHeader_t hdr{};
    CMsgProtoBufHeader protohdr;
    const uint8 *body = nullptr;
    size_t body_size = 0;
    if (!GBE_ParseDirectProtoContext(data, size, hdr, protohdr, body, body_size)) {
        GBE_GC_DebugLog(
            scope,
            "%s this=%p is_server=%u emsg=%u size=%u parse=0",
            direction,
            self,
            is_server ? 1u : 0u,
            emsg,
            size
        );
        return;
    }

    GBE_GC_DebugLog(
        scope,
        "%s this=%p is_server=%u emsg=%u size=%u ext=%u body=%zu has_job_src=%u job_src=%llu has_job_tgt=%u job_tgt=%llu client_steam_id=%llu session=%d app_id=%u",
        direction,
        self,
        is_server ? 1u : 0u,
        emsg,
        size,
        hdr.m_cubProtoBufExtHdr,
        body_size,
        protohdr.has_job_id_source() ? 1u : 0u,
        static_cast<unsigned long long>(protohdr.has_job_id_source() ? protohdr.job_id_source() : 0ull),
        protohdr.has_job_id_target() ? 1u : 0u,
        static_cast<unsigned long long>(protohdr.has_job_id_target() ? protohdr.job_id_target() : 0ull),
        static_cast<unsigned long long>(protohdr.has_client_steam_id() ? protohdr.client_steam_id() : 0ull),
        protohdr.has_client_session_id() ? protohdr.client_session_id() : 0,
        protohdr.has_source_app_id() ? protohdr.source_app_id() : 0u
    );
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
bool GBE_PatchDotaLobbyTemplateIdentifiersIfPresent(std::string &message, uint64 steam_id, uint64 lobby_id)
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
bool GBE_ForceDotaLobbyCacheOwnerSOID(std::string &message, uint64 lobby_id)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > message.size())
        return false;

    CMsgSOCacheSubscribed protomsg;
    if (!protomsg.ParseFromArray(message.data() + body_offset, static_cast<int>(message.size() - body_offset)))
        return false;

    protomsg.clear_owner();
    CMsgSOIDOwner *owner_soid = protomsg.mutable_owner_soid();
    owner_soid->set_type(3u);
    owner_soid->set_id(lobby_id);

    std::string updated = message.substr(0, body_offset);
    protomsg.AppendToString(&updated);
    message.swap(updated);
    return true;
}
bool GBE_ForceDotaLobbyUpdateOwnerSOID(std::string &message, uint64 lobby_id)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > message.size())
        return false;

    CMsgSOMultipleObjects protomsg;
    if (!protomsg.ParseFromArray(message.data() + body_offset, static_cast<int>(message.size() - body_offset)))
        return false;

    protomsg.clear_owner();
    CMsgSOIDOwner *owner_soid = protomsg.mutable_owner_soid();
    owner_soid->set_type(3u);
    owner_soid->set_id(lobby_id);

    std::string updated = message.substr(0, body_offset);
    protomsg.AppendToString(&updated);
    message.swap(updated);
    return true;
}
void GBE_LogDotaSOMultipleObjectsSummary(const char *tag, const char *label, const std::string &message)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > message.size())
        return;

    CMsgSOMultipleObjects protomsg;
    if (!protomsg.ParseFromArray(message.data() + body_offset, static_cast<int>(message.size() - body_offset)))
        return;

    GBE_GC_DebugLog(
        tag,
        "%s owner_type=%u owner_id=%llu objects=%d",
        label ? label : "dota_so_summary",
        protomsg.has_owner_soid() ? protomsg.owner_soid().type() : 0u,
        static_cast<unsigned long long>(protomsg.has_owner_soid() ? protomsg.owner_soid().id() : 0ull),
        protomsg.objects_size()
    );

    for (int object_index = 0; object_index < protomsg.objects_size(); ++object_index) {
        const auto &object = protomsg.objects(object_index);
        GBE_GC_DebugLog(
            tag,
            "%s object[%d] type=%d object_data_size=%zu",
            label ? label : "dota_so_summary",
            object_index,
            object.type_id(),
            object.object_data().size()
        );

        if (object.type_id() == 2004) {
            const std::string &object_data = object.object_data();
            const uint8 *object_bytes = reinterpret_cast<const uint8 *>(object_data.data());
            const size_t object_size = object_data.size();
            uint64 lobby_id = 0;
            uint32 lobby_state = 0;
            std::string connect;
            uint64 server_id = 0;
            uint32 game_state = 0;
            uint64 match_id = 0;
            uint32 game_start_time = 0;
            std::string owner_state;
            const uint32 team_details_count = GBE_CountProtoRepeatedBytesField(object_data, 17u);
            const bool has_lobby_id = GBE_ExtractProtoFieldUint64(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 1u), lobby_id);
            const bool has_lobby_state = GBE_ExtractProtoFieldUint32(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 4u), lobby_state);
            const bool has_connect = GBE_ExtractProtoFieldBytes(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 5u), connect);
            const bool has_server_id = GBE_ExtractProtoFieldUint64(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 6u), server_id);
            const bool has_game_state = GBE_ExtractProtoFieldUint32(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 22u), game_state);
            const bool has_match_id = GBE_ExtractProtoFieldUint64(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 30u), match_id);
            const bool has_game_start_time = GBE_ExtractProtoFieldUint32(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 87u), game_start_time);
            const bool has_owner_state = GBE_ExtractProtoFieldBytes(object_bytes, object_size, GBE_FindProtoField(object_bytes, object_size, 120u), owner_state);
            GBE_GC_DebugLog(
                tag,
                "%s object[%d] type=2004 lobby_id=%llu state=%u game_state=%u match_id=%llu server_id=%llu game_start_time=%u connect=%s team_details=%u flags[lobby_id=%u state=%u game_state=%u match_id=%u server_id=%u start_time=%u connect=%u]",
                label ? label : "dota_so_summary",
                object_index,
                static_cast<unsigned long long>(lobby_id),
                lobby_state,
                game_state,
                static_cast<unsigned long long>(match_id),
                static_cast<unsigned long long>(server_id),
                game_start_time,
                has_connect ? connect.c_str() : "",
                team_details_count,
                has_lobby_id ? 1u : 0u,
                has_lobby_state ? 1u : 0u,
                has_game_state ? 1u : 0u,
                has_match_id ? 1u : 0u,
                has_server_id ? 1u : 0u,
                has_game_start_time ? 1u : 0u,
                has_connect ? 1u : 0u
            );
            if (has_owner_state) {
                GBE_GC_DebugLog(
                    tag,
                    "%s object[%d] type=2004 owner_state{%s}",
                    label ? label : "dota_so_summary",
                    object_index,
                    GBE_FormatDotaLobbyMemberStateSummary(owner_state).c_str()
                );
            }
            continue;
        }

        if (object.type_id() == 2014) {
            const std::string &object_data = object.object_data();
            const uint8 *object_bytes = reinterpret_cast<const uint8 *>(object_data.data());
            const size_t object_size = object_data.size();
            const uint32 member_count = GBE_CountProtoRepeatedBytesField(object_data, 1u);
            GBE_GC_DebugLog(
                tag,
                "%s object[%d] type=2014 member_count=%u",
                label ? label : "dota_so_summary",
                object_index,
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
                        "%s object[%d] type=2014 member[%u]{%s}",
                        label ? label : "dota_so_summary",
                        object_index,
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
            const std::string &object_data = object.object_data();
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
                "%s object[%d] type=2016 member_count=%u",
                label ? label : "dota_so_summary",
                object_index,
                member_count
            );
            if (!first_member.empty()) {
                GBE_GC_DebugLog(
                    tag,
                    "%s object[%d] type=2016 member[0]{%s}",
                    label ? label : "dota_so_summary",
                    object_index,
                    GBE_FormatDotaServerStaticLobbyMemberSummary(first_member).c_str()
                );
            }
        }
    }
}
void GBE_LogDotaSOCacheSubscribedSummary(const char *tag, const char *label, const std::string &message)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > message.size())
        return;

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
bool GBE_RewriteDotaLobbyTemplateObject2004(
    const std::string &input,
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    bool rewrite_runtime_fields,
    uint32 lobby_state,
    uint32 lobby_game_state,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
    const std::string &room_name,
    uint32 game_mode,
    uint32 server_region,
    bool lan,
    const std::string &lan_host_ping_location,
    bool allow_cheats,
    bool fill_with_bots,
    bool allow_spectating,
    uint32 visibility,
    uint32 bot_difficulty_radiant,
    uint32 bot_difficulty_dire,
    uint64 bot_radiant,
    uint64 bot_dire,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    const std::string &pass_key,
    std::string &output)
{
    output.clear();
    bool saw_lobby_id = false;
    bool saw_state = false;
    bool saw_connect = false;
    bool saw_server_id = false;
    bool saw_game_state = false;
    bool saw_match_id = false;
    bool saw_game_start_time = false;
    bool saw_lan = false;
    bool saw_lan_host_ping_location = false;
    bool saw_room_name = false;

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

        if (field_number == 1u && wire_type == 0u) {
            saw_lobby_id = true;
            if (rewrite_runtime_fields) {
                GBE_AppendProtoVarIntField(output, 1u, lobby_id);
            } else {
                output.append(input.data() + field_offset, field_end - field_offset);
            }
            continue;
        }

        if (field_number == 3u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 3u, game_mode);
            continue;
        }

        if (field_number == 4u && wire_type == 0u) {
            saw_state = true;
            if (rewrite_runtime_fields) {
                GBE_AppendProtoVarIntField(output, 4u, lobby_state);
            } else {
                output.append(input.data() + field_offset, field_end - field_offset);
            }
            continue;
        }

        if (field_number == 5u && wire_type == 2u) {
            saw_connect = true;
            if (rewrite_runtime_fields) {
                GBE_AppendProtoBytesField(output, 5u, GBE_NormalizeDotaPracticeLobbyConnect(connect));
            } else {
                output.append(input.data() + field_offset, field_end - field_offset);
            }
            continue;
        }

        if (field_number == 6u && wire_type == 1u) {
            saw_server_id = true;
            if (rewrite_runtime_fields) {
                if (server_id != 0)
                    GBE_AppendProtoFixed64Field(output, 6u, server_id);
            } else {
                output.append(input.data() + field_offset, field_end - field_offset);
            }
            continue;
        }

        if (field_number == 13u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 13u, allow_cheats ? 1u : 0u);
            continue;
        }

        if (field_number == 16u && wire_type == 2u) {
            saw_room_name = true;
            GBE_AppendProtoBytesField(output, 16u, room_name);
            continue;
        }

        if (field_number == 11u && wire_type == 1u) {
            GBE_AppendProtoFixed64Field(output, 11u, steam_id);
            continue;
        }

        if (field_number == 14u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 14u, fill_with_bots ? 1u : 0u);
            continue;
        }

        if (field_number == 21u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 21u, server_region);
            continue;
        }

        if (field_number == 22u && wire_type == 0u) {
            saw_game_state = true;
            if (rewrite_runtime_fields) {
                GBE_AppendProtoVarIntField(output, 22u, lobby_game_state);
            } else {
                output.append(input.data() + field_offset, field_end - field_offset);
            }
            continue;
        }

        if (field_number == 31u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 31u, allow_spectating ? 1u : 0u);
            continue;
        }

        if (field_number == 30u && wire_type == 0u) {
            saw_match_id = true;
            if (rewrite_runtime_fields) {
                GBE_AppendProtoVarIntField(output, 30u, match_id);
            } else {
                output.append(input.data() + field_offset, field_end - field_offset);
            }
            continue;
        }

        if (field_number == 36u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 36u, bot_difficulty_radiant);
            continue;
        }

        if (field_number == 39u && wire_type == 2u) {
            GBE_AppendProtoBytesField(output, 39u, pass_key);
            continue;
        }

        if (field_number == 57u && wire_type == 0u) {
            saw_lan = true;
            GBE_AppendProtoVarIntField(output, 57u, lan ? 1u : 0u);
            continue;
        }

        if (field_number == 75u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 75u, visibility);
            continue;
        }

        if (field_number == 87u && wire_type == 0u) {
            saw_game_start_time = true;
            if (rewrite_runtime_fields) {
                GBE_AppendProtoVarIntField(output, 87u, game_start_time);
            } else {
                output.append(input.data() + field_offset, field_end - field_offset);
            }
            continue;
        }

        if (field_number == 93u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 93u, bot_difficulty_dire);
            continue;
        }

        if (field_number == 94u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 94u, bot_radiant);
            continue;
        }

        if (field_number == 95u && wire_type == 0u) {
            GBE_AppendProtoVarIntField(output, 95u, bot_dire);
            continue;
        }

        if (field_number == 109u && wire_type == 2u) {
            saw_lan_host_ping_location = true;
            if (!lan_host_ping_location.empty())
                GBE_AppendProtoBytesField(output, 109u, lan_host_ping_location);
            continue;
        }

        if (field_number == 120u && wire_type == 2u) {
            if (!rewrite_runtime_fields) {
                output.append(input.data() + field_offset, field_end - field_offset);
                continue;
            }

            std::string rewritten_member;
                if (!GBE_RewriteDotaLobbyTemplateMemberObject(
                        std::string(input.data() + value_offset, value_size),
                        account_id,
                        steam_id,
                        owner_team,
                        owner_slot,
                        owner_hero_id,
                        false,
                        rewritten_member))
                    return false;
            GBE_AppendProtoBytesField(output, 120u, rewritten_member);
            continue;
        }

        if (field_number == 121u && wire_type == 0u) {
            output.append(input.data() + field_offset, field_end - field_offset);
            continue;
        }

        if ((field_number == 122u || field_number == 123u) && wire_type == 0u) {
            output.append(input.data() + field_offset, field_end - field_offset);
            continue;
        }

        output.append(input.data() + field_offset, field_end - field_offset);
    }

    if (rewrite_runtime_fields && !saw_lobby_id && lobby_id != 0)
        GBE_AppendProtoVarIntField(output, 1u, lobby_id);
    if (rewrite_runtime_fields && !saw_state)
        GBE_AppendProtoVarIntField(output, 4u, lobby_state);
    if (rewrite_runtime_fields && !saw_connect && !connect.empty())
        GBE_AppendProtoBytesField(output, 5u, GBE_NormalizeDotaPracticeLobbyConnect(connect));
    if (rewrite_runtime_fields && !saw_server_id && server_id != 0)
        GBE_AppendProtoFixed64Field(output, 6u, server_id);
    if (!saw_lan)
        GBE_AppendProtoVarIntField(output, 57u, lan ? 1u : 0u);
    if (!saw_room_name)
        GBE_AppendProtoBytesField(output, 16u, room_name);
    if (rewrite_runtime_fields && !saw_game_state)
        GBE_AppendProtoVarIntField(output, 22u, lobby_game_state);
    if (rewrite_runtime_fields && !saw_match_id && match_id != 0)
        GBE_AppendProtoVarIntField(output, 30u, match_id);
    if (!saw_lan_host_ping_location && !lan_host_ping_location.empty())
        GBE_AppendProtoBytesField(output, 109u, lan_host_ping_location);
    if (rewrite_runtime_fields && !saw_game_start_time && game_start_time != 0)
        GBE_AppendProtoVarIntField(output, 87u, game_start_time);

    GBE_GC_DebugLog(
        "GC_DOTA_PATCH",
        "2004 aux field summary input={%s} output={%s}",
        GBE_FormatDotaLobbyAuxFieldSummary(input).c_str(),
        GBE_FormatDotaLobbyAuxFieldSummary(output).c_str()
    );

    return true;
}
bool GBE_RewriteDotaLobbyTemplateObject2015(
    const std::string &input,
    bool clear_existing_startup_data,
    uint32 extra_startup_account_id,
    std::string &output)
{
    output.clear();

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

        if (clear_existing_startup_data && field_number == 2u && wire_type == 2u) {
            uint64 startup_type = 0;
            if (GBE_ExtractProtoFieldUint64(
                    reinterpret_cast<const uint8 *>(input.data()) + value_offset,
                    value_size,
                    GBE_FindProtoField(reinterpret_cast<const uint8 *>(input.data()) + value_offset, value_size, 1u),
                    startup_type)
                && startup_type == GBE_kDotaLobbyAdditionalAccountData)
                continue;
        }

        output.append(input.data() + field_offset, field_end - field_offset);
    }

    return GBE_AppendDotaLobbyAdditionalStartupAccountMessage(output, extra_startup_account_id);
}
bool GBE_RewriteDotaLobbyTemplateObject2014(const std::string &input, const std::string &player_name, std::string &output)
{
    output.clear();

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

        if (field_number == 1u && wire_type == 2u) {
            std::string rewritten_member;
            size_t member_offset = 0;
            while (member_offset < value_size) {
                uint32 member_field = 0;
                uint32 member_wire = 0;
                size_t member_field_offset = 0;
                size_t member_value_offset = 0;
                size_t member_value_size = 0;
                size_t member_field_end = 0;
                if (!GBE_ReadNextProtoField(
                        reinterpret_cast<const uint8 *>(input.data()) + value_offset,
                        value_size,
                        member_offset,
                        member_field,
                        member_wire,
                        member_field_offset,
                        member_value_offset,
                        member_value_size,
                        member_field_end))
                    return false;

                if (member_field == 1u && member_wire == 2u) {
                    GBE_AppendProtoBytesField(rewritten_member, 1u, player_name);
                    continue;
                }

                rewritten_member.append(input.data() + value_offset + member_field_offset, member_field_end - member_field_offset);
            }

            GBE_AppendProtoBytesField(output, 1u, rewritten_member);
            continue;
        }

        output.append(input.data() + field_offset, field_end - field_offset);
    }

    return true;
}
bool GBE_RewriteDotaLobbyTemplateObject2016(
    const std::string &input,
    uint32 account_id,
    uint64 steam_id,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    bool force_connected_leaver_state,
    std::string &output)
{
    (void)owner_team;
    (void)owner_slot;
    (void)owner_hero_id;
    (void)force_connected_leaver_state;

    output.clear();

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

        if (field_number == 1u && wire_type == 2u) {
            std::string rewritten_member;
            if (!GBE_RewriteDotaServerStaticLobbyMemberObject(
                    std::string(input.data() + value_offset, value_size),
                    account_id,
                    steam_id,
                    rewritten_member))
                return false;

            GBE_GC_DebugLog(
                "GC_DOTA_PATCH",
                "2016 server static member rewrite synced steam_id input_layout=%s output_layout=%s input_summary={%s} output_summary={%s}",
                GBE_FormatProtoFieldLayoutSummary(std::string(input.data() + value_offset, value_size)).c_str(),
                GBE_FormatProtoFieldLayoutSummary(rewritten_member).c_str(),
                GBE_FormatDotaServerStaticLobbyMemberSummary(std::string(input.data() + value_offset, value_size)).c_str(),
                GBE_FormatDotaServerStaticLobbyMemberSummary(rewritten_member).c_str()
            );

            GBE_AppendProtoBytesField(output, 1u, rewritten_member);
            continue;
        }

        output.append(input.data() + field_offset, field_end - field_offset);
    }

    return true;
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
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    bool rewrite_runtime_fields,
    uint32 lobby_state,
    uint32 lobby_game_state,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
    const std::string &player_name,
    const std::string &room_name,
    uint32 game_mode,
    uint32 server_region,
    bool lan,
    const std::string &lan_host_ping_location,
    bool allow_cheats,
    bool fill_with_bots,
    bool allow_spectating,
    uint32 visibility,
    uint32 bot_difficulty_radiant,
    uint32 bot_difficulty_dire,
    uint64 bot_radiant,
    uint64 bot_dire,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    bool rewrite_2015,
    uint32 extra_startup_account_id,
    const std::string &pass_key)
{
    (void)account_id;

    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    const size_t body_offset = sizeof(hdr) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > message.size())
        return false;

    const std::string body = message.substr(body_offset);
    std::string rewritten_body;
    const uint32 scratch_startup_account_id = rewrite_2015 ? extra_startup_account_id : 0u;

    std::string object_2015;
    std::string object_2016;
    std::string object_2004;
    std::string object_2014;
    GBE_BuildDotaPracticeLobbySOObjectData(
        steam_id,
        lobby_id,
        lobby_state,
        lobby_game_state,
        server_id,
        match_id,
        game_start_time,
        connect,
        player_name,
        room_name,
        game_mode,
        server_region,
        lan,
        lan_host_ping_location,
        allow_cheats,
        fill_with_bots,
        allow_spectating,
        visibility,
        bot_difficulty_radiant,
        bot_difficulty_dire,
        bot_radiant,
        bot_dire,
        owner_team,
        owner_slot,
        owner_hero_id,
        members,
        false,
        0u,
        std::string(),
        std::string(),
        std::string(),
        pass_key,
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
bool GBE_ExtractWrappedClientFromGCPayload(
    const std::string &wrapped_message,
    uint32 expected_inner_emsg,
    std::string &inner_payload)
{
    inner_payload.clear();
    if (wrapped_message.size() < 8u)
        return false;

    const uint8 *bytes = reinterpret_cast<const uint8 *>(wrapped_message.data());
    uint32 outer_raw_emsg = 0;
    uint32 outer_header_length = 0;
    std::memcpy(&outer_raw_emsg, bytes, sizeof(outer_raw_emsg));
    std::memcpy(&outer_header_length, bytes + sizeof(outer_raw_emsg), sizeof(outer_header_length));

    if (GBE_GC_MaskedEMsg(outer_raw_emsg) != GBE_kEMsgClientFromGC)
        return false;

    const size_t outer_body_offset = 8u + outer_header_length;
    if (outer_body_offset > wrapped_message.size())
        return false;

    const uint8 *outer_body = bytes + outer_body_offset;
    const size_t outer_body_size = wrapped_message.size() - outer_body_offset;
    const GBE_ProtoFieldView payload_field = GBE_FindProtoField(outer_body, outer_body_size, 3u);
    if (!payload_field.found || payload_field.wire_type != 2u || payload_field.value_size < 8u)
        return false;

    inner_payload.assign(
        reinterpret_cast<const char *>(outer_body + payload_field.value_offset),
        payload_field.value_size
    );

    uint32 inner_raw_emsg = 0;
    std::memcpy(&inner_raw_emsg, inner_payload.data(), sizeof(inner_raw_emsg));
    return expected_inner_emsg == 0u || GBE_GC_MaskedEMsg(inner_raw_emsg) == expected_inner_emsg;
}
bool GBE_PatchDotaPracticeLobbyLaunchTemplate(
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
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
    const std::string &player_name,
    const std::string &room_name,
    uint32 game_mode,
    uint32 server_region,
    bool lan,
    const std::string &lan_host_ping_location,
    bool allow_cheats,
    bool fill_with_bots,
    bool allow_spectating,
    uint32 visibility,
    uint32 bot_difficulty_radiant,
    uint32 bot_difficulty_dire,
    uint64 bot_radiant,
    uint64 bot_dire,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    const std::string &pass_key,
    uint32 lobby_state,
    uint32 lobby_game_state,
    bool rewrite_2015,
    uint32 extra_startup_account_id,
    std::string &message)
{
    if (!wrapped_template_hex)
        return false;

    std::string wrapped_message;
    if (!GBE_DecodeHexString(wrapped_template_hex, wrapped_message))
        return false;

    std::string inner_payload;
    if (!GBE_ExtractWrappedClientFromGCPayload(wrapped_message, GBE_kDotaPracticeLobbyDetailsUpdate, inner_payload))
        return false;

    if (!GBE_PatchDotaPracticeLobbyLaunchTemplate(
            inner_payload,
            account_id,
            steam_id,
            lobby_id,
            server_id,
            match_id,
            game_start_time,
            connect,
            true,
            true,
            true,
            stage_note))
        return false;

    if (!GBE_PatchDotaPracticeLobbyCacheSubscribedTemplateState(
            inner_payload,
            account_id,
            steam_id,
            lobby_id,
            true,
            lobby_state,
            lobby_game_state,
            server_id,
            match_id,
            game_start_time,
            connect,
            player_name,
            room_name,
            game_mode,
            server_region,
            lan,
            lan_host_ping_location,
            allow_cheats,
            fill_with_bots,
            allow_spectating,
            visibility,
            bot_difficulty_radiant,
            bot_difficulty_dire,
            bot_radiant,
            bot_dire,
            owner_team,
            owner_slot,
            owner_hero_id,
            std::vector<GBE_DotaLobbyMemberState>(),
            rewrite_2015,
            extra_startup_account_id,
            pass_key))
        return false;

    message.swap(inner_payload);
    return GBE_ForceDotaLobbyUpdateOwnerSOID(message, lobby_id);
}
bool GBE_BuildDotaPracticeLobbyLaunchPeripheralMessage(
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
bool GBE_ExtractWrappedDotaDirectContext(const void *pubData, uint32 cubData, GBE_DotaWrappedDirectContext &context)
{
    context = {};

    if (!pubData || cubData < 8)
        return false;

    const uint8 *bytes = reinterpret_cast<const uint8 *>(pubData);
    uint32 outer_raw_emsg = 0;
    uint32 outer_header_length = 0;
    std::memcpy(&outer_raw_emsg, bytes, sizeof(outer_raw_emsg));
    std::memcpy(&outer_header_length, bytes + sizeof(outer_raw_emsg), sizeof(outer_header_length));

    if (GBE_GC_MaskedEMsg(outer_raw_emsg) != GBE_kEMsgClientToGC)
        return false;

    const size_t outer_header_offset = 8;
    const size_t outer_body_offset = outer_header_offset + outer_header_length;
    if (outer_body_offset > cubData)
        return false;

    const uint8 *outer_header = bytes + outer_header_offset;
    const uint8 *outer_body = bytes + outer_body_offset;
    const size_t outer_body_size = cubData - outer_body_offset;

    GBE_ProtoFieldView outer_session_field = GBE_FindProtoField(outer_header, outer_header_length, 2);
    if (!outer_session_field.found)
        return false;

    context.outer_session_field_raw.assign(
        reinterpret_cast<const char *>(outer_header + outer_session_field.value_offset),
        outer_session_field.value_size
    );

    GBE_ProtoFieldView payload_field = GBE_FindProtoField(outer_body, outer_body_size, 3);
    if (!payload_field.found || payload_field.wire_type != 2 || payload_field.value_size < 8)
        return false;

    const uint8 *payload = outer_body + payload_field.value_offset;
    uint32 inner_raw_emsg = 0;
    uint32 inner_header_length = 0;
    std::memcpy(&inner_raw_emsg, payload, sizeof(inner_raw_emsg));
    std::memcpy(&inner_header_length, payload + sizeof(inner_raw_emsg), sizeof(inner_header_length));

    const size_t inner_header_offset = 8;
    const size_t inner_body_offset = inner_header_offset + inner_header_length;
    if (inner_body_offset > payload_field.value_size)
        return false;

    const uint8 *inner_header = payload + inner_header_offset;
    context.inner_emsg = GBE_GC_MaskedEMsg(inner_raw_emsg);

    context.inner_body_raw.assign(
        reinterpret_cast<const char *>(payload + inner_body_offset),
        payload_field.value_size - inner_body_offset
    );

    GBE_ProtoFieldView request_job_field = GBE_FindProtoField(inner_header, inner_header_length, 10);
    if (!request_job_field.found)
        request_job_field = GBE_FindProtoField(inner_header, inner_header_length, 11);

    uint64 request_job_id = 0;
    if (GBE_ExtractProtoFieldUint64(inner_header, inner_header_length, request_job_field, request_job_id)) {
        context.request_job_id = request_job_id;
        context.has_request_job = true;
    }

    context.valid = true;
    return true;
}
bool GBE_BuildWrappedDotaReplayMessage(const std::string &inner_payload, const std::string &outer_session_field_raw, uint64 steam_id, std::string &message)
{
    if (inner_payload.size() < sizeof(uint32))
        return false;

    uint32 inner_emsg_flagged = 0;
    std::memcpy(&inner_emsg_flagged, inner_payload.data(), sizeof(inner_emsg_flagged));

    std::string outer_body;
    GBE_AppendProtoVarIntField(outer_body, 1, GBE_kDotaAppId);
    GBE_AppendProtoVarIntField(outer_body, 2, inner_emsg_flagged);
    GBE_AppendProtoBytesField(outer_body, 3, inner_payload);

    std::string outer_header;
    GBE_AppendProtoFixed64Field(outer_header, 1, steam_id);
    GBE_AppendVarUint64(outer_header, (static_cast<uint64>(2) << 3) | 0u);
    outer_header.append(outer_session_field_raw);

    message.clear();
    GBE_AppendLittleEndian32(message, GBE_kEMsgClientFromGC | GBE_kProtoMask);
    GBE_AppendLittleEndian32(message, static_cast<uint32>(outer_header.size()));
    message.append(outer_header);
    message.append(outer_body);
    return true;
}
bool GBE_BuildDotaZeroHeaderPayload(uint32 emsg, const std::string &body, std::string &message)
{
    message.clear();
    GBE_AppendLittleEndian32(message, emsg | GBE_kProtoMask);
    GBE_AppendLittleEndian32(message, 0u);
    message.append(body);
    return true;
}
bool GBE_BuildDotaJobReplyPayload(uint32 emsg, uint64 request_job_id, const std::string &body, std::string &message)
{
    message.clear();
    GBE_AppendLittleEndian32(message, emsg | GBE_kProtoMask);
    GBE_AppendLittleEndian32(message, 9u);
    message.push_back(static_cast<char>(0x59));
    message.resize(17u);
    std::memcpy(message.data() + 9, &request_job_id, sizeof(request_job_id));
    message.append(body);
    return true;
}
bool GBE_BuildDotaJobReplyOrZeroHeaderPayload(uint32 emsg, bool has_request_job, uint64 request_job_id, const std::string &body, std::string &message)
{
    if (has_request_job)
        return GBE_BuildDotaJobReplyPayload(emsg, request_job_id, body, message);

    return GBE_BuildDotaZeroHeaderPayload(emsg, body, message);
}
bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplayFromWrappedTemplate(
    const char *wrapped_template_hex,
    const char *template_note,
    bool require_lobby_identifiers,
    bool rewrite_runtime_fields,
    bool force_lobby_owner_soid,
    bool rewrite_2015,
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    uint32 lobby_state,
    uint32 lobby_game_state,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
    const std::string &player_name,
    const std::string &room_name,
    uint32 game_mode,
    uint32 server_region,
    bool lan,
    const std::string &lan_host_ping_location,
    bool allow_cheats,
    bool fill_with_bots,
    bool allow_spectating,
    uint32 visibility,
    uint32 bot_difficulty_radiant,
    uint32 bot_difficulty_dire,
    uint64 bot_radiant,
    uint64 bot_dire,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    const std::string &pass_key,
    uint32 extra_startup_account_id,
    std::string &message)
{
    std::string wrapped_message;
    if (!wrapped_template_hex || !GBE_DecodeHexString(wrapped_template_hex, wrapped_message)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache template decode failed note=%s has_template=%u", template_note ? template_note : "unknown", wrapped_template_hex ? 1u : 0u);
        return false;
    }

    if (!GBE_PatchDotaTemplateIdentifiers(
            wrapped_message,
            account_id,
            steam_id,
            true,
            true,
            GBE_kDotaPracticeLobbyLaunch,
            GBE_kDotaCacheSubscribed,
            0,
            template_note ? template_note : "practice lobby launch cache template")) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache template identifier patch failed note=%s", template_note ? template_note : "unknown");
        return false;
    }

    if (!GBE_ExtractWrappedClientFromGCPayload(wrapped_message, GBE_kDotaCacheSubscribed, message)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache template inner extraction failed note=%s wrapped_size=%zu", template_note ? template_note : "unknown", wrapped_message.size());
        return false;
    }

    if (require_lobby_identifiers) {
        if (!GBE_PatchDotaLobbyTemplateIdentifiers(message, account_id, steam_id, lobby_id)) {
            GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache required lobby identifier patch failed note=%s lobby_id=%llu", template_note ? template_note : "unknown", static_cast<unsigned long long>(lobby_id));
            return false;
        }
    } else {
        if (!GBE_PatchDotaLobbyTemplateIdentifiersIfPresent(message, steam_id, lobby_id)) {
            GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache optional lobby identifier patch failed note=%s lobby_id=%llu", template_note ? template_note : "unknown", static_cast<unsigned long long>(lobby_id));
            return false;
        }
    }

    if (!rewrite_runtime_fields) {
        if (!force_lobby_owner_soid)
            return true;

        return GBE_ForceDotaLobbyCacheOwnerSOID(message, lobby_id);
    }

    if (!GBE_PatchDotaPracticeLobbyCacheSubscribedTemplateState(
        message,
        account_id,
        steam_id,
        lobby_id,
        rewrite_runtime_fields,
        lobby_state,
        lobby_game_state,
        server_id,
        match_id,
        game_start_time,
        connect,
        player_name,
        room_name,
        game_mode,
        server_region,
        lan,
        lan_host_ping_location,
        allow_cheats,
        fill_with_bots,
        allow_spectating,
        visibility,
        bot_difficulty_radiant,
        bot_difficulty_dire,
        bot_radiant,
        bot_dire,
        owner_team,
        owner_slot,
        owner_hero_id,
        std::vector<GBE_DotaLobbyMemberState>(),
        rewrite_2015,
        extra_startup_account_id,
        pass_key)) {
        GBE_GC_DebugLog(
            "GC_DOTA_SYNC",
            "launch cache runtime state patch failed note=%s lobby_id=%llu state=%u game_state=%u server_id=%llu match_id=%llu body_size=%zu",
            template_note ? template_note : "unknown",
            static_cast<unsigned long long>(lobby_id),
            lobby_state,
            lobby_game_state,
            static_cast<unsigned long long>(server_id),
            static_cast<unsigned long long>(match_id),
            message.size());
        return false;
    }

    if (!GBE_ForceDotaLobbyCacheOwnerSOID(message, lobby_id)) {
        GBE_GC_DebugLog("GC_DOTA_SYNC", "launch cache owner soid patch failed note=%s lobby_id=%llu body_size=%zu", template_note ? template_note : "unknown", static_cast<unsigned long long>(lobby_id), message.size());
        return false;
    }

    return true;
}
bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedPreludeTemplateReplay(
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    std::string &message)
{
    return GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplayFromWrappedTemplate(
        GBE_kDotaPracticeLobbyLaunchCacheSubscribedPreludeHex,
        "practice lobby launch prelude cache template",
        false,
        false,
        false,
        false,
        account_id,
        steam_id,
        lobby_id,
        0u,
        0u,
        0ull,
        0ull,
        0u,
        std::string(),
        std::string(),
        std::string(),
        0u,
        0u,
        false,
        std::string(),
        false,
        false,
        false,
        0u,
        0u,
        0u,
        0ull,
        0ull,
        0u,
        0u,
        0u,
        std::string(),
        0u,
        message);
}
bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedLargePreludeTemplateReplay(
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    std::string &message)
{
    return GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplayFromWrappedTemplate(
        GBE_kDotaPracticeLobbyLaunchCacheSubscribedLargePreludeHex,
        "practice lobby launch large prelude cache template",
        false,
        false,
        false,
        false,
        account_id,
        steam_id,
        lobby_id,
        0u,
        0u,
        0ull,
        0ull,
        0u,
        std::string(),
        std::string(),
        std::string(),
        0u,
        0u,
        false,
        std::string(),
        false,
        false,
        false,
        0u,
        0u,
        0u,
        0ull,
        0ull,
        0u,
        0u,
        0u,
        std::string(),
        0u,
        message);
}
bool GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplay(
    uint32 account_id,
    uint64 steam_id,
    uint64 lobby_id,
    uint32 lobby_state,
    uint32 lobby_game_state,
    uint64 server_id,
    uint64 match_id,
    uint32 game_start_time,
    const std::string &connect,
    const std::string &player_name,
    const std::string &room_name,
    uint32 game_mode,
    uint32 server_region,
    bool lan,
    const std::string &lan_host_ping_location,
    bool allow_cheats,
    bool fill_with_bots,
    bool allow_spectating,
    uint32 visibility,
    uint32 bot_difficulty_radiant,
    uint32 bot_difficulty_dire,
    uint64 bot_radiant,
    uint64 bot_dire,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    const std::string &pass_key,
    uint32 extra_startup_account_id,
    std::string &message)
{
    (void)extra_startup_account_id;

    return GBE_BuildDotaPracticeLobbyLaunchCacheSubscribedTemplateReplayFromWrappedTemplate(
        GBE_kDotaPracticeLobbyLaunchCacheSubscribedOfficialHex,
        "practice lobby launch official cache template",
        false,
        true,
        true,
        false,
        account_id,
        steam_id,
        lobby_id,
        lobby_state,
        lobby_game_state,
        server_id,
        match_id,
        game_start_time,
        connect,
        player_name,
        room_name,
        game_mode,
        server_region,
        lan,
        lan_host_ping_location,
        allow_cheats,
        fill_with_bots,
        allow_spectating,
        visibility,
        bot_difficulty_radiant,
        bot_difficulty_dire,
        bot_radiant,
        bot_dire,
        owner_team,
        owner_slot,
        owner_hero_id,
        pass_key,
        extra_startup_account_id,
        message);
}
