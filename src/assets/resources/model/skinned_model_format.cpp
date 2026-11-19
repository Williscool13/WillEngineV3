//
// Created by William on 2026-11-18.
//

#include "skinned_model_format.h"

#include <charconv>
#include <cstring>

#include "core/serialization/text_parse.h"
#include "platform/file_utils.h"

namespace Assets
{
bool WriteWSkinnedModelHeader(Core::Vector<std::byte>& out, const WSkinnedModelHeader& header)
{
    Core::AppendText(out, "wskinnedmodel\n");
    Core::AppendTextF(out, "version %u\n", header.version);
    Core::AppendTextF(out, "geometry_version %u\n", header.geometryVersion);
    WriteWModelHeaderFields(out, header.geometry);
    Core::AppendTextF(out, "skin_influences %u\n", header.skinInfluences);
    Core::AppendTextF(out, "skin_vertex_offset %u\n", header.skinVertexOffset);
    Core::AppendTextF(out, "primitive_range_offset %u\n", header.primitiveRangeOffset);
    Core::AppendTextF(out, "joint_offset %u\n", header.jointOffset);
    Core::AppendTextF(out, "joint_count %u\n", header.jointCount);
    Core::AppendTextF(out, "clip_offset %u\n", header.clipOffset);
    Core::AppendTextF(out, "clip_count %u\n", header.clipCount);
    Core::AppendTextF(out, "channel_offset %u\n", header.channelOffset);
    Core::AppendTextF(out, "channel_count %u\n", header.channelCount);
    Core::AppendTextF(out, "key_time_offset %u\n", header.keyTimeOffset);
    Core::AppendTextF(out, "key_time_count %u\n", header.keyTimeCount);
    Core::AppendTextF(out, "key_value_offset %u\n", header.keyValueOffset);
    Core::AppendTextF(out, "key_value_count %u\n", header.keyValueCount);
    Core::AppendText(out, "end_header\n");
    return true;
}

static bool ReadSkinField(const char* line, const char* key, uint32_t& out)
{
    const size_t keyLength = strlen(key);
    if (strncmp(line, key, keyLength) != 0 || line[keyLength] != ' ') { return false; }
    std::from_chars(line + keyLength + 1, line + WMODEL_HEADER_LINE_LENGTH, out);
    return true;
}

static std::optional<WSkinnedModelHeader> ReadWSkinnedModelHeaderInternal(const void* data, uint64_t size, bool bAnyVersion)
{
    char line[WMODEL_HEADER_LINE_LENGTH];
    Core::MemLineReader in(data, size);

    if (!in.GetLine(line, WMODEL_HEADER_LINE_LENGTH)) { return std::nullopt; }
    if (strcmp(line, "wskinnedmodel") != 0) { return std::nullopt; }

    WSkinnedModelHeader header{};
    bool bCompressionSeen = false;
    while (in.GetLine(line, WMODEL_HEADER_LINE_LENGTH)) {
        if (strcmp(line, "end_header") == 0) {
            if (!bCompressionSeen) { return std::nullopt; }
            header.geometry.dataOffset = in.offset;
            return header;
        }
        if (ReadSkinField(line, "version", header.version)) {
            if (!bAnyVersion && header.version != SKINNEDMODEL_VERSION) { return std::nullopt; }
        }
        else if (ReadSkinField(line, "geometry_version", header.geometryVersion)) {
            if (!bAnyVersion && header.geometryVersion != STATICMODEL_VERSION) { return std::nullopt; }
        }
        else if (ReadWModelHeaderField(line, header.geometry, bCompressionSeen)) {}
        else if (ReadSkinField(line, "skin_influences", header.skinInfluences)) {}
        else if (ReadSkinField(line, "skin_vertex_offset", header.skinVertexOffset)) {}
        else if (ReadSkinField(line, "primitive_range_offset", header.primitiveRangeOffset)) {}
        else if (ReadSkinField(line, "joint_offset", header.jointOffset)) {}
        else if (ReadSkinField(line, "joint_count", header.jointCount)) {}
        else if (ReadSkinField(line, "clip_offset", header.clipOffset)) {}
        else if (ReadSkinField(line, "clip_count", header.clipCount)) {}
        else if (ReadSkinField(line, "channel_offset", header.channelOffset)) {}
        else if (ReadSkinField(line, "channel_count", header.channelCount)) {}
        else if (ReadSkinField(line, "key_time_offset", header.keyTimeOffset)) {}
        else if (ReadSkinField(line, "key_time_count", header.keyTimeCount)) {}
        else if (ReadSkinField(line, "key_value_offset", header.keyValueOffset)) {}
        else if (ReadSkinField(line, "key_value_count", header.keyValueCount)) {}
    }
    return std::nullopt;
}

std::optional<WSkinnedModelHeader> ReadWSkinnedModelHeader(const void* data, uint64_t size)
{
    return ReadWSkinnedModelHeaderInternal(data, size, false);
}

std::optional<WSkinnedModelHeader> ReadWSkinnedModelHeader(const Core::Path& path)
{
    Platform::ScopedFileMapping map(path);
    if (!map.data) { return std::nullopt; }
    return ReadWSkinnedModelHeaderInternal(map.data, map.size, false);
}

std::optional<WSkinnedModelHeader> ReadWSkinnedModelHeaderAnyVersion(const Core::Path& path)
{
    Platform::ScopedFileMapping map(path);
    if (!map.data) { return std::nullopt; }
    return ReadWSkinnedModelHeaderInternal(map.data, map.size, true);
}
} // Assets
