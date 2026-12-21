#include "dota2/dota_so_proto_builders.h"
#include "dota2/dota_capture_templates.h"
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
#include <tf2/base_gcmessages.pb.h>
#include <tf2/econ_gcmessages.pb.h>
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

bool GBE_BuildDotaLobbyAdditionalStartupAccountDataPayload(uint32 account_id, std::string &payload)
{
    payload.clear();
    if (account_id == 0)
        return true;

    GBE_AppendProtoVarIntField(payload, 1u, account_id);

    // CMsgLobbyPlayerPlusSubscriptionData (field 2) - mark as Plus subscriber
    // Contains repeated HeroBadge entries; empty is valid (no hero badges yet).
    std::string plus_data;
    GBE_AppendProtoBytesField(payload, 2u, plus_data);

    return true;
}

bool GBE_AppendDotaLobbyAdditionalStartupAccountMessage(std::string &object_2015, uint32 account_id)
{
    if (account_id == 0)
        return true;

    std::string startup_payload;
    if (!GBE_BuildDotaLobbyAdditionalStartupAccountDataPayload(account_id, startup_payload))
        return false;

    std::string startup_message;
    GBE_AppendProtoVarIntField(startup_message, 1u, GBE_kDotaLobbyAdditionalAccountData);
    GBE_AppendProtoBytesField(startup_message, 2u, startup_payload);
    GBE_AppendProtoBytesField(object_2015, 2u, startup_message);
    return true;
}

std::string GBE_BuildDotaLobbyTeamDetailsPayload(bool is_home_team)
{
    std::string team_details;
    // Keep scratch-built 2004.field17 structurally non-empty so prelaunch
    // updates do not collapse official team-details/completion state.
    GBE_AppendProtoVarIntField(team_details, 8u, 0u);
    GBE_AppendProtoVarIntField(team_details, 17u, is_home_team ? 1u : 0u);
    return team_details;
}

void GBE_BuildDotaStaticLobbyObject2014(const std::string &player_name, const std::vector<GBE_DotaLobbyMemberState> &members, std::string &object_2014)
{
    object_2014.clear();

    const size_t member_count = std::max<size_t>(members.size(), 1u);
    for (size_t i = 0; i < member_count; ++i) {
        std::string name_entry;
        GBE_AppendProtoBytesField(name_entry, 1u, i == 0 ? player_name : std::string());
        GBE_AppendProtoVarIntField(name_entry, 2u, 0u);
        GBE_AppendProtoBytesField(object_2014, 1u, name_entry);
    }
}

bool GBE_BuildDotaServerLobbyObject2015(size_t member_count, uint32 extra_startup_account_id, std::string &object_2015)
{
    object_2015.clear();

    // CSODOTAServerLobbyMember is empty, but official SO payloads keep this
    // repeated field aligned with the visible lobby member count.
    const size_t effective_member_count = std::max<size_t>(member_count, 1u);
    for (size_t i = 0; i < effective_member_count; ++i)
        GBE_AppendProtoBytesField(object_2015, 1u, std::string());
    return GBE_AppendDotaLobbyAdditionalStartupAccountMessage(object_2015, extra_startup_account_id);
}

void GBE_AppendDotaLobbyEventPeriodicResource(
    std::string &account_points,
    uint32 periodic_resource_id,
    uint32 remaining,
    uint32 max)
{
    std::string resource;
    GBE_AppendProtoVarIntField(resource, 1u, periodic_resource_id);
    GBE_AppendProtoVarIntField(resource, 2u, remaining);
    GBE_AppendProtoVarIntField(resource, 3u, max);
    GBE_AppendProtoBytesField(account_points, 31u, resource);
}

void GBE_AppendDotaLobbyEventAccountPoints(
    std::string &event_points,
    uint32 account_id,
    uint32 normal_points,
    uint32 premium_points,
    bool owned,
    uint32 event_level,
    bool include_periodic_resources)
{
    std::string account_points;
    GBE_AppendProtoVarIntField(account_points, 1u, account_id);
    GBE_AppendProtoVarIntField(account_points, 2u, normal_points);
    GBE_AppendProtoVarIntField(account_points, 3u, premium_points);
    GBE_AppendProtoVarIntField(account_points, 4u, owned ? 1u : 0u);
    GBE_AppendProtoVarIntField(account_points, 7u, event_level);
    GBE_AppendProtoVarIntField(account_points, 12u, 0u);
    GBE_AppendProtoVarIntField(account_points, 26u, 0u);
    GBE_AppendProtoVarIntField(account_points, 27u, 0u);
    GBE_AppendProtoVarIntField(account_points, 28u, 0u);
    if (include_periodic_resources) {
        GBE_AppendDotaLobbyEventPeriodicResource(account_points, 15u, 10u, 10u);
        GBE_AppendDotaLobbyEventPeriodicResource(account_points, 28u, 1000u, 1000u);
    }

    GBE_AppendProtoBytesField(event_points, 2u, account_points);
}

void GBE_AppendDotaLobbyEventPoints(
    std::string &object_2016,
    uint32 event_id,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    uint32 owner_account_id,
    uint32 normal_points,
    uint32 premium_points,
    bool owner_owned,
    bool non_owner_owned,
    uint32 event_level,
    bool include_periodic_resources)
{
    std::string event_points;
    GBE_AppendProtoVarIntField(event_points, 1u, event_id);
    for (const GBE_DotaLobbyMemberState &member : members) {
        if (member.steam_id == 0ull)
            continue;
        const uint32 member_account_id = member.account_id != 0u ? member.account_id : CSteamID((uint64)member.steam_id).GetAccountID();
        if (member_account_id == 0u)
            continue;
        GBE_AppendDotaLobbyEventAccountPoints(
            event_points,
            member_account_id,
            normal_points,
            premium_points,
            member_account_id == owner_account_id ? owner_owned : non_owner_owned,
            event_level,
            include_periodic_resources);
    }
    GBE_AppendProtoBytesField(object_2016, 3u, event_points);
}

void GBE_BuildDotaServerStaticLobbyObject2016(uint32 account_id, uint64 steam_id, uint32 game_mode, std::string &object_2016)
{
    std::vector<GBE_DotaLobbyMemberState> members;
    GBE_DotaLobbyMemberState owner{};
    owner.steam_id = steam_id;
    owner.account_id = account_id;
    members.push_back(owner);
    GBE_BuildDotaServerStaticLobbyObject2016(account_id, steam_id, game_mode, members, object_2016);
}

void GBE_BuildDotaServerStaticLobbyObject2016(
    uint32 account_id,
    uint64 steam_id,
    uint32 game_mode,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    std::string &object_2016)
{
    object_2016.clear();

    std::vector<GBE_DotaLobbyMemberState> effective_members = members;
    if (effective_members.empty()) {
        GBE_DotaLobbyMemberState owner{};
        owner.steam_id = steam_id;
        owner.account_id = account_id;
        effective_members.push_back(owner);
    }

    bool wrote_owner_event_points = false;
    bool include_event_points = false;
    for (const GBE_DotaLobbyMemberState &member : effective_members) {
        const uint64 member_steam_id = member.steam_id;
        if (member_steam_id == 0ull) {
            GBE_AppendProtoBytesField(object_2016, 1u, std::string(1u, '\0'));
            continue;
        }

        if (member.connected)
            include_event_points = true;

        const uint32 member_account_id = member.account_id != 0u ? member.account_id : CSteamID((uint64)member_steam_id).GetAccountID();

        std::string member_bytes;
        GBE_AppendProtoFixed64Field(member_bytes, 1u, member_steam_id);
        GBE_AppendProtoVarIntField(member_bytes, 9u, 0u);
        GBE_AppendProtoVarIntField(member_bytes, 11u, 1u); // is_plus_subscriber = true
        GBE_AppendProtoFixed64Field(member_bytes, 12u, 0ull);
        GBE_AppendProtoVarIntField(member_bytes, 13u, 0u);
        if (game_mode != 2u && member.connected)
            GBE_AppendProtoFixed32Field(member_bytes, 16u, 0u);
        for (size_t i = 0; i < 4; ++i)
            GBE_AppendProtoVarIntField(member_bytes, 19u, 0u);
        GBE_AppendProtoBytesField(object_2016, 1u, member_bytes);

        if (!wrote_owner_event_points && member_account_id == account_id)
            wrote_owner_event_points = true;
    }

    if (account_id != 0u)
        wrote_owner_event_points = true;

    GBE_AppendProtoFixed32Field(object_2016, 2u, 0u);

    if (include_event_points && account_id != 0u && wrote_owner_event_points) {
        // Declare ownership for all known Dota 2 event/Battle Pass IDs so that
        // world items (creep skins, tower skins, weather, etc.) bound to any
        // historical event are not marked "Unavailable" by the client.
        // Known event IDs span from ~7 (TI4) through ~56 (TI 2024+).
        // We iterate a wide range and mark all as owned with a reasonable level.
        for (uint32 eid = 7; eid <= 60; eid++) {
            bool include_periodic = (eid == 19u); // only TI7 gets periodic resources
            GBE_AppendDotaLobbyEventPoints(object_2016, eid, effective_members, account_id, 1000u, 0u, true, true, 1u, include_periodic);
        }
    }
}

void GBE_BuildDotaLobbyMemberObject2004(const GBE_DotaLobbyMemberState &member, uint32 lobby_state, uint32 lobby_game_state, std::string &member_state)
{
    member_state.clear();
    if (member.steam_id == 0ull) {
        member_state.assign(1u, '\0');
        return;
    }

    GBE_AppendProtoFixed64Field(member_state, 1u, member.steam_id);
    if (member.hero_id != 0u)
        GBE_AppendProtoVarIntField(member_state, 2u, member.hero_id);
    GBE_AppendProtoVarIntField(member_state, 3u, member.team);
    if (member.slot != 0u)
        GBE_AppendProtoVarIntField(member_state, 7u, member.slot);

    // Leaver status (field 16):
    // Pre-game (lobby UI/setup): Real GC always writes field 16 = 1 for all members,
    //   which Dota uses to determine member presence/color in the lobby chat panel.
    // In-game (state=RUN, game_state>=1): field 16 is only written for disconnected
    //   members (value=1=DISCONNECTED); connected members omit it entirely.
    uint32 effective_leaver = member.leaver_status;
    if (effective_leaver == 0u && !member.connected && lobby_state == 2u && lobby_game_state >= 1u)
        effective_leaver = 1u; // DOTA_LEAVER_DISCONNECTED
    if (effective_leaver != 0u) {
        GBE_AppendProtoVarIntField(member_state, 16u, effective_leaver);
        if (lobby_state == 2u && lobby_game_state >= 1u)
            GBE_AppendProtoVarIntField(member_state, 28u, 0u);
    } else if (lobby_state != 2u || lobby_game_state < 1u) {
        // Pre-game: write field 16 = 1 to match real GC behavior
        GBE_AppendProtoVarIntField(member_state, 16u, 1u);
    }
}

std::vector<GBE_DotaLobbyMemberState> GBE_BuildDotaLobbyMembers(
    uint64 owner_steam_id,
    uint32 owner_account_id,
    uint32 owner_team,
    uint32 owner_slot,
    uint32 owner_hero_id,
    bool owner_connected,
    const std::vector<GBE_DotaLobbyMemberState> &members)
{
    std::vector<GBE_DotaLobbyMemberState> result;

    auto append_or_update = [&result](GBE_DotaLobbyMemberState member) {
        if (member.steam_id == 0ull) {
            result.push_back(member);
            return;
        }
        if (member.account_id == 0u)
            member.account_id = CSteamID((uint64)member.steam_id).GetAccountID();
        for (GBE_DotaLobbyMemberState &existing : result) {
            if (existing.steam_id == member.steam_id) {
                existing = member;
                return;
            }
        }
        result.push_back(member);
    };

    bool has_owner = false;
    for (const GBE_DotaLobbyMemberState &member : members) {
        if (member.steam_id == owner_steam_id) {
            has_owner = true;
            break;
        }
    }

    if (!has_owner) {
        GBE_DotaLobbyMemberState owner{};
        owner.steam_id = owner_steam_id;
        owner.account_id = owner_account_id;
        owner.team = owner_team;
        owner.slot = owner_slot;
        owner.hero_id = owner_hero_id;
        owner.connected = owner_connected;
        append_or_update(owner);
    }

    for (GBE_DotaLobbyMemberState member : members) {
        if (member.steam_id == owner_steam_id) {
            member.account_id = owner_account_id;
            member.team = owner_team;
            member.slot = owner_slot;
            member.hero_id = owner_hero_id;
            member.connected = owner_connected;
        } else if (member.team == GBE_kDotaTeamPlayerPool) {
            member.slot = 0u;
        }
        append_or_update(member);
    }

    return result;
}

bool GBE_DotaLobbyMembersEqual(
    const std::vector<GBE_DotaLobbyMemberState> &left,
    const std::vector<GBE_DotaLobbyMemberState> &right)
{
    if (left.size() != right.size())
        return false;

    for (size_t i = 0; i < left.size(); ++i) {
        if (left[i].steam_id != right[i].steam_id ||
                left[i].account_id != right[i].account_id ||
                left[i].team != right[i].team ||
                left[i].slot != right[i].slot ||
                left[i].hero_id != right[i].hero_id ||
                left[i].connected != right[i].connected)
            return false;
    }

    return true;
}

bool GBE_DotaLobbyMembersContainSteamId(const std::vector<GBE_DotaLobbyMemberState> &members, uint64 steam_id)
{
    if (steam_id == 0ull)
        return false;

    for (const GBE_DotaLobbyMemberState &member : members) {
        if (member.steam_id == steam_id)
            return true;
    }

    return false;
}

bool GBE_FindDotaLobbyMemberIndex(const std::vector<GBE_DotaLobbyMemberState> &members, uint64 steam_id, size_t &index)
{
    if (steam_id == 0ull)
        return false;

    for (size_t i = 0; i < members.size(); ++i) {
        if (members[i].steam_id == steam_id) {
            index = i;
            return true;
        }
    }

    return false;
}

void GBE_PreserveDotaLobbyOwnerTransferSlots(
    std::vector<GBE_DotaLobbyMemberState> &members,
    const std::vector<GBE_DotaLobbyMemberState> &previous_members,
    uint64 previous_owner_steam_id,
    uint64 new_owner_steam_id)
{
    if (previous_owner_steam_id == 0ull || new_owner_steam_id == 0ull || previous_owner_steam_id == new_owner_steam_id)
        return;

    size_t previous_owner_index = 0;
    size_t previous_new_owner_index = 0;
    if (!GBE_FindDotaLobbyMemberIndex(previous_members, previous_owner_steam_id, previous_owner_index) ||
            !GBE_FindDotaLobbyMemberIndex(previous_members, new_owner_steam_id, previous_new_owner_index))
        return;

    size_t current_new_owner_index = 0;
    if (!GBE_FindDotaLobbyMemberIndex(members, new_owner_steam_id, current_new_owner_index))
        return;

    const GBE_DotaLobbyMemberState new_owner = members[current_new_owner_index];
    std::vector<GBE_DotaLobbyMemberState> reordered(std::max(previous_members.size(), previous_new_owner_index + 1));
    std::vector<bool> occupied(reordered.size(), false);

    if (previous_owner_index < reordered.size()) {
        reordered[previous_owner_index] = GBE_DotaLobbyMemberState{};
        occupied[previous_owner_index] = true;
    }

    reordered[previous_new_owner_index] = new_owner;
    occupied[previous_new_owner_index] = true;

    for (const GBE_DotaLobbyMemberState &member : members) {
        if (member.steam_id == 0ull || member.steam_id == new_owner_steam_id || member.steam_id == previous_owner_steam_id)
            continue;

        size_t previous_index = 0;
        if (GBE_FindDotaLobbyMemberIndex(previous_members, member.steam_id, previous_index)) {
            if (previous_index >= reordered.size()) {
                reordered.resize(previous_index + 1);
                occupied.resize(previous_index + 1, false);
            }
            if (!occupied[previous_index]) {
                reordered[previous_index] = member;
                occupied[previous_index] = true;
                continue;
            }
        }

        reordered.push_back(member);
        occupied.push_back(true);
    }

    while (!reordered.empty() && reordered.back().steam_id == 0ull)
        reordered.pop_back();

    members = reordered;
}

void GBE_UpsertDotaLobbyMember(std::vector<GBE_DotaLobbyMemberState> &members, const GBE_DotaLobbyMemberState &member)
{
    if (member.steam_id == 0ull)
        return;

    for (GBE_DotaLobbyMemberState &existing : members) {
        if (existing.steam_id == member.steam_id) {
            existing = member;
            return;
        }
    }

    members.push_back(member);
}

bool GBE_IsDotaPracticeLobbyPrelaunchState(uint64 server_id, uint64 match_id, uint32 game_start_time, const std::string &connect)
{
    return server_id == 0ull && match_id == 0ull && game_start_time == 0u && connect.empty();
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

bool GBE_RewriteDotaAccountBoundObjectData(const std::string &input, int type_id, uint32 account_id, std::string &output)
{
    std::string account_output;
    account_output.clear();
    bool saw_account_id = false;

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
            saw_account_id = true;
            GBE_AppendProtoVarIntField(account_output, 1u, account_id);
            continue;
        }

        account_output.append(input.data() + field_offset, field_end - field_offset);
    }

    if (!saw_account_id)
        GBE_AppendProtoVarIntField(account_output, 1u, account_id);

    if (type_id == 2012) {
        // CSODOTAGameAccountPlus: activate Dota Plus subscription.
        // Keep only field 1 (account_id), rebuild all other fields with active values.
        std::string plus_output;
        size_t ao_offset = 0;
        while (ao_offset < account_output.size()) {
            uint32 fn = 0, wt = 0;
            size_t fo = 0, vo = 0, vs = 0, fe = 0;
            if (!GBE_ReadNextProtoField(
                    reinterpret_cast<const uint8 *>(account_output.data()),
                    account_output.size(), ao_offset, fn, wt, fo, vo, vs, fe))
                return false;
            if (fn == 1u) {
                plus_output.append(account_output.data() + fo, fe - fo);
            }
            // Skip all other fields; we rebuild them below.
        }
        GBE_AppendProtoVarIntField(plus_output, 2u, GBE_kDotaPlusOriginalStartDate);
        GBE_AppendProtoVarIntField(plus_output, 3u, GBE_kDotaPlusFlags);
        GBE_AppendProtoVarIntField(plus_output, 4u, GBE_kDotaPlusStatusActive);
        GBE_AppendProtoVarIntField(plus_output, 5u, 0u);
        GBE_AppendProtoVarIntField(plus_output, 6u, 0u);
        GBE_AppendProtoFixed32Field(plus_output, 7u, 1893456000u); // 2030-01-01
        GBE_AppendProtoFixed64Field(plus_output, 8u, 0ull);
        output.swap(plus_output);
        return true;
    }

    if (type_id != 2002) {
        output.swap(account_output);
        return true;
    }

    bool rewrote_conduct_score = false;
    std::string conduct_output;
    if (!GBE_RewriteProtoVarIntFields(account_output, { 72u }, GBE_kDotaConductScore, conduct_output, &rewrote_conduct_score))
        return false;
    if (!rewrote_conduct_score)
        GBE_AppendProtoVarIntField(conduct_output, 72u, GBE_kDotaConductScore);

    // Clear ban/disable/restriction fields from the welcome account SO;
    // stale donor timestamps cause Dota to show restriction popups.
    // NOTE: field 69 (account_flags) must NOT be cleared -- the client checks
    // bit 0/1 to determine if the account is verified; zeroing it triggers
    // the "unable to verify" (VAC) popup and blocks lobby invite acceptance.
    // Fields cleared:
    //   18  low_priority_until_date
    //   20  prevent_text_chat_until_date
    //   21  prevent_voice_until_date
    //   38  account_disabled_until_date
    //   39  account_disabled_count
    //   41  match_disabled_until_date
    //   42  match_disabled_count
    //   48  low_priority_games_remaining
    //   86  prevent_public_text_chat_until_date
    //   89  ranked_matchmaking_ban_until_date
    //  105  custom_game_disabled_until_date
    //  122  prevent_new_player_chat_until_date
    return GBE_RewriteProtoVarIntFields(conduct_output, { 18u, 20u, 21u, 38u, 39u, 41u, 42u, 48u, 86u, 89u, 105u, 122u }, 0u, output, nullptr);
}

bool GBE_PatchDotaWelcomeAccountObjects(std::string &inner_body, uint32 account_id)
{
    std::string rewritten_body;
    int patched_object_count = 0;
    size_t offset = 0;
    while (offset < inner_body.size()) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(inner_body.data()),
                inner_body.size(),
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return false;

        if (field_number != 3u || wire_type != 2u) {
            rewritten_body.append(inner_body.data() + field_offset, field_end - field_offset);
            continue;
        }

        CMsgSOCacheSubscribed cache;
        if (!cache.ParseFromArray(inner_body.data() + value_offset, static_cast<int>(value_size)))
            return false;

        int cache_patch_count = 0;
        for (int object_index = 0; object_index < cache.objects_size(); ++object_index) {
            auto *object = cache.mutable_objects(object_index);
            const int type_id = object->type_id();
            if (type_id != 2002 && type_id != 2012)
                continue;

            for (int data_index = 0; data_index < object->object_data_size(); ++data_index) {
                std::string rewritten_object;
                if (!GBE_RewriteDotaAccountBoundObjectData(object->object_data(data_index), type_id, account_id, rewritten_object))
                    return false;

                object->set_object_data(data_index, rewritten_object);
                ++patched_object_count;
                ++cache_patch_count;
            }
        }

        if (cache_patch_count != 0) {
            GBE_AppendProtoBytesField(rewritten_body, 3u, cache.SerializeAsString());
            continue;
        }

        rewritten_body.append(inner_body.data() + field_offset, field_end - field_offset);
    }

    if (patched_object_count != 0) {
        inner_body.swap(rewritten_body);
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "patched welcome account-bound objects count=%d account_id=%u", patched_object_count, account_id);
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

GBE_Dota7034RequestShape GBE_ParseDota7034RequestShape(const uint8 *data, size_t size)
{
    GBE_Dota7034RequestShape shape{};
    if (!data || size == 0)
        return shape;

    GBE_ProtoFieldView view = GBE_FindProtoField(data, size, 2u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.game_state))
        shape.has_game_state = true;

    view = GBE_FindProtoField(data, size, 8u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.send_reason))
        shape.has_send_reason = true;

    view = GBE_FindProtoField(data, size, 6u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.first_blood_happened))
        shape.has_first_blood_happened = true;

    view = GBE_FindProtoField(data, size, 11u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.radiant_kills))
        shape.has_radiant_kills = true;

    view = GBE_FindProtoField(data, size, 12u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.dire_kills))
        shape.has_dire_kills = true;

    view = GBE_FindProtoField(data, size, 14u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.radiant_lead))
        shape.has_radiant_lead = true;

    view = GBE_FindProtoField(data, size, 15u);
    if (GBE_ExtractProtoFieldUint32(data, size, view, shape.building_state))
        shape.has_building_state = true;

    std::string connected_player_raw;
    if (GBE_ExtractProtoFieldBytes(data, size, GBE_FindProtoField(data, size, 1u), connected_player_raw) && !connected_player_raw.empty()) {
        shape.has_connected_player = true;

        const uint8 *player_data = reinterpret_cast<const uint8 *>(connected_player_raw.data());
        const size_t player_size = connected_player_raw.size();
        uint64 connected_steam_id = 0;
        if (GBE_ExtractProtoFieldUint64(player_data, player_size, GBE_FindProtoField(player_data, player_size, 1u), connected_steam_id)) {
            shape.connected_steam_id = connected_steam_id;
            shape.has_connected_steam_id = true;
        }

        uint32 connected_hero_id = 0;
        if (GBE_ExtractProtoFieldUint32(player_data, player_size, GBE_FindProtoField(player_data, player_size, 2u), connected_hero_id)) {
            shape.connected_hero_id = connected_hero_id;
            shape.has_connected_hero_id = true;
        }
    }

    std::string disconnected_player_raw;
    if (GBE_ExtractProtoFieldBytes(data, size, GBE_FindProtoField(data, size, 7u), disconnected_player_raw) && !disconnected_player_raw.empty()) {
        shape.has_disconnected_player = true;

        const uint8 *player_data = reinterpret_cast<const uint8 *>(disconnected_player_raw.data());
        const size_t player_size = disconnected_player_raw.size();
        uint64 disconnected_steam_id = 0;
        if (GBE_ExtractProtoFieldUint64(player_data, player_size, GBE_FindProtoField(player_data, player_size, 1u), disconnected_steam_id)) {
            shape.disconnected_steam_id = disconnected_steam_id;
            shape.has_disconnected_steam_id = true;
        }

        std::string leaver_state_raw;
        if (GBE_ExtractProtoFieldBytes(player_data, player_size, GBE_FindProtoField(player_data, player_size, 3u), leaver_state_raw) && !leaver_state_raw.empty()) {
            const uint8 *leaver_state_data = reinterpret_cast<const uint8 *>(leaver_state_raw.data());
            const size_t leaver_state_size = leaver_state_raw.size();
            if (GBE_ExtractProtoFieldUint32(leaver_state_data, leaver_state_size, GBE_FindProtoField(leaver_state_data, leaver_state_size, 1u), shape.disconnected_lobby_state))
                shape.has_disconnected_lobby_state = true;
            if (GBE_ExtractProtoFieldUint32(leaver_state_data, leaver_state_size, GBE_FindProtoField(leaver_state_data, leaver_state_size, 2u), shape.disconnected_game_state))
                shape.has_disconnected_game_state = true;
        }
    }

    std::string draft_raw;
    if (GBE_ExtractProtoFieldBytes(data, size, GBE_FindProtoField(data, size, 16u), draft_raw) && !draft_raw.empty()) {
        shape.has_draft = true;

        const uint8 *draft_data = reinterpret_cast<const uint8 *>(draft_raw.data());
        const size_t draft_size = draft_raw.size();
        uint64 draft_steam_id = 0;
        if (GBE_ExtractProtoFieldUint64(draft_data, draft_size, GBE_FindProtoField(draft_data, draft_size, 1u), draft_steam_id)) {
            shape.draft_steam_id = draft_steam_id;
            shape.has_draft_steam_id = true;
        }

        uint32 draft_team = 0;
        if (GBE_ExtractProtoFieldUint32(draft_data, draft_size, GBE_FindProtoField(draft_data, draft_size, 2u), draft_team)) {
            shape.draft_team = draft_team;
            shape.has_draft_team = true;
        }

        uint32 draft_team_slot = 0;
        if (GBE_ExtractProtoFieldUint32(draft_data, draft_size, GBE_FindProtoField(draft_data, draft_size, 3u), draft_team_slot)) {
            shape.draft_team_slot = draft_team_slot;
            shape.has_draft_team_slot = true;
        }
    }

    return shape;
}

std::string GBE_BuildDota7034LeaverStatePayload(uint32 lobby_state, uint32 game_state)
{
    std::string leaver_state;
    GBE_AppendProtoVarIntField(leaver_state, 1u, lobby_state);
    GBE_AppendProtoVarIntField(leaver_state, 2u, game_state);
    GBE_AppendProtoVarIntField(leaver_state, 3u, 0u);
    GBE_AppendProtoVarIntField(leaver_state, 4u, 0u);
    GBE_AppendProtoVarIntField(leaver_state, 5u, 0u);
    GBE_AppendProtoVarIntField(leaver_state, 6u, 0u);
    return leaver_state;
}

GBE_DotaEmptyRequestShape GBE_ParseDotaEmptyRequestShape(const uint8 *data, size_t size)
{
    GBE_DotaEmptyRequestShape shape{};
    shape.valid = true;
    if (!data || size == 0)
        return shape;

    size_t offset = 0;
    while (offset < size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(data, size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end)) {
            shape.valid = false;
            break;
        }
        ++shape.field_count;
    }

    return shape;
}

GBE_DotaRankRequestShape GBE_ParseDotaRankRequestShape(const uint8 *data, size_t size)
{
    GBE_DotaRankRequestShape shape{};
    shape.valid = true;
    if (!data || size == 0)
        return shape;

    size_t offset = 0;
    while (offset < size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(data, size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end)) {
            shape.valid = false;
            break;
        }

        ++shape.field_count;
        if (field_number == 1u) {
            GBE_ProtoFieldView view{ true, field_number, wire_type, value_offset, value_size };
            if (GBE_ExtractProtoFieldUint32(data, size, view, shape.rank_type))
                shape.has_rank_type = true;
        }
    }

    return shape;
}

bool GBE_IsDotaRankTypeSupported(uint32 rank_type)
{
    switch (rank_type) {
        case 1u:
        case 2u:
        case 3u:
        case 4u:
        case 5u:
        case 6u:
        case 100u:
        case 101u:
            return true;
        default:
            return false;
    }
}

bool GBE_IsDotaDireTeam(uint32 team)
{
    return team == GBE_kDotaTeamBadGuys || team == 3u;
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

void GBE_PopulateDotaPracticeLobbyDetailsFromProto(
    const gamecoordinator::dota::CMsgPracticeLobbySetDetails &proto,
    GBE_DotaPracticeLobbyDetailsRequest &request)
{
    request = {};
    if (proto.has_lobby_id()) {
        request.has_lobby_id = true;
        request.lobby_id = proto.lobby_id();
    }
    if (proto.has_game_name()) {
        request.has_room_name = true;
        request.room_name = proto.game_name();
    }
    if (proto.has_server_region()) {
        request.has_server_region = true;
        request.server_region = proto.server_region();
    }
    if (proto.has_lan()) {
        request.has_lan = true;
        request.lan = proto.lan();
    }
    if (proto.has_lan_host_ping_location()) {
        request.has_lan_host_ping_location = true;
        request.lan_host_ping_location = proto.lan_host_ping_location();
    }
    if (proto.has_game_mode()) {
        request.has_game_mode = true;
        request.game_mode = proto.game_mode();
    }
    if (proto.has_bot_difficulty_radiant()) {
        request.has_bot_difficulty_radiant = true;
        request.bot_difficulty_radiant = proto.bot_difficulty_radiant();
    }
    if (proto.has_allow_cheats()) {
        request.has_allow_cheats = true;
        request.allow_cheats = proto.allow_cheats();
    }
    if (proto.has_fill_with_bots()) {
        request.has_fill_with_bots = true;
        request.fill_with_bots = proto.fill_with_bots();
    }
    if (proto.has_allow_spectating()) {
        request.has_allow_spectating = true;
        request.allow_spectating = proto.allow_spectating();
    }
    if (proto.has_pass_key()) {
        request.has_pass_key = true;
        request.pass_key = proto.pass_key();
    }
    if (proto.has_visibility()) {
        request.has_visibility = true;
        request.visibility = proto.visibility();
    }
    if (proto.has_bot_difficulty_dire()) {
        request.has_bot_difficulty_dire = true;
        request.bot_difficulty_dire = proto.bot_difficulty_dire();
    }
    if (proto.has_bot_radiant()) {
        request.has_bot_radiant = true;
        request.bot_radiant = proto.bot_radiant();
    }
    if (proto.has_bot_dire()) {
        request.has_bot_dire = true;
        request.bot_dire = proto.bot_dire();
    }
}

bool GBE_ParseDotaPracticeLobbySetDetailsBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyDetailsRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbySetDetails proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    GBE_PopulateDotaPracticeLobbyDetailsFromProto(proto, request);
    return request.has_lobby_id;
}

bool GBE_ParseDotaPracticeLobbySetTeamSlotBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbySetTeamSlotRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbySetTeamSlot proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    if (proto.has_team()) {
        request.has_team = true;
        request.team = proto.team();
    }
    if (proto.has_slot()) {
        request.has_slot = true;
        request.slot = proto.slot();
    }
    if (proto.has_bot_difficulty()) {
        request.has_bot_difficulty = true;
        request.bot_difficulty = proto.bot_difficulty();
    }
    return request.has_team || request.has_slot || request.has_bot_difficulty;
}

bool GBE_ParseDotaPracticeLobbyKickBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyKickRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyKick proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_account_id())
        return false;

    request.has_account_id = true;
    request.account_id = proto.account_id();
    return true;
}

bool GBE_ParseDotaPracticeLobbyCreateBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyCreateRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyCreate proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    if (proto.has_pass_key()) {
        request.has_pass_key = true;
        request.pass_key = proto.pass_key();
    }
    if (proto.has_lobby_details()) {
        GBE_PopulateDotaPracticeLobbyDetailsFromProto(proto.lobby_details(), request.lobby_details);
        request.has_lobby_details = true;
    }
    return request.has_lobby_details || request.has_pass_key;
}

bool GBE_ParseDotaPracticeLobbyJoinBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyJoinRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyJoin proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    if (proto.has_lobby_id()) {
        request.has_lobby_id = true;
        request.lobby_id = proto.lobby_id();
    }
    if (proto.has_pass_key()) {
        request.has_pass_key = true;
        request.pass_key = proto.pass_key();
    }
    return request.has_lobby_id || request.has_pass_key;
}

bool GBE_ParseDotaInviteToLobbyBody(const uint8 *body, size_t body_size, GBE_DotaInviteToLobbyRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgInviteToLobby proto;
    if (proto.ParseFromArray(body, static_cast<int>(body_size))) {
        if (proto.has_steam_id()) {
            request.has_steam_id = true;
            request.steam_id = proto.steam_id();
        }
        if (proto.has_client_version()) {
            request.has_client_version = true;
            request.client_version = proto.client_version();
        }
    }
    if (!request.has_steam_id) {
        uint64 fallback_id = 0;
        if (GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), fallback_id)) {
            request.has_steam_id = true;
            request.steam_id = fallback_id;
        }
    }
    return request.has_steam_id;
}

bool GBE_ParseDotaLobbyInviteResponseBody(const uint8 *body, size_t body_size, GBE_DotaLobbyInviteResponseRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgLobbyInviteResponse proto;
    if (proto.ParseFromArray(body, static_cast<int>(body_size))) {
        if (proto.has_lobby_id()) {
            request.has_lobby_id = true;
            request.lobby_id = proto.lobby_id();
        }
        if (proto.has_accept()) {
            request.has_accept = true;
            request.accept = proto.accept();
        }
        if (proto.has_client_version()) {
            request.has_client_version = true;
            request.client_version = proto.client_version();
        }
        if (proto.has_custom_game_crc()) {
            request.has_custom_game_crc = true;
            request.custom_game_crc = proto.custom_game_crc();
        }
        if (proto.has_custom_game_timestamp()) {
            request.has_custom_game_timestamp = true;
            request.custom_game_timestamp = proto.custom_game_timestamp();
        }
    }
    if (!request.has_lobby_id) {
        uint64 fallback_id = 0;
        if (GBE_ExtractProtoFieldUint64(body, body_size, GBE_FindProtoField(body, body_size, 1), fallback_id)) {
            request.has_lobby_id = true;
            request.lobby_id = fallback_id;
        }
    }
    return request.has_lobby_id || request.has_accept;
}

bool GBE_ParseDotaPracticeLobbyJoinBroadcastChannelBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyBroadcastChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyJoinBroadcastChannel proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel())
        return false;

    request.has_channel = true;
    request.channel = proto.channel();
    if (proto.has_preferred_description()) {
        request.has_description = true;
        request.description = proto.preferred_description();
    }
    if (proto.has_preferred_country_code()) {
        request.has_country_code = true;
        request.country_code = proto.preferred_country_code();
    }
    if (proto.has_preferred_language_code()) {
        request.has_language_code = true;
        request.language_code = proto.preferred_language_code();
    }
    return true;
}

bool GBE_ParseDotaLobbyUpdateBroadcastChannelInfoBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyBroadcastChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgDOTABroadcastChannelUpdate proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel())
        return false;

    request.has_channel = true;
    request.channel = proto.channel();
    if (proto.has_country_code()) {
        request.has_country_code = true;
        request.country_code = proto.country_code();
    }
    if (proto.has_description()) {
        request.has_description = true;
        request.description = proto.description();
    }
    if (proto.has_language_code()) {
        request.has_language_code = true;
        request.language_code = proto.language_code();
    }
    return true;
}

bool GBE_ParseDotaPracticeLobbyCloseBroadcastChannelBody(const uint8 *body, size_t body_size, GBE_DotaPracticeLobbyBroadcastChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgPracticeLobbyCloseBroadcastChannel proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel())
        return false;

    request.has_channel = true;
    request.channel = proto.channel();
    return true;
}

bool GBE_ParseDotaJoinChatChannelBody(const uint8 *body, size_t body_size, GBE_DotaJoinChatChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgDOTAJoinChatChannel proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel_name())
        return false;

    request.has_channel_name = true;
    request.channel_name = proto.channel_name();
    if (proto.has_channel_type()) {
        request.has_channel_type = true;
        request.channel_type = proto.channel_type();
    }
    return true;
}

bool GBE_ParseDotaLeaveChatChannelBody(const uint8 *body, size_t body_size, GBE_DotaLeaveChatChannelRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgDOTALeaveChatChannel proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)) || !proto.has_channel_id())
        return false;

    request.has_channel_id = true;
    request.channel_id = proto.channel_id();
    return true;
}

bool GBE_ParseDotaChatMessageBody(const uint8 *body, size_t body_size, GBE_DotaChatMessageRequest &request)
{
    request = {};
    if (!body || body_size == 0)
        return false;

    gamecoordinator::dota::CMsgDOTAChatMessage proto;
    if (!proto.ParseFromArray(body, static_cast<int>(body_size)))
        return false;

    if (proto.has_account_id()) {
        request.has_account_id = true;
        request.account_id = proto.account_id();
    }
    if (proto.has_channel_id()) {
        request.has_channel_id = true;
        request.channel_id = proto.channel_id();
    }
    if (proto.has_persona_name()) {
        request.has_persona_name = true;
        request.persona_name = proto.persona_name();
    }
    if (proto.has_text()) {
        request.has_text = true;
        request.text = proto.text();
    }
    return request.has_channel_id && request.has_text;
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
                const uint32 member_count = GBE_CountProtoRepeatedBytesField(object_data, 1u);
                std::string first_member;
                if (!GBE_ExtractProtoFieldBytes(
                        reinterpret_cast<const uint8 *>(object_data.data()),
                        object_data.size(),
                        GBE_FindProtoField(reinterpret_cast<const uint8 *>(object_data.data()), object_data.size(), 1u),
                        first_member)) {
                    first_member.clear();
                }

                GBE_GC_DebugLog(
                    tag,
                    "%s object[%d] data[%d] type=2014 member_count=%u",
                    label ? label : "dota_cache_subscribed_summary",
                    object_index,
                    data_index,
                    member_count
                );
                if (!first_member.empty()) {
                    GBE_GC_DebugLog(
                        tag,
                        "%s object[%d] data[%d] type=2014 member[0]{%s}",
                        label ? label : "dota_cache_subscribed_summary",
                        object_index,
                        data_index,
                        GBE_FormatDotaStaticLobbyMemberSummary(first_member).c_str()
                    );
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

uint64 GBE_GenerateDotaLobbyId()
{
    std::random_device device;
    std::mt19937_64 generator(
        (static_cast<uint64>(device()) << 32) ^
        static_cast<uint64>(std::chrono::high_resolution_clock::now().time_since_epoch().count())
    );

    for (int attempt = 0; attempt < 64; ++attempt) {
        const uint64 candidate = (generator() & 0x00FFFFFFFFFFFFFFull) | 0x0002000000000000ull;
        std::vector<uint8> encoded;
        if (candidate != 0 && GBE_EncodeVarUint64WithExpectedSize(candidate, GBE_kOldDotaLobbyIdVarint.size(), encoded))
            return candidate;
    }

    return 29799760111995806ull;
}

uint64 GBE_ParseUint64OrZero(const char *text)
{
    if (!text || !*text)
        return 0;

    char *end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (!end || *end != '\0')
        return 0;
    return static_cast<uint64>(value);
}

uint32 GBE_ParseUint32OrZero(const char *text)
{
    const uint64 value = GBE_ParseUint64OrZero(text);
    if (value > UINT32_MAX)
        return 0;
    return static_cast<uint32>(value);
}

uint64 GBE_GenerateDotaChatChannelId()
{
    std::random_device device;
    std::mt19937_64 generator(
        (static_cast<uint64>(device()) << 32) ^
        static_cast<uint64>(std::chrono::high_resolution_clock::now().time_since_epoch().count())
    );

    const uint64 candidate = 0x62E000ull + (generator() & 0x0000000000000FFFull);
    return candidate != 0 ? candidate : 0x62E638ull;
}

uint64 GBE_GenerateDotaPostGameChatChannelId()
{
    std::random_device device;
    std::mt19937_64 generator(
        (static_cast<uint64>(device()) << 32) ^
        static_cast<uint64>(std::chrono::high_resolution_clock::now().time_since_epoch().count())
    );

    const uint64 candidate = 0x62F000ull + (generator() & 0x0000000000000FFFull);
    return candidate != 0 ? candidate : 0x62FEB8ull;
}

uint64 GBE_GenerateDotaMatchId()
{
    std::random_device device;
    std::mt19937_64 generator(
        (static_cast<uint64>(device()) << 32) ^
        static_cast<uint64>(std::chrono::high_resolution_clock::now().time_since_epoch().count())
    );

    for (int attempt = 0; attempt < 128; ++attempt) {
        const uint64 candidate = 0x100000000ull + (generator() & 0x00000003FFFFFFFFull);
        std::vector<uint8> encoded;
        if (candidate != 0 && GBE_EncodeVarUint64WithExpectedSize(candidate, GBE_kOldDotaPracticeLobbyMatchIdVarint.size(), encoded))
            return candidate;
    }

    return 8781757536ull;
}

uint64 GBE_GenerateDotaSOChangeVersion(uint64 lobby_id, uint64 owner_id)
{
    static std::atomic<uint64> so_change_sequence{0};

    const uint64 sequence = so_change_sequence.fetch_add(1, std::memory_order_relaxed) + 1u;
    const uint64 owner_component = owner_id & 0xFFull;
    const uint64 version = lobby_id + 2781515ull + (sequence << 16) + owner_component;
    return version != 0 ? version : sequence;
}

uint64 GBE_GenerateDotaLobbyInviteGid(uint64 lobby_id, uint64 invitee_steam_id, uint64 &cache_version)
{
    cache_version = GBE_GenerateDotaSOChangeVersion(lobby_id, invitee_steam_id);
    return cache_version > 2ull ? cache_version - 2ull : cache_version;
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

bool GBE_BuildDotaPracticeLobbyResponsePayload(uint64 request_job_id, std::string &message)
{
    message.assign(reinterpret_cast<const char *>(GBE_kDotaPracticeLobbyResponseTemplate), sizeof(GBE_kDotaPracticeLobbyResponseTemplate));
    if (message.size() != sizeof(GBE_kDotaPracticeLobbyResponseTemplate) || message.size() < 17)
        return false;

    message[8] = static_cast<char>(0x59);
    std::memcpy(message.data() + 9, &request_job_id, sizeof(request_job_id));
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

std::string GBE_BuildDotaPracticeLobbyListEntryBody(
    uint64 lobby_id,
    uint32 account_id,
    const std::string &player_name,
    const std::string &room_name,
    uint32 game_mode,
    uint32 server_region,
    bool requires_pass_key,
    uint32 player_count,
    uint32 max_player_count,
    const std::string &lan_host_ping_location)
{
    std::string member;
    GBE_AppendProtoVarIntField(member, 1u, account_id);
    GBE_AppendProtoBytesField(member, 2u, player_name);

    std::string entry;
    GBE_AppendProtoVarIntField(entry, 1u, lobby_id);
    GBE_AppendProtoBytesField(entry, 5u, member);
    GBE_AppendProtoVarIntField(entry, 6u, requires_pass_key ? 1u : 0u);
    GBE_AppendProtoVarIntField(entry, 7u, account_id);
    GBE_AppendProtoBytesField(entry, 10u, room_name.empty() ? std::string("Lobby") : room_name);
    GBE_AppendProtoVarIntField(entry, 12u, game_mode);
    GBE_AppendProtoVarIntField(entry, 13u, 1u);
    GBE_AppendProtoVarIntField(entry, 14u, player_count == 0u ? 1u : player_count);
    GBE_AppendProtoVarIntField(entry, 16u, max_player_count == 0u ? 10u : max_player_count);
    GBE_AppendProtoVarIntField(entry, 17u, server_region);
    if (!lan_host_ping_location.empty())
        GBE_AppendProtoBytesField(entry, 20u, lan_host_ping_location);
    GBE_AppendProtoVarIntField(entry, 21u, 1u);
    GBE_AppendProtoVarIntField(entry, 22u, 0u);
    return entry;
}

bool GBE_BuildDotaLobbyListResponsePayload(const std::string &entry, bool include_entry, std::string &message)
{
    std::string body;
    GBE_AppendProtoFixed64Field(body, 11u, UINT64_MAX);
    if (include_entry)
        GBE_AppendProtoBytesField(body, 1u, entry);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaLobbyListResponse, body, message);
}

bool GBE_BuildDotaLobbyListResponsePayload(const std::vector<std::string> &entries, std::string &message)
{
    std::string body;
    GBE_AppendProtoFixed64Field(body, 11u, UINT64_MAX);
    for (const std::string &entry : entries)
        GBE_AppendProtoBytesField(body, 1u, entry);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaLobbyListResponse, body, message);
}

bool GBE_BuildDotaFriendPracticeLobbyListResponsePayload(const std::string &entry, bool include_entry, std::string &message)
{
    std::string body;
    if (include_entry)
        GBE_AppendProtoBytesField(body, 1u, entry);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaFriendPracticeLobbyListResponse, body, message);
}

bool GBE_BuildDotaFriendPracticeLobbyListResponsePayload(const std::vector<std::string> &entries, std::string &message)
{
    std::string body;
    for (const std::string &entry : entries)
        GBE_AppendProtoBytesField(body, 1u, entry);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaFriendPracticeLobbyListResponse, body, message);
}

bool GBE_BuildDotaPracticeLobbyJoinResponsePayload(bool has_request_job, uint64 request_job_id, uint32 result, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, result);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaPracticeLobbyJoinResponse, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDotaInvitationCreatedPayload(uint64 group_id, uint64 steam_id, bool user_offline, std::string &message)
{
    std::string body;
    if (group_id != 0)
        GBE_AppendProtoVarIntField(body, 1u, group_id);
    if (steam_id != 0)
        GBE_AppendProtoFixed64Field(body, 2u, steam_id);
    GBE_AppendProtoVarIntField(body, 3u, user_offline ? 1u : 0u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kGCInvitationCreated, body, message);
}

bool GBE_BuildDotaLobbyInviteCacheSubscribedPayload(
    uint64 lobby_id,
    uint64 inviter_steam_id,
    uint64 invitee_steam_id,
    const std::string &inviter_name,
    const std::vector<std::pair<uint64, std::string>> &members,
    std::string &message)
{
    if (lobby_id == 0 || inviter_steam_id == 0 || invitee_steam_id == 0)
        return false;

    gamecoordinator::dota::CSODOTALobbyInvite invite_proto;
    invite_proto.set_group_id(lobby_id);
    invite_proto.set_sender_id(inviter_steam_id);
    invite_proto.set_sender_name(inviter_name.empty() ? std::string("Lobby Host") : inviter_name);

    bool added_member = false;
    for (const auto &member : members) {
        if (member.first == 0)
            continue;
        auto *member_proto = invite_proto.add_members();
        std::string member_name = member.second;
        if (member_name.empty() && member.first == inviter_steam_id)
            member_name = inviter_name;
        member_proto->set_name(member_name.empty() ? std::string("Lobby Host") : member_name);
        member_proto->set_steam_id(member.first);
        added_member = true;
    }
    if (!added_member) {
        auto *member_proto = invite_proto.add_members();
        member_proto->set_name(inviter_name.empty() ? std::string("Lobby Host") : inviter_name);
        member_proto->set_steam_id(inviter_steam_id);
    }

    uint64 cache_version = 0;
    const uint64 invite_gid = GBE_GenerateDotaLobbyInviteGid(lobby_id, invitee_steam_id, cache_version);
    invite_proto.set_custom_game_id(0u);
    invite_proto.set_invite_gid(invite_gid);
    invite_proto.set_custom_game_crc(0u);
    invite_proto.set_custom_game_timestamp(0u);

    GBE_GC_DebugLog(
        "GC_DOTA_LOBBY",
        "[LOBBY] Built 2011 lobby invite lobby_id=%llu invitee=%llu inviter=%llu invite_gid=%llu cache_version=%llu members=%zu",
        static_cast<unsigned long long>(lobby_id),
        static_cast<unsigned long long>(invitee_steam_id),
        static_cast<unsigned long long>(inviter_steam_id),
        static_cast<unsigned long long>(invite_gid),
        static_cast<unsigned long long>(cache_version),
        members.size());

    message.clear();
    {
        ProtoBufMsgHeader_t hdr{};
        hdr.m_EMsgFlagged = GBE_kDotaCacheSubscribed | GBE_kProtoMask;
        hdr.m_cubProtoBufExtHdr = 0;
        ser_var<ProtoBufMsgHeader_t>(message, hdr);
    }

    CMsgSOCacheSubscribed cache_msg;
    auto *invite_entry = cache_msg.add_objects();
    invite_entry->set_type_id(2011);
    invite_entry->add_object_data(invite_proto.SerializeAsString());
    cache_msg.set_version(cache_version);
    auto *owner_soid = cache_msg.mutable_owner_soid();
    owner_soid->set_type(4u);
    owner_soid->set_id(invitee_steam_id);
    (void)cache_msg.AppendToString(&message);
    return true;
}

bool GBE_IsDotaLobbyInviteCacheSubscribedPayload(const std::string &message)
{
    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (GBE_GC_MaskedEMsg(hdr.m_EMsgFlagged) != GBE_kDotaCacheSubscribed)
        return false;

    const size_t body_offset = sizeof(ProtoBufMsgHeader_t) + hdr.m_cubProtoBufExtHdr;
    if (body_offset > message.size())
        return false;

    CMsgSOCacheSubscribed protomsg;
    if (!protomsg.ParseFromArray(message.data() + body_offset, static_cast<int>(message.size() - body_offset)))
        return false;

    for (int object_index = 0; object_index < protomsg.objects_size(); ++object_index) {
        const auto &object = protomsg.objects(object_index);
        if (object.type_id() == 2011 && object.object_data_size() > 0)
            return true;
    }

    return false;
}

bool GBE_BuildDotaOtherJoinedChannelPayload(uint64 channel_id, const std::string &persona_name, uint64 steam_id, std::string &message)
{
    gamecoordinator::dota::CMsgDOTAOtherJoinedChatChannel proto;
    proto.set_channel_id(channel_id);
    if (!persona_name.empty())
        proto.set_persona_name(persona_name);
    proto.set_steam_id(steam_id);
    proto.set_status(0u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaOtherJoinedChannel, proto.SerializeAsString(), message);
}

bool GBE_BuildDota8728ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8728u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota8887ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8887u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota7428ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string update;
    GBE_AppendProtoVarIntField(update, 1u, 0u);

    std::string body;
    GBE_AppendProtoBytesField(body, 1u, update);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7428u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota8794ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8794u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota4524ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    const float upload_rate_modifier = 1.0f;
    uint32 upload_rate_modifier_raw = 0;
    std::memcpy(&upload_rate_modifier_raw, &upload_rate_modifier, sizeof(upload_rate_modifier_raw));

    std::string body;
    GBE_AppendProtoFixed32Field(body, 1u, upload_rate_modifier_raw);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(4524u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDotaGameMatchSignOutPermissionResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaGameMatchSignOutPermissionResponse, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDotaGameMatchSignOutResponsePayload(uint64 match_id, uint32 duration, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    if (match_id != 0)
        GBE_AppendProtoVarIntField(body, 1u, match_id);
    GBE_AppendProtoFixed32Field(body, 2u, static_cast<uint32>(std::time(nullptr)));
    GBE_AppendProtoVarIntField(body, 5u, 0u);
    GBE_AppendProtoFixed32Field(body, 7u, 0u);

    std::string signout_summary;
    GBE_AppendProtoVarIntField(signout_summary, 1u, duration);
    GBE_AppendProtoBytesField(body, 8u, signout_summary);

    std::string zero_summary;
    GBE_AppendProtoVarIntField(zero_summary, 1u, 0u);
    GBE_AppendProtoBytesField(body, 9u, zero_summary);
    GBE_AppendProtoBytesField(body, 10u, zero_summary);
    GBE_AppendProtoBytesField(body, 14u, zero_summary);
    GBE_AppendProtoBytesField(body, 15u, zero_summary);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaGameMatchSignOutResponse, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDotaSubmitPlayerReportResponseV2Payload(const uint8 *request_body, size_t request_body_size, bool has_request_job, uint64 request_job_id, std::string &message)
{
    uint64 target_account_id = 0;
    GBE_ExtractProtoFieldUint64(request_body, request_body_size, GBE_FindProtoField(request_body, request_body_size, 1u), target_account_id);

    std::string body;
    if (target_account_id != 0)
        GBE_AppendProtoVarIntField(body, 1u, target_account_id);

    size_t offset = 0;
    while (offset < request_body_size) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(request_body, request_body_size, offset, field_number, wire_type, field_offset, value_offset, value_size, field_end))
            break;
        if (field_number == 2u && wire_type == 0) {
            GBE_ProtoFieldView reason_field{};
            reason_field.found = true;
            reason_field.field_number = field_number;
            reason_field.wire_type = wire_type;
            reason_field.value_offset = value_offset;
            reason_field.value_size = value_size;
            uint64 reason = 0;
            if (GBE_ExtractProtoFieldUint64(request_body, request_body_size, reason_field, reason))
                GBE_AppendProtoVarIntField(body, 2u, reason);
        }
        offset = field_end;
    }

    GBE_AppendProtoVarIntField(body, 5u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(GBE_kDotaSubmitPlayerReportResponseV2, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota7388MinimalResponsePayload(uint32 event_id, uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message)
{
    // Reply with owned=true and a reasonable event level so that
    // items bound to any event/Battle Pass are not marked "Unavailable".
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1000u);       // total_points
    GBE_AppendProtoVarIntField(body, 2u, 0u);           // total_premium_points
    GBE_AppendProtoVarIntField(body, 3u, event_id);     // event_id
    GBE_AppendProtoVarIntField(body, 4u, 1000u);        // points / event_level
    GBE_AppendProtoVarIntField(body, 5u, 0u);           // premium_points
    GBE_AppendProtoVarIntField(body, 7u, account_id);   // account_id
    GBE_AppendProtoVarIntField(body, 8u, 1u);           // owned = true
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7388u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota7535ResponsePayload(uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, account_id);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7535u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota2582LookupAccountNameResponsePayload(uint32 account_id, const std::string &account_name, bool has_request_job, uint64 request_job_id, std::string &message)
{
    gamecoordinator::dota::CMsgClientToGCLookupAccountNameResponse proto;
    proto.set_account_id(account_id);
    proto.set_account_name(account_name);
    return GBE_BuildDotaJobReplyPayload(2582u, has_request_job ? request_job_id : UINT64_MAX, proto.SerializeAsString(), message);
}

bool GBE_BuildDota7504ResponsePayload(uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string emoticon_access;
    GBE_AppendProtoVarIntField(emoticon_access, 1u, account_id);

    std::string body;
    GBE_AppendProtoBytesField(body, 1u, emoticon_access);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7504u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota8096ResponsePayload(uint32 account_id, bool has_request_job, uint64 request_job_id, std::string &message)
{
    gamecoordinator::dota::CMsgPlayerConductScorecard proto;
    proto.set_account_id(account_id);
    proto.set_raw_behavior_score(GBE_kDotaConductScore);
    proto.set_old_raw_behavior_score(GBE_kDotaConductScore);
    proto.set_behavior_rating(0u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8096u, has_request_job, request_job_id, proto.SerializeAsString(), message);
}

bool GBE_BuildDota8801ResponsePayload(bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8801u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota8880ResponsePayload(const GBE_DotaRankRequestShape &request_shape, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    const uint32 result = (!request_shape.valid || !request_shape.has_rank_type || !GBE_IsDotaRankTypeSupported(request_shape.rank_type)) ? 2u : 0u;
    GBE_AppendProtoVarIntField(body, 1u, result);
    GBE_AppendProtoVarIntField(body, 2u, 0u);
    GBE_AppendProtoVarIntField(body, 3u, 0u);
    GBE_AppendProtoVarIntField(body, 4u, 0u);
    GBE_AppendProtoVarIntField(body, 5u, 0u);
    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(8880u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota7451BatchPlayerResourcesResponsePayload(const std::vector<uint32> &account_ids, bool has_request_job, uint64 request_job_id, std::string &message)
{
    std::string body;
    for (uint32 account_id : account_ids) {
        std::string result;
        GBE_AppendProtoVarIntField(result, 1u, account_id);
        GBE_AppendProtoVarIntField(result, 6u, 0u);
        GBE_AppendProtoVarIntField(result, 9u, GBE_kDotaBehaviorLevel);
        GBE_AppendProtoVarIntField(result, 10u, GBE_kDotaBehaviorLevel);
        GBE_AppendProtoVarIntField(result, 14u, GBE_kDotaConductScore);
        GBE_AppendProtoVarIntField(result, 15u, GBE_kDotaConductScore);
        GBE_AppendProtoBytesField(body, 6u, result);
    }

    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7451u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDota7034ConnectedPlayersResponsePayload(
    uint64 steam_id,
    uint32 lobby_state,
    uint32 game_state,
    uint32 owner_team,
    uint32 owner_slot,
    const std::vector<GBE_DotaLobbyMemberState> &members,
    const GBE_Dota7034RequestShape &request_shape,
    bool has_request_job,
    uint64 request_job_id,
    std::string &message)
{
    const std::string leaver_state = GBE_BuildDota7034LeaverStatePayload(lobby_state, game_state);
    const bool include_draft = (lobby_state >= 2u && game_state >= 2u);
    std::vector<uint64> connected_steam_ids;
    std::vector<uint64> disconnected_steam_ids;

    std::string body;

    auto append_connected_player = [&](uint64 player_steam_id, uint32 hero_id, uint32 team, uint32 slot) {
        if (player_steam_id == 0ull || std::find(connected_steam_ids.begin(), connected_steam_ids.end(), player_steam_id) != connected_steam_ids.end())
            return;

        std::string player;
        GBE_AppendProtoFixed64Field(player, 1u, player_steam_id);
        if (request_shape.has_connected_steam_id && request_shape.connected_steam_id == player_steam_id && request_shape.has_connected_hero_id && request_shape.connected_hero_id != 0u)
            GBE_AppendProtoVarIntField(player, 2u, request_shape.connected_hero_id);
        else if (hero_id != 0u)
            GBE_AppendProtoVarIntField(player, 2u, hero_id);
        GBE_AppendProtoBytesField(player, 3u, leaver_state);
        GBE_AppendProtoVarIntField(player, 4u, 0u);
        GBE_AppendProtoBytesField(body, 1u, player);
        connected_steam_ids.push_back(player_steam_id);

        if (include_draft) {
            std::string draft;
            GBE_AppendProtoFixed64Field(draft, 1u, player_steam_id);
            GBE_AppendProtoVarIntField(draft, 2u, team);
            GBE_AppendProtoVarIntField(draft, 3u, slot > 0u ? (slot - 1u) : 0u);
            GBE_AppendProtoBytesField(body, 16u, draft);
        }
    };

    auto append_disconnected_player = [&](uint64 player_steam_id, uint32 disconnected_lobby_state, uint32 disconnected_game_state) {
        if (player_steam_id == 0ull || std::find(disconnected_steam_ids.begin(), disconnected_steam_ids.end(), player_steam_id) != disconnected_steam_ids.end())
            return;

        std::string disconnected_player;
        GBE_AppendProtoFixed64Field(disconnected_player, 1u, player_steam_id);
        GBE_AppendProtoBytesField(disconnected_player, 3u, GBE_BuildDota7034LeaverStatePayload(disconnected_lobby_state, disconnected_game_state));
        GBE_AppendProtoVarIntField(disconnected_player, 4u, 0u);
        GBE_AppendProtoBytesField(body, 7u, disconnected_player);
        disconnected_steam_ids.push_back(player_steam_id);
    };

    if (request_shape.has_connected_player || request_shape.has_disconnected_player) {
        if (request_shape.has_connected_steam_id && request_shape.connected_steam_id != 0ull) {
            uint32 hero_id = 0u;
            uint32 team = owner_team;
            uint32 slot = owner_slot;
            for (const GBE_DotaLobbyMemberState &member : members) {
                if (member.steam_id == request_shape.connected_steam_id) {
                    hero_id = member.hero_id;
                    team = member.team;
                    slot = member.slot;
                    break;
                }
            }
            append_connected_player(request_shape.connected_steam_id, hero_id, team, slot);
        }

        if (request_shape.has_disconnected_steam_id && request_shape.disconnected_steam_id != 0ull) {
            const uint32 disconnected_lobby_state = request_shape.has_disconnected_lobby_state ? request_shape.disconnected_lobby_state : lobby_state;
            const uint32 disconnected_game_state = request_shape.has_disconnected_game_state ? request_shape.disconnected_game_state : game_state;
            append_disconnected_player(request_shape.disconnected_steam_id, disconnected_lobby_state, disconnected_game_state);
        }
    } else {
        append_connected_player(steam_id, 0u, owner_team, owner_slot);
        for (const GBE_DotaLobbyMemberState &member : members) {
            if (member.steam_id == 0ull || member.steam_id == steam_id)
                continue;

            if (member.connected)
                append_connected_player(member.steam_id, member.hero_id, member.team, member.slot);
            else
                append_disconnected_player(member.steam_id, lobby_state, game_state);
        }
    }

    GBE_AppendProtoVarIntField(body, 2u, game_state);
    if (request_shape.has_first_blood_happened)
        GBE_AppendProtoVarIntField(body, 6u, request_shape.first_blood_happened);
    GBE_AppendProtoVarIntField(body, 8u, request_shape.has_send_reason ? request_shape.send_reason : 2u);
    if (request_shape.has_radiant_kills)
        GBE_AppendProtoVarIntField(body, 11u, request_shape.radiant_kills);
    if (request_shape.has_dire_kills)
        GBE_AppendProtoVarIntField(body, 12u, request_shape.dire_kills);
    if (request_shape.has_radiant_lead)
        GBE_AppendProtoVarIntField(body, 14u, request_shape.radiant_lead);
    if (request_shape.has_building_state)
        GBE_AppendProtoVarIntField(body, 15u, request_shape.building_state);
    if (request_shape.has_disconnected_player && (!request_shape.has_disconnected_steam_id || request_shape.disconnected_steam_id == steam_id)) {
        uint32 disconnected_lobby_state = request_shape.has_disconnected_lobby_state ? request_shape.disconnected_lobby_state : lobby_state;
        uint32 disconnected_game_state = request_shape.has_disconnected_game_state ? request_shape.disconnected_game_state : game_state;
        if (disconnected_lobby_state < lobby_state)
            disconnected_lobby_state = lobby_state;
        if (disconnected_game_state < game_state)
            disconnected_game_state = game_state;

        append_disconnected_player(steam_id, disconnected_lobby_state, disconnected_game_state);
    }

    return GBE_BuildDotaJobReplyOrZeroHeaderPayload(7034u, has_request_job, request_job_id, body, message);
}

bool GBE_BuildDotaJoinChatChannelResponsePayload(
    uint64 steam_id,
    uint64 generic_lobby_id,
    uint64 channel_id,
    const std::string &channel_name,
    const std::string &player_name,
    const std::vector<GBE_DotaLobbyMemberState> &channel_members,
    uint64 owner_steam_id,
    const std::string &owner_name,
    uint32 channel_type,
    std::string &message)
{
    gamecoordinator::dota::CMsgDOTAJoinChatChannelResponse proto;
    proto.set_response(0u);
    proto.set_channel_name(channel_name);
    proto.set_channel_id(channel_id);
    proto.set_max_members(200u);

    std::vector<uint64> written_members;
    auto append_channel_member = [&](uint64 member_steam_id, const std::string &member_name) {
        if (member_steam_id == 0 || std::find(written_members.begin(), written_members.end(), member_steam_id) != written_members.end())
            return;

        const std::string effective_member_name = member_name.empty() ? std::to_string(member_steam_id) : member_name;
        auto *member = proto.add_members();
        member->set_steam_id(member_steam_id);
        member->set_persona_name(effective_member_name);
        member->set_channel_user_id(0u);
        written_members.push_back(member_steam_id);
        GBE_GC_DebugLog(
            "GC_DOTA_LOBBY",
            "[LOBBY] Added 7010 chat member channel_id=%llu steam_id=%llu persona=%s",
            static_cast<unsigned long long>(channel_id),
            static_cast<unsigned long long>(member_steam_id),
            effective_member_name.c_str()
        );
    };

    auto resolve_member_name = [&](const GBE_DotaLobbyMemberState &channel_member) -> std::string {
        if (channel_member.steam_id == steam_id)
            return player_name;
        if (channel_member.steam_id == owner_steam_id && !owner_name.empty())
            return owner_name;

        Steam_Client *steam_client = get_steam_client();
        if (steam_client && steam_client->steam_matchmaking && generic_lobby_id != 0ull) {
            CSteamID generic_lobby((uint64)generic_lobby_id);
            CSteamID member_id((uint64)channel_member.steam_id);
            if (generic_lobby.IsLobby() && member_id.IsValid()) {
                const char *generic_name = steam_client->steam_matchmaking->GetLobbyMemberData(generic_lobby, member_id, GBE_kDotaGenericLobbyMemberNameKey);
                if (generic_name && generic_name[0] != '\0')
                    return std::string(generic_name);
            }
        }

        if (steam_client && steam_client->steam_friends) {
            const char *friend_name = steam_client->steam_friends->GetFriendPersonaName(CSteamID((uint64)channel_member.steam_id));
            if (friend_name && friend_name[0] != '\0' && std::string(friend_name) != "Unknown User")
                return std::string(friend_name);
        }

        return std::to_string(channel_member.steam_id);
    };

    for (const GBE_DotaLobbyMemberState &channel_member : channel_members) {
        if (channel_member.steam_id == steam_id) {
            append_channel_member(channel_member.steam_id, player_name);
            break;
        }
    }
    append_channel_member(steam_id, player_name);

    for (const GBE_DotaLobbyMemberState &channel_member : channel_members) {
        if (channel_member.steam_id == steam_id)
            continue;
        append_channel_member(channel_member.steam_id, resolve_member_name(channel_member));
    }

    proto.set_channel_type(channel_type);
    proto.set_result(0u);
    proto.set_channel_user_id(0u);
    proto.set_special_privileges(0u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaJoinChatChannelResponse, proto.SerializeAsString(), message);
}

bool GBE_BuildDotaPostGameJoinChatChannelResponsePayload(
    uint64 steam_id,
    uint64 channel_id,
    const std::string &channel_name,
    const std::string &player_name,
    std::string &message)
{
    gamecoordinator::dota::CMsgDOTAJoinChatChannelResponse proto;
    proto.set_response(0u);
    proto.set_channel_name(channel_name);
    proto.set_channel_id(channel_id);
    proto.set_max_members(200u);

    auto *member = proto.add_members();
    member->set_steam_id(steam_id);
    member->set_persona_name(player_name);
    member->set_channel_user_id(0u);

    proto.set_channel_type(18u);
    proto.set_result(0u);
    proto.set_gc_initiated_join(true);
    proto.set_channel_user_id(0u);
    proto.set_special_privileges(0u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaJoinChatChannelResponse, proto.SerializeAsString(), message);
}

bool GBE_BuildDotaOtherLeftChannelPayload(uint64 channel_id, uint64 steam_id, std::string &message)
{
    gamecoordinator::dota::CMsgDOTAOtherLeftChatChannel proto;
    proto.set_channel_id(channel_id);
    proto.set_steam_id(steam_id);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaOtherLeftChannel, proto.SerializeAsString(), message);
}

bool GBE_BuildDotaChatMessagePayload(
    const std::string &request_body,
    const GBE_DotaChatMessageRequest &request,
    uint64 channel_id,
    uint32 account_id,
    const std::string &persona_name,
    std::string &message)
{
    (void)request;
    std::string body;
    bool saw_channel_id = false;
    bool saw_persona_name = false;

    GBE_AppendProtoVarIntField(body, 1u, account_id);

    size_t offset = 0;
    while (offset < request_body.size()) {
        uint32 field_number = 0;
        uint32 wire_type = 0;
        size_t field_offset = 0;
        size_t value_offset = 0;
        size_t value_size = 0;
        size_t field_end = 0;
        if (!GBE_ReadNextProtoField(
                reinterpret_cast<const uint8 *>(request_body.data()),
                request_body.size(),
                offset,
                field_number,
                wire_type,
                field_offset,
                value_offset,
                value_size,
                field_end))
            return false;

        if (field_number == 1u) {
            continue;
        }

        if (field_number == 2u && wire_type == 0u) {
            saw_channel_id = true;
            GBE_AppendProtoVarIntField(body, 2u, channel_id);
            continue;
        }

        if (field_number == 3u) {
            saw_persona_name = true;
            if (!persona_name.empty())
                GBE_AppendProtoBytesField(body, 3u, persona_name);
            else
                body.append(request_body.data() + field_offset, field_end - field_offset);
            continue;
        }

        body.append(request_body.data() + field_offset, field_end - field_offset);
    }

    if (!saw_channel_id)
        GBE_AppendProtoVarIntField(body, 2u, channel_id);
    if (!saw_persona_name && !persona_name.empty())
        GBE_AppendProtoBytesField(body, 3u, persona_name);

    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaChatMessage, body, message);
}

bool GBE_IsDotaOtherLeftChannelPayloadForChannel(const std::string &message, uint64 channel_id)
{
    if (message.size() < 8u)
        return false;

    const uint8 *bytes = reinterpret_cast<const uint8 *>(message.data());
    uint32 inner_emsg = 0;
    uint32 header_length = 0;
    std::memcpy(&inner_emsg, bytes, sizeof(inner_emsg));
    std::memcpy(&header_length, bytes + sizeof(inner_emsg), sizeof(header_length));
    if (GBE_GC_MaskedEMsg(inner_emsg) != GBE_kDotaOtherLeftChannel)
        return false;

    const size_t body_offset = 8u + header_length;
    if (body_offset > message.size())
        return false;

    gamecoordinator::dota::CMsgDOTAOtherLeftChatChannel proto;
    if (!proto.ParseFromArray(bytes + body_offset, static_cast<int>(message.size() - body_offset)))
        return false;
    return proto.has_channel_id() && proto.channel_id() == channel_id;
}

bool GBE_BuildDotaLobbyCacheUnsubscribedPayload(uint64 lobby_id, std::string &message)
{
    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 3u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, lobby_id);

    std::string body;
    GBE_AppendProtoBytesField(body, 2u, owner_soid);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheUnsubscribed, body, message);
}

bool GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(uint32 owner_type, uint64 owner_id, std::string &message)
{
    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, owner_type);
    GBE_AppendProtoVarIntField(owner_soid, 2u, owner_id);

    std::string body;
    GBE_AppendProtoBytesField(body, 2u, owner_soid);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheUnsubscribed, body, message);
}

bool GBE_PushDotaPlayerEquippedItemsCacheToGC(
    Steam_Game_Coordinator *target_gc,
    const CSteamID &player_steam_id,
    const std::vector<Econ_Item> &source_items,
    bool unsubscribe_first,
    const char *reason)
{
    if (!target_gc || !player_steam_id.BIndividualAccount())
        return false;

    std::vector<const Econ_Item *> equipped_items;
    for (const Econ_Item &item : source_items) {
        if (!item.equip_states.empty())
            equipped_items.push_back(&item);
    }

    if (equipped_items.empty())
        return false;

    const uint64 player_steam64 = player_steam_id.ConvertToUint64();

    if (unsubscribe_first) {
        std::string unsub_message;
        GBE_BuildDotaSOOwnerCacheUnsubscribedPayload(1u, player_steam64, unsub_message);
        target_gc->push_incoming_message(GBE_kDotaCacheUnsubscribed | GBE_kProtoMask, unsub_message);
        GBE_GC_DebugLog(
            "GC_DOTA_DIRECT",
            "pushed player CacheUnsubscribed to target GC: steam64=%llu reason=%s message_size=%zu",
            static_cast<unsigned long long>(player_steam64),
            reason ? reason : "unknown",
            unsub_message.size()
        );
    }

    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 1u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, player_steam64);

    std::string subscribed_type;
    GBE_AppendProtoVarIntField(subscribed_type, 1u, 1u);
    for (const Econ_Item *ep : equipped_items) {
        std::string serialized = target_gc->serialize_item_to_gcprotobuf(*ep, player_steam_id);
        GBE_AppendProtoBytesField(subscribed_type, 2u, serialized);
    }

    std::string cache_body;
    GBE_AppendProtoBytesField(cache_body, 2u, subscribed_type);
    GBE_AppendProtoFixed64Field(cache_body, 3u, 1ull);
    GBE_AppendProtoBytesField(cache_body, 4u, owner_soid);

    std::string cache_message;
    GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribed, cache_body, cache_message);
    target_gc->push_incoming_message(GBE_kDotaCacheSubscribed | GBE_kProtoMask, cache_message);

    GBE_GC_DebugLog(
        "GC_DOTA_DIRECT",
        "pushed player item CacheSubscribed to target GC: steam64=%llu equipped_items=%zu reason=%s message_size=%zu unsub_first=%u",
        static_cast<unsigned long long>(player_steam64),
        equipped_items.size(),
        reason ? reason : "unknown",
        cache_message.size(),
        unsubscribe_first ? 1u : 0u
    );
    return true;
}

bool GBE_BuildDotaRemoveLobbyInvitePayload(uint64 lobby_id, uint64 owner_steam_id, std::string &message)
{
    std::string invite_key;
    GBE_AppendProtoVarIntField(invite_key, 1u, lobby_id);

    std::string removed_object;
    GBE_AppendProtoVarIntField(removed_object, 1u, 2011u);
    GBE_AppendProtoBytesField(removed_object, 2u, invite_key);

    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 4u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, owner_steam_id);

    std::string body;
    GBE_AppendProtoFixed64Field(body, 3u, GBE_GenerateDotaSOChangeVersion(lobby_id, owner_steam_id));
    GBE_AppendProtoBytesField(body, 5u, removed_object);
    GBE_AppendProtoBytesField(body, 6u, owner_soid);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaPracticeLobbyDetailsUpdate, body, message);
}

bool GBE_BuildDotaLobbyCacheSubscribedUpToDatePayload(uint64 lobby_id, std::string &message)
{
    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 3u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, lobby_id);

    std::string body;
    GBE_AppendProtoBytesField(body, 2u, owner_soid);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribedUpToDate, body, message);
}

bool GBE_BuildDotaLobbyCacheSubscribedUpToDatePayload(
    uint64 lobby_id,
    bool has_version,
    uint64 version,
    bool has_service_id,
    uint32 service_id,
    const std::vector<uint32> &service_list,
    bool has_sync_version,
    uint64 sync_version,
    std::string &message)
{
    std::string owner_soid;
    GBE_AppendProtoVarIntField(owner_soid, 1u, 3u);
    GBE_AppendProtoVarIntField(owner_soid, 2u, lobby_id);

    std::string body;
    if (has_version)
        GBE_AppendProtoFixed64Field(body, 1u, version);
    GBE_AppendProtoBytesField(body, 2u, owner_soid);
    if (has_service_id)
        GBE_AppendProtoVarIntField(body, 3u, service_id);
    for (uint32 listed_service_id : service_list)
        GBE_AppendProtoVarIntField(body, 4u, listed_service_id);
    if (has_sync_version)
        GBE_AppendProtoFixed64Field(body, 5u, sync_version);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaCacheSubscribedUpToDate, body, message);
}

bool GBE_BuildDotaPracticeLobbyKickedPopupPayload(std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 1u);
    return GBE_BuildDotaZeroHeaderPayload(GBE_kDotaPopup, body, message);
}

bool GBE_BuildDotaDestroyLobbyResponsePayload(uint64 request_job_id, std::string &message)
{
    std::string body;
    GBE_AppendProtoVarIntField(body, 1u, 0u);
    return GBE_BuildDotaJobReplyPayload(GBE_kDotaDestroyLobbyResponse, request_job_id, body, message);
}

void GBE_BuildDotaPracticeLobbySOObjectData(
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
    const std::vector<GBE_DotaLobbyMemberState> &members,
    bool has_broadcast_channel,
    uint32 broadcast_channel_id,
    const std::string &broadcast_country_code,
    const std::string &broadcast_description,
    const std::string &broadcast_language_code,
    const std::string &pass_key,
    uint32 extra_startup_account_id,
    std::string &object_2015,
    std::string &object_2016,
    std::string &object_2004,
    std::string &object_2014)
{
    static const uint8 GBE_kDotaLobbyField62Value[] = { 0x08, 0xF5, 0x44, 0x12, 0x02, 0x08, 0x00 };

    const std::vector<GBE_DotaLobbyMemberState> effective_members = GBE_BuildDotaLobbyMembers(
        steam_id,
        extra_startup_account_id,
        owner_team,
        owner_slot,
        owner_hero_id,
        true,
        members);

    if (!GBE_BuildDotaServerLobbyObject2015(effective_members.size(), extra_startup_account_id, object_2015))
        object_2015.clear();

    GBE_BuildDotaServerStaticLobbyObject2016(extra_startup_account_id, steam_id, game_mode, effective_members, object_2016);

    const std::string normalized_connect = GBE_NormalizeDotaPracticeLobbyConnect(connect);

    object_2004.clear();
    GBE_AppendProtoVarIntField(object_2004, 1, lobby_id);
    GBE_AppendProtoVarIntField(object_2004, 3, game_mode);
    GBE_AppendProtoVarIntField(object_2004, 4, lobby_state);
    if (!normalized_connect.empty())
        GBE_AppendProtoBytesField(object_2004, 5, normalized_connect);
    if (server_id != 0)
        GBE_AppendProtoFixed64Field(object_2004, 6, server_id);
    GBE_AppendProtoFixed64Field(object_2004, 11, steam_id);
    GBE_AppendProtoVarIntField(object_2004, 12, 1u);
    GBE_AppendProtoVarIntField(object_2004, 13, allow_cheats ? 1u : 0u);
    GBE_AppendProtoVarIntField(object_2004, 14, fill_with_bots ? 1u : 0u);
    GBE_AppendProtoBytesField(object_2004, 16, room_name);
    if (lobby_state != 0u) {
        GBE_AppendProtoBytesField(object_2004, 17, GBE_BuildDotaLobbyTeamDetailsPayload(true));
        GBE_AppendProtoBytesField(object_2004, 17, GBE_BuildDotaLobbyTeamDetailsPayload(false));
    }
    GBE_AppendProtoVarIntField(object_2004, 21, server_region);
    if (lobby_state != 0u || lobby_game_state != 0u)
        GBE_AppendProtoVarIntField(object_2004, 22, lobby_game_state);
    GBE_AppendProtoVarIntField(object_2004, 28, 0u);
    if (match_id != 0)
        GBE_AppendProtoVarIntField(object_2004, 30, match_id);
    GBE_AppendProtoVarIntField(object_2004, 31, allow_spectating ? 1u : 0u);
    GBE_AppendProtoVarIntField(object_2004, 36, bot_difficulty_radiant);
    GBE_AppendProtoBytesField(object_2004, 39, pass_key);
    GBE_AppendProtoVarIntField(object_2004, 42, 0u);
    GBE_AppendProtoVarIntField(object_2004, 43, 0u);
    GBE_AppendProtoVarIntField(object_2004, 44, 0u);
    GBE_AppendProtoVarIntField(object_2004, 46, 0u);
    GBE_AppendProtoVarIntField(object_2004, 47, 0u);
    GBE_AppendProtoVarIntField(object_2004, 48, 0u);
    GBE_AppendProtoVarIntField(object_2004, 51, 0u);
    GBE_AppendProtoVarIntField(object_2004, 53, 0u);
    GBE_AppendProtoVarIntField(object_2004, 57, lan ? 1u : 0u);
    if (has_broadcast_channel) {
        std::string broadcast_info;
        GBE_AppendProtoVarIntField(broadcast_info, 1, broadcast_channel_id);
        GBE_AppendProtoBytesField(broadcast_info, 2, broadcast_country_code);
        GBE_AppendProtoBytesField(broadcast_info, 3, broadcast_description);
        GBE_AppendProtoBytesField(broadcast_info, 4, broadcast_language_code);
        GBE_AppendProtoBytesField(object_2004, 58, broadcast_info);
    }
    GBE_AppendProtoBytesField(object_2004, 62, std::string(reinterpret_cast<const char *>(GBE_kDotaLobbyField62Value), sizeof(GBE_kDotaLobbyField62Value)));
    if (lobby_state == 2u && lobby_game_state >= 1u)
        GBE_AppendProtoVarIntField(object_2004, 65, 0u);
    if (lobby_state == 3u && lobby_game_state == 6u)
        GBE_AppendProtoVarIntField(object_2004, 70, 2u);
    GBE_AppendProtoVarIntField(object_2004, 75, visibility);
    GBE_AppendProtoVarIntField(object_2004, 82, 0u);
    if (game_start_time != 0)
        GBE_AppendProtoVarIntField(object_2004, 87, game_start_time);
    GBE_AppendProtoVarIntField(object_2004, 88, 0u);
    GBE_AppendProtoVarIntField(object_2004, 93, bot_difficulty_dire);
    GBE_AppendProtoVarIntField(object_2004, 94, bot_radiant);
    GBE_AppendProtoVarIntField(object_2004, 95, bot_dire);
    GBE_AppendProtoVarIntField(object_2004, 97, 0u);
    if (lobby_state != 0u) {
        GBE_AppendProtoVarIntField(object_2004, 103, 0u);
        GBE_AppendProtoVarIntField(object_2004, 104, 0u);
    }
    if (!lan_host_ping_location.empty())
        GBE_AppendProtoBytesField(object_2004, 109, lan_host_ping_location);
    GBE_AppendProtoVarIntField(object_2004, 110, 0u);
    if (lobby_state == 3u && lobby_game_state == 6u && game_start_time != 0) {
        const uint32 now = static_cast<uint32>(std::time(nullptr));
        GBE_AppendProtoVarIntField(object_2004, 111, now > game_start_time ? (now - game_start_time) : 0u);
    }
    GBE_AppendProtoVarIntField(object_2004, 113, 0u);

    for (const GBE_DotaLobbyMemberState &member : effective_members) {
        std::string member_state;
        GBE_BuildDotaLobbyMemberObject2004(member, lobby_state, lobby_game_state, member_state);
        if (!member_state.empty())
            GBE_AppendProtoBytesField(object_2004, 120, member_state);
    }

    for (size_t i = 0; i < effective_members.size(); ++i) {
        if (effective_members[i].steam_id == 0ull) {
            GBE_AppendProtoVarIntField(object_2004, 123, static_cast<uint64>(i));
        } else if (effective_members[i].leaver_status >= 5u) {
            // ABANDONED or worse -> left_member_indices (field 122)
            GBE_AppendProtoVarIntField(object_2004, 122, static_cast<uint64>(i));
        } else {
            // Active or disconnected -> member_indices (field 121)
            GBE_AppendProtoVarIntField(object_2004, 121, static_cast<uint64>(i));
        }
    }
    GBE_AppendProtoVarIntField(object_2004, 127, 0u);
    GBE_AppendProtoVarIntField(object_2004, 128, GBE_kDotaLobbyField128Value);

    GBE_BuildDotaStaticLobbyObject2014(player_name, effective_members, object_2014);
}

bool GBE_BuildDotaPracticeLobbyCacheSubscribedPayload(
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
    const std::vector<GBE_DotaLobbyMemberState> &members,
    bool has_broadcast_channel,
    uint32 broadcast_channel_id,
    const std::string &broadcast_country_code,
    const std::string &broadcast_description,
    const std::string &broadcast_language_code,
    const std::string &pass_key,
    uint32 extra_startup_account_id,
    std::string &message)
{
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
        has_broadcast_channel,
        broadcast_channel_id,
        broadcast_country_code,
        broadcast_description,
        broadcast_language_code,
        pass_key,
        extra_startup_account_id,
        object_2015,
        object_2016,
        object_2004,
        object_2014);

    message.clear();
    {
        ProtoBufMsgHeader_t hdr{};
        hdr.m_EMsgFlagged = GBE_kDotaCacheSubscribed | GBE_kProtoMask;
        hdr.m_cubProtoBufExtHdr = 0;
        ser_var<ProtoBufMsgHeader_t>(message, hdr);
    }

    CMsgSOCacheSubscribed protomsg;
    auto *owner_soid = protomsg.mutable_owner_soid();
    owner_soid->set_type(3u);
    owner_soid->set_id(lobby_id);

    auto object_2004_entry = protomsg.add_objects();
    object_2004_entry->set_type_id(2004);
    object_2004_entry->add_object_data(object_2004);

    auto object_2015_entry = protomsg.add_objects();
    object_2015_entry->set_type_id(2015);
    object_2015_entry->add_object_data(object_2015);

    auto object_2013_entry = protomsg.add_objects();
    object_2013_entry->set_type_id(2013);
    object_2013_entry->add_object_data(std::string());

    auto object_2014_entry = protomsg.add_objects();
    object_2014_entry->set_type_id(2014);
    object_2014_entry->add_object_data(object_2014);

    auto object_2016_entry = protomsg.add_objects();
    object_2016_entry->set_type_id(2016);
    object_2016_entry->add_object_data(object_2016);

    protomsg.AppendToString(&message);
    return true;
}

bool GBE_BuildDotaPracticeLobbyDetailsUpdatePurePayload(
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
    const std::vector<GBE_DotaLobbyMemberState> &members,
    bool has_broadcast_channel,
    uint32 broadcast_channel_id,
    const std::string &broadcast_country_code,
    const std::string &broadcast_description,
    const std::string &broadcast_language_code,
    const std::string &pass_key,
    uint32 extra_startup_account_id,
    bool include_server_lobby_placeholder,
    std::string &message)
{
    if (steam_id == 0 || lobby_id == 0)
        return false;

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
        has_broadcast_channel,
        broadcast_channel_id,
        broadcast_country_code,
        broadcast_description,
        broadcast_language_code,
        pass_key,
        extra_startup_account_id,
        object_2015,
        object_2016,
        object_2004,
        object_2014);

    message.clear();
    {
        ProtoBufMsgHeader_t hdr{};
        hdr.m_EMsgFlagged = GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask;
        hdr.m_cubProtoBufExtHdr = 0;
        ser_var<ProtoBufMsgHeader_t>(message, hdr);
    }

    CMsgSOMultipleObjects protomsg;
    auto *owner_soid = protomsg.mutable_owner_soid();
    owner_soid->set_type(3u);
    owner_soid->set_id(lobby_id);

    auto object_2014_entry = protomsg.add_objects();
    object_2014_entry->set_type_id(2014);
    object_2014_entry->set_object_data(object_2014);

    if (include_server_lobby_placeholder) {
        auto object_2013_entry = protomsg.add_objects();
        object_2013_entry->set_type_id(2013);
        object_2013_entry->set_object_data(std::string());
    }

    auto object_2015_entry = protomsg.add_objects();
    object_2015_entry->set_type_id(2015);
    object_2015_entry->set_object_data(object_2015);

    auto object_2004_entry = protomsg.add_objects();
    object_2004_entry->set_type_id(2004);
    object_2004_entry->set_object_data(object_2004);

    auto object_2016_entry = protomsg.add_objects();
    object_2016_entry->set_type_id(2016);
    object_2016_entry->set_object_data(object_2016);

    protomsg.AppendToString(&message);
    return true;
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

bool GBE_BuildDotaPracticeLobbyDetailsUpdatePayload(
    uint64 steam_id,
    uint32 account_id,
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
    const std::vector<GBE_DotaLobbyMemberState> &members,
    bool has_broadcast_channel,
    uint32 broadcast_channel_id,
    const std::string &broadcast_country_code,
    const std::string &broadcast_description,
    const std::string &broadcast_language_code,
    const std::string &pass_key,
    std::string &message)
{
    (void)has_broadcast_channel;
    (void)broadcast_channel_id;
    (void)broadcast_country_code;
    (void)broadcast_description;
    (void)broadcast_language_code;

    const uint32 startup_account_id = GBE_GetDotaPracticeLobbyStartupAccountIdForState(account_id, lobby_state, lobby_game_state);

    if (GBE_IsDotaPracticeLobbyPrelaunchState(server_id, match_id, game_start_time, connect)) {
        std::string object_2015;
        std::string object_2016;
        std::string object_2004;
        std::string object_2014;
        std::string body;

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
            has_broadcast_channel,
            broadcast_channel_id,
            broadcast_country_code,
            broadcast_description,
            broadcast_language_code,
            pass_key,
            startup_account_id,
            object_2015,
            object_2016,
            object_2004,
            object_2014);

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2014u);
            GBE_AppendProtoBytesField(update, 2, object_2014);
            GBE_AppendProtoBytesField(body, 2, update);
        }

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2016u);
            GBE_AppendProtoBytesField(update, 2, object_2016);
            GBE_AppendProtoBytesField(body, 2, update);
        }

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2015u);
            GBE_AppendProtoBytesField(update, 2, object_2015);
            GBE_AppendProtoBytesField(body, 2, update);
        }

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2013u);
            GBE_AppendProtoBytesField(update, 2, std::string());
            GBE_AppendProtoBytesField(body, 2, update);
        }

        {
            std::string update;
            GBE_AppendProtoVarIntField(update, 1, 2004u);
            GBE_AppendProtoBytesField(update, 2, object_2004);
            GBE_AppendProtoBytesField(body, 2, update);
        }

        GBE_AppendProtoFixed64Field(body, 3, GBE_kDotaLobbyDetailsTimestamp);

        {
            std::string lobby_ref;
            GBE_AppendProtoVarIntField(lobby_ref, 1, 3u);
            GBE_AppendProtoVarIntField(lobby_ref, 2, lobby_id);
            GBE_AppendProtoBytesField(body, 6, lobby_ref);
        }

        message.clear();
        GBE_AppendLittleEndian32(message, GBE_kDotaPracticeLobbyDetailsUpdate | GBE_kProtoMask);
        GBE_AppendLittleEndian32(message, 0u);
        message.append(body);
        return GBE_ForceDotaLobbyUpdateOwnerSOID(message, lobby_id);
    }

    if (GBE_BuildDotaPracticeLobbyDetailsUpdatePurePayload(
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
            has_broadcast_channel,
            broadcast_channel_id,
            broadcast_country_code,
            broadcast_description,
            broadcast_language_code,
            pass_key,
            startup_account_id,
            true,
            message)) {
        return true;
    }

    return GBE_BuildDotaPracticeLobbyOfficial26ReplayPayload(
        GBE_kDotaOfficial032PracticeLobby26Hex,
        "current direct 26 details update",
        account_id,
        steam_id,
        lobby_id,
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
        lobby_state,
        lobby_game_state,
        startup_account_id != 0u,
        startup_account_id,
        message);
}

bool GBE_BuildDotaDirectReplayMessage(
    const uint8 *template_bytes,
    size_t template_size,
    uint32 account_id,
    uint64 steam_id,
    bool replace_account,
    bool replace_steam_id,
    bool has_target_job,
    uint64 target_job,
    uint32 request_emsg,
    uint32 response_emsg,
    size_t body_size,
    const char *context_note,
    std::string &message)
{
    message.assign(reinterpret_cast<const char *>(template_bytes), template_size);

    if (!GBE_PatchDotaTemplateIdentifiers(message, account_id, steam_id, replace_account, replace_steam_id, request_emsg, response_emsg, body_size, context_note))
        return false;

    if (message.size() < sizeof(ProtoBufMsgHeader_t))
        return false;

    ProtoBufMsgHeader_t hdr{};
    std::memcpy(&hdr, message.data(), sizeof(hdr));
    if (message.size() < sizeof(hdr) + hdr.m_cubProtoBufExtHdr)
        return false;

    CMsgProtoBufHeader protohdr;
    if (hdr.m_cubProtoBufExtHdr != 0 && !protohdr.ParseFromArray(message.data() + sizeof(hdr), hdr.m_cubProtoBufExtHdr))
        return false;

    if (has_target_job) {
        protohdr.set_job_id_target(target_job);
    } else {
        protohdr.clear_job_id_target();
    }
    protohdr.clear_job_id_source();

    const size_t old_header_size = hdr.m_cubProtoBufExtHdr;
    const char *body_ptr = message.data() + sizeof(ProtoBufMsgHeader_t) + old_header_size;
    const size_t serialized_body_size = message.size() - sizeof(ProtoBufMsgHeader_t) - old_header_size;

    std::string updated;
    hdr.m_cubProtoBufExtHdr = static_cast<uint32>(protohdr.ByteSizeLong());
    ser_var<ProtoBufMsgHeader_t>(updated, hdr);
    protohdr.AppendToString(&updated);
    updated.append(body_ptr, serialized_body_size);
    message.swap(updated);
    return true;
}

bool GBE_ExtractDotaHelloContext(const void *pubData, uint32 cubData, GBE_DotaHelloContext &context)
{
    context = {};

    if (!pubData || cubData < 8) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "invalid input pubData=%p cubData=%u", pubData, cubData);
        return false;
    }

    const uint8 *bytes = reinterpret_cast<const uint8 *>(pubData);
    uint32 outer_raw_emsg = 0;
    uint32 outer_header_length = 0;
    std::memcpy(&outer_raw_emsg, bytes, sizeof(outer_raw_emsg));
    std::memcpy(&outer_header_length, bytes + sizeof(outer_raw_emsg), sizeof(outer_header_length));

    if (GBE_GC_MaskedEMsg(outer_raw_emsg) != GBE_kEMsgClientToGC) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "unexpected outer emsg=%u", GBE_GC_MaskedEMsg(outer_raw_emsg));
        return false;
    }

    const size_t outer_header_offset = 8;
    const size_t outer_body_offset = outer_header_offset + outer_header_length;
    if (outer_body_offset > cubData) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "outer body offset overflow header_len=%u cubData=%u", outer_header_length, cubData);
        return false;
    }

    const uint8 *outer_header = bytes + outer_header_offset;
    const uint8 *outer_body = bytes + outer_body_offset;
    const size_t outer_body_size = cubData - outer_body_offset;

    GBE_ProtoFieldView outer_session_field = GBE_FindProtoField(outer_header, outer_header_length, 2);
    if (!outer_session_field.found) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "missing outer session field");
        return false;
    }
    context.outer_session_field_raw.assign(
        reinterpret_cast<const char *>(outer_header + outer_session_field.value_offset),
        outer_session_field.value_size
    );

    GBE_ProtoFieldView payload_field = GBE_FindProtoField(outer_body, outer_body_size, 3);
    if (!payload_field.found || payload_field.wire_type != 2 || payload_field.value_size < 8) {
        GBE_GC_DebugLog(
            "GC_DOTA_HELLO",
            "invalid payload field found=%d wire=%u size=%zu",
            payload_field.found ? 1 : 0,
            payload_field.wire_type,
            payload_field.value_size
        );
        return false;
    }

    const uint8 *payload = outer_body + payload_field.value_offset;
    uint32 inner_raw_emsg = 0;
    uint32 inner_header_length = 0;
    std::memcpy(&inner_raw_emsg, payload, sizeof(inner_raw_emsg));
    std::memcpy(&inner_header_length, payload + sizeof(inner_raw_emsg), sizeof(inner_header_length));

    if (GBE_GC_MaskedEMsg(inner_raw_emsg) != GBE_kEMsgGCClientHello) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "unexpected inner emsg=%u", GBE_GC_MaskedEMsg(inner_raw_emsg));
        return false;
    }

    const size_t inner_header_offset = 8;
    const size_t inner_body_offset = inner_header_offset + inner_header_length;
    if (inner_body_offset > payload_field.value_size) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "inner body offset overflow header_len=%u payload_size=%zu", inner_header_length, payload_field.value_size);
        return false;
    }

    const uint8 *inner_header = payload + inner_header_offset;
    const uint8 *inner_body = payload + inner_body_offset;
    const size_t inner_body_size = payload_field.value_size - inner_body_offset;

    GBE_ProtoFieldView version_field = GBE_FindProtoField(inner_body, inner_body_size, 1);
    uint64 parsed_version = 0;
    if (!GBE_ExtractProtoFieldUint64(inner_body, inner_body_size, version_field, parsed_version)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "failed to extract version field");
        return false;
    }

    context.version = static_cast<uint32>(parsed_version);

    if (inner_header_length > 0) {
        GBE_ProtoFieldView source_job_field = GBE_FindProtoField(inner_header, inner_header_length, 11);
        uint64 source_job = 0;
        if (GBE_ExtractProtoFieldUint64(inner_header, inner_header_length, source_job_field, source_job)) {
            context.source_job_id = source_job;
            context.has_source_job = true;
        }
    }

    context.valid = true;
    GBE_GC_DebugLog(
        "GC_DOTA_HELLO",
        "parsed version=%u source_job=%llu has_source_job=%d session_raw_size=%zu",
        context.version,
        static_cast<unsigned long long>(context.source_job_id),
        context.has_source_job ? 1 : 0,
        context.outer_session_field_raw.size()
    );
    return true;
}

bool GBE_ExtractDirectDotaHelloContext(uint32 unMsgType, const void *pubData, uint32 cubData, GBE_DotaHelloContext &context)
{
    context = {};

    if (GBE_GC_MaskedEMsg(unMsgType) != GBE_kEMsgGCClientHello) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path rejected msg=%u", GBE_GC_MaskedEMsg(unMsgType));
        return false;
    }

    if (!pubData || cubData < sizeof(ProtoBufMsgHeader_t)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path invalid input pubData=%p cubData=%u", pubData, cubData);
        return false;
    }

    const char *cursor = reinterpret_cast<const char *>(pubData);
    const char *end = cursor + cubData;
    ProtoBufMsgHeader_t hdr = deser_var<ProtoBufMsgHeader_t>(cursor);

    if ((end - cursor) < hdr.m_cubProtoBufExtHdr) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path proto header overflow ext=%u cubData=%u", hdr.m_cubProtoBufExtHdr, cubData);
        return false;
    }

    CMsgProtoBufHeader protohdr;
    if (!protohdr.ParseFromArray(cursor, hdr.m_cubProtoBufExtHdr)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path failed parsing CMsgProtoBufHeader ext=%u", hdr.m_cubProtoBufExtHdr);
        return false;
    }

    cursor += hdr.m_cubProtoBufExtHdr;
    const uint8 *body = reinterpret_cast<const uint8 *>(cursor);
    const size_t body_size = static_cast<size_t>(end - cursor);
    GBE_ProtoFieldView version_field = GBE_FindProtoField(body, body_size, 1);
    uint64 parsed_version = 0;
    if (!GBE_ExtractProtoFieldUint64(body, body_size, version_field, parsed_version)) {
        GBE_GC_DebugLog("GC_DOTA_HELLO", "direct path failed to extract version field");
        return false;
    }

    context.valid = true;
    context.version = static_cast<uint32>(parsed_version);
    if (protohdr.has_job_id_source()) {
        context.source_job_id = protohdr.job_id_source();
        context.has_source_job = true;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_HELLO",
        "direct path parsed version=%u source_job=%llu has_source_job=%d body_size=%zu",
        context.version,
        static_cast<unsigned long long>(context.source_job_id),
        context.has_source_job ? 1 : 0,
        body_size
    );
    return true;
}

bool GBE_ExtractDirectDotaServerHelloContext(uint32 unMsgType, const void *pubData, uint32 cubData, GBE_DotaServerHelloContext &context)
{
    context = {};

    if (GBE_GC_MaskedEMsg(unMsgType) != GBE_kEMsgGCServerHello) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path rejected msg=%u", GBE_GC_MaskedEMsg(unMsgType));
        return false;
    }

    if (!pubData || cubData < sizeof(ProtoBufMsgHeader_t)) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path invalid input pubData=%p cubData=%u", pubData, cubData);
        return false;
    }

    const char *cursor = reinterpret_cast<const char *>(pubData);
    const char *end = cursor + cubData;
    ProtoBufMsgHeader_t hdr = deser_var<ProtoBufMsgHeader_t>(cursor);

    if ((end - cursor) < hdr.m_cubProtoBufExtHdr) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path proto header overflow ext=%u cubData=%u", hdr.m_cubProtoBufExtHdr, cubData);
        return false;
    }

    CMsgProtoBufHeader protohdr;
    if (!protohdr.ParseFromArray(cursor, hdr.m_cubProtoBufExtHdr)) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path failed parsing CMsgProtoBufHeader ext=%u", hdr.m_cubProtoBufExtHdr);
        return false;
    }

    cursor += hdr.m_cubProtoBufExtHdr;
    const uint8 *body = reinterpret_cast<const uint8 *>(cursor);
    const size_t body_size = static_cast<size_t>(end - cursor);

    CMsgServerHello protomsg;
    if (!protomsg.ParseFromArray(body, static_cast<int>(body_size)) || !protomsg.has_version()) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "direct path failed parsing CMsgServerHello body_size=%zu", body_size);
        return false;
    }

    const uint32 version = protomsg.version();

    context.valid = true;
    context.active_version = version;
    context.min_allowed_version = version;
    context.compatibility_value = 0;
    context.universe = 0;
    if (protohdr.has_client_steam_id()) {
        context.client_steam_id = protohdr.client_steam_id();
        context.has_client_steam_id = true;
    }
    if (protohdr.has_client_session_id()) {
        context.client_session_id = protohdr.client_session_id();
        context.has_client_session_id = true;
    }
    if (protohdr.has_source_app_id()) {
        context.source_app_id = protohdr.source_app_id();
        context.has_source_app_id = true;
    }
    if (protohdr.has_job_id_source()) {
        context.source_job_id = protohdr.job_id_source();
        context.has_source_job = true;
    }
    if (protohdr.has_gc_msg_src()) {
        context.gc_msg_src = static_cast<uint32>(protohdr.gc_msg_src());
        context.has_gc_msg_src = true;
    }
    if (protohdr.has_gc_dir_index_source()) {
        context.gc_dir_index_source = protohdr.gc_dir_index_source();
        context.has_gc_dir_index_source = true;
    }

    GBE_GC_DebugLog(
        "GC_DOTA_SERVER_HELLO",
        "direct path parsed active_version=%u min_allowed=%u compat=%llu universe=%u source_job=%llu has_source_job=%d client_steam_id=%llu has_client_steam_id=%d client_session_id=%d has_client_session_id=%d source_app_id=%u has_source_app_id=%d gc_msg_src=%u has_gc_msg_src=%d gc_dir_index_source=%u has_gc_dir_index_source=%d body_size=%zu",
        context.active_version,
        context.min_allowed_version,
        static_cast<unsigned long long>(context.compatibility_value),
        context.universe,
        static_cast<unsigned long long>(context.source_job_id),
        context.has_source_job ? 1 : 0,
        static_cast<unsigned long long>(context.client_steam_id),
        context.has_client_steam_id ? 1 : 0,
        context.client_session_id,
        context.has_client_session_id ? 1 : 0,
        context.source_app_id,
        context.has_source_app_id ? 1 : 0,
        context.gc_msg_src,
        context.has_gc_msg_src ? 1 : 0,
        context.gc_dir_index_source,
        context.has_gc_dir_index_source ? 1 : 0,
        body_size
    );
    return true;
}

bool GBE_BuildDotaWelcomeBody(uint64 steam_id, uint32 account_id, const GBE_DotaHelloContext &context, std::string &inner_body)
{
    if (!context.valid || GBE_kDotaWelcomeInnerBodyOffset >= sizeof(GBE_kDotaClientWelcomeTemplate)) {
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "invalid context valid=%d offset=%zu template_size=%zu", context.valid ? 1 : 0, GBE_kDotaWelcomeInnerBodyOffset, sizeof(GBE_kDotaClientWelcomeTemplate));
        return false;
    }

    inner_body.assign(
        reinterpret_cast<const char *>(GBE_kDotaClientWelcomeTemplate + GBE_kDotaWelcomeInnerBodyOffset),
        sizeof(GBE_kDotaClientWelcomeTemplate) - GBE_kDotaWelcomeInnerBodyOffset
    );

    {
        std::vector<uint8> encoded_version;
        if (!GBE_EncodeVarUint64WithExpectedSize(context.version, GBE_kOldDotaVersionVarint.size(), encoded_version)) {
            GBE_GC_DebugLog("GC_DOTA_WELCOME", "version varint size mismatch version=%u expected=%zu", context.version, GBE_kOldDotaVersionVarint.size());
            return false;
        }
        if (!GBE_FindAndOverwriteBytes(inner_body, GBE_VectorFromBytes(GBE_kOldDotaVersionVarint.data(), GBE_kOldDotaVersionVarint.size()), encoded_version)) {
            GBE_GC_DebugLog("GC_DOTA_WELCOME", "failed replacing version bytes version=%u", context.version);
            return false;
        }
    }

    if (!GBE_PatchDotaWelcomeAccountObjects(inner_body, account_id)) {
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "failed patching welcome account-bound objects account_id=%u", account_id);
        return false;
    }

    {
        std::vector<uint8> encoded_steam_id;
        if (!GBE_EncodeVarUint64WithExpectedSize(steam_id, GBE_kOldDotaSteamIdVarint.size(), encoded_steam_id)) {
            GBE_GC_DebugLog("GC_DOTA_WELCOME", "steam_id varint size mismatch steam_id=%llu expected=%zu", static_cast<unsigned long long>(steam_id), GBE_kOldDotaSteamIdVarint.size());
            return false;
        }
        if (!GBE_FindAndOverwriteBytes(inner_body, GBE_VectorFromBytes(GBE_kOldDotaSteamIdVarint.data(), GBE_kOldDotaSteamIdVarint.size()), encoded_steam_id)) {
            GBE_GC_DebugLog("GC_DOTA_WELCOME", "failed replacing steam_id bytes steam_id=%llu", static_cast<unsigned long long>(steam_id));
            return false;
        }
    }

    GBE_GC_DebugLog("GC_DOTA_WELCOME", "prepared welcome body size=%zu", inner_body.size());
    return true;
}

bool GBE_BuildDirectDotaClientWelcome(uint64 steam_id, uint32 app_id, uint32 account_id, const GBE_DotaHelloContext &context, std::string &message)
{
    std::string inner_body;
    if (!GBE_BuildDotaWelcomeBody(steam_id, account_id, context, inner_body))
        return false;

    std::string proto_header;
    ProtoBufMsgHeader_t hdr{};
    hdr.m_EMsgFlagged = GBE_kEMsgGCClientWelcome | GBE_kProtoMask;

    CMsgProtoBufHeader protohdr;
    protohdr.set_client_steam_id(steam_id);
    protohdr.set_client_session_id(1);
    protohdr.set_source_app_id(app_id);
    if (context.has_source_job) {
        protohdr.set_job_id_target(context.source_job_id);
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "direct path mirroring source_job=%llu into target_job", static_cast<unsigned long long>(context.source_job_id));
    }

    hdr.m_cubProtoBufExtHdr = static_cast<uint32>(protohdr.ByteSizeLong());
    message.clear();
    ser_var<ProtoBufMsgHeader_t>(message, hdr);
    protohdr.AppendToString(&message);
    message.append(inner_body);

    GBE_GC_DebugLog("GC_DOTA_WELCOME", "built direct welcome header=%u body=%zu total=%zu", hdr.m_cubProtoBufExtHdr, inner_body.size(), message.size());
    return true;
}

bool GBE_BuildDirectDotaServerWelcome(uint64 steam_id, uint32 app_id, const GBE_DotaServerHelloContext &context, std::string &message)
{
    if (!context.valid) {
        GBE_GC_DebugLog("GC_DOTA_SERVER_HELLO", "invalid server hello context");
        return false;
    }

    ProtoBufMsgHeader_t hdr{};
    hdr.m_EMsgFlagged = EGCBaseClientMsg::k_EMsgGCServerWelcome | GBE_kProtoMask;

    CMsgProtoBufHeader protohdr;
    protohdr.set_client_steam_id(context.has_client_steam_id ? context.client_steam_id : steam_id);
    if (context.has_client_session_id) {
        protohdr.set_client_session_id(context.client_session_id);
    } else {
        protohdr.set_client_session_id(1);
    }
    protohdr.set_source_app_id(context.has_source_app_id ? context.source_app_id : app_id);
    if (context.has_source_job)
        protohdr.set_job_id_target(context.source_job_id);
    if (context.has_gc_msg_src)
        protohdr.set_gc_msg_src(static_cast<GCProtoBufMsgSrc>(context.gc_msg_src));
    if (context.has_gc_dir_index_source)
        protohdr.set_gc_dir_index_source(context.gc_dir_index_source);

    hdr.m_cubProtoBufExtHdr = static_cast<uint32>(protohdr.ByteSizeLong());

    message.clear();
    ser_var<ProtoBufMsgHeader_t>(message, hdr);
    protohdr.AppendToString(&message);

    CMsgServerWelcome protomsg;
    protomsg.set_min_allowed_version(context.min_allowed_version);
    protomsg.set_active_version(context.active_version);
    protomsg.AppendToString(&message);

    GBE_GC_DebugLog(
        "GC_DOTA_SERVER_HELLO",
        "built direct ServerWelcome active_version=%u min_allowed=%u target_job=%llu client_steam_id=%llu client_session_id=%d source_app_id=%u gc_msg_src=%u gc_dir_index_source=%u total=%zu",
        context.active_version,
        context.min_allowed_version,
        static_cast<unsigned long long>(context.has_source_job ? context.source_job_id : 0ull),
        static_cast<unsigned long long>(context.has_client_steam_id ? context.client_steam_id : steam_id),
        context.has_client_session_id ? context.client_session_id : 1,
        context.has_source_app_id ? context.source_app_id : app_id,
        context.has_gc_msg_src ? context.gc_msg_src : 0u,
        context.has_gc_dir_index_source ? context.gc_dir_index_source : 0u,
        message.size()
    );
    return true;
}

bool GBE_BuildDotaClientWelcome(uint64 steam_id, uint32 app_id, uint32 account_id, const GBE_DotaHelloContext &context, std::string &message)
{
    std::string inner_body;
    if (!GBE_BuildDotaWelcomeBody(steam_id, account_id, context, inner_body))
        return false;

    std::string inner_header;
    if (context.has_source_job) {
        GBE_AppendProtoVarIntField(inner_header, 10, context.source_job_id);
        GBE_GC_DebugLog("GC_DOTA_WELCOME", "mirroring source_job=%llu into inner target_job", static_cast<unsigned long long>(context.source_job_id));
    }

    std::string inner_payload;
    GBE_AppendLittleEndian32(inner_payload, GBE_kEMsgGCClientWelcome | GBE_kProtoMask);
    GBE_AppendLittleEndian32(inner_payload, static_cast<uint32>(inner_header.size()));
    inner_payload.append(inner_header);
    inner_payload.append(inner_body);

    std::string outer_body;
    GBE_AppendProtoVarIntField(outer_body, 1, app_id);
    GBE_AppendProtoVarIntField(outer_body, 2, GBE_kEMsgGCClientWelcome | GBE_kProtoMask);
    GBE_AppendProtoBytesField(outer_body, 3, inner_payload);

    std::string outer_header;
    // The outer fixed64 steamid lives outside the inner template, so we rebuild that header directly.
    GBE_AppendProtoFixed64Field(outer_header, 1, steam_id);
    GBE_AppendVarUint64(outer_header, (static_cast<uint64>(2) << 3) | 0u);
    outer_header.append(context.outer_session_field_raw);

    message.clear();
    GBE_AppendLittleEndian32(message, GBE_kEMsgClientFromGC | GBE_kProtoMask);
    GBE_AppendLittleEndian32(message, static_cast<uint32>(outer_header.size()));
    message.append(outer_header);
    message.append(outer_body);
    GBE_GC_DebugLog(
        "GC_DOTA_WELCOME",
        "built welcome outer_size=%zu inner_header=%zu inner_body=%zu total=%zu",
        outer_header.size(),
        inner_header.size(),
        inner_body.size(),
        message.size()
    );
    return true;
}

