//
// Created by William on 2026-05-09.
//

#ifndef WILL_ENGINE_FONT_FORMAT_H
#define WILL_ENGINE_FONT_FORMAT_H

#include <cstdint>
#include <optional>

#include "core/containers/inline_path.h"
#include "core/containers/vector.h"
#include "utils/compression/compression.h"

namespace Assets
{
constexpr uint32_t FONT_MAJOR_VERSION = 4;
constexpr uint32_t FONT_MINOR_VERSION = 0;
constexpr size_t WFONT_NAME_LENGTH = 128;

constexpr uint32_t FONT_SDF_CELL_PX = 48;

constexpr Utils::CompressionType DEFAULT_FONT_COMPRESSION = Utils::CompressionType::Zstd;

/**
 * Per-glyph metrics stored in the .wsfont body.
 * planeBounds: tight glyph bbox relative to cursor in font units (left, bottom, right, top), from the Slug encoder extents.
 * slugTexel*: this glyph's range in the font's Slug curve blob, in 8-byte texels; count 0 = inkless glyph (space), draws nothing.
 */
struct WGlyphInfo
{
    uint32_t codepoint{0};
    float advance{0.0f};

    float planeLeft{0.0f};
    float planeBottom{0.0f};
    float planeRight{0.0f};
    float planeTop{0.0f};

    uint32_t slugTexelOffset{0};
    uint32_t slugTexelCount{0};
};

/**
 * Vector outline data for extruded 3D text. Only present when a font is imported with contour emission.
 * Coordinates are in the same font-unit space as WGlyphInfo planeBounds/advance.
 */
enum class WFontEdgeKind : uint32_t
{
    Linear = 0,
    Quadratic = 1,
    Cubic = 2,
};

/** One Bezier segment. p[0..1]=start, then 0/1/2 control points, then end; (x,y) pairs in font units. */
struct WFontEdge
{
    WFontEdgeKind kind{WFontEdgeKind::Linear};
    float p[8]{};
};

struct WContourRange
{
    uint32_t firstEdge{0};
    uint32_t edgeCount{0};
};

struct WGlyphContourRange
{
    uint32_t firstContour{0};
    uint32_t contourCount{0};
};

struct WFontHeader
{
    uint64_t fontId{0};
    char name[WFONT_NAME_LENGTH]{};

    uint32_t major{FONT_MAJOR_VERSION};
    uint32_t minor{FONT_MINOR_VERSION};

    uint64_t contentVersion{0};

    /** Em square size in font units (face upem); converts font-unit values to output units: out = value * (targetEmSize / emSize). */
    float emSize{1.0f};
    float ascender{0.0f};
    float descender{0.0f};
    float lineHeight{0.0f};

    uint32_t glyphCount{0};
    /** Total Slug curve blob size in 8-byte texels (uncompressed). */
    uint64_t slugTexelCount{0};
    /** Compressed size of the Slug curve blob as stored on disk. */
    uint64_t slugDataSize{0};
    /** Uncompressed size of the Slug curve blob. */
    uint64_t slugUncompressedSize{0};
    Utils::CompressionType slugCompressionType{DEFAULT_FONT_COMPRESSION};

    /**
     * Single-channel SDF atlas for outline/shadow effects. Fixed grid of sdfCellPx cells, glyph i at
     * (i % sdfCols, i / sdfCols), each cell = planeBounds + sdfSpread em; R8, 0.5 = edge, >0.5 inside.
     */
    uint32_t sdfCellPx{0};
    uint32_t sdfCols{0};
    uint32_t sdfRows{0};
    float sdfSpread{0.0f};
    uint64_t sdfDataSize{0};
    uint64_t sdfUncompressedSize{0};

    /**
     * Contour outline tables for 3D text. contourGlyphCount==0 means no contours were baked (flat-only font).
     * When present, contourGlyphCount==glyphCount and the range table is indexed parallel to the glyph array.
     */
    uint32_t contourGlyphCount{0};
    uint32_t contourCount{0};
    uint32_t edgeCount{0};

    /**
     * Byte offsets from file start -- set by the reader after parsing end_header.
     * Layout: [header text] [glyphCount x WGlyphInfo] [contourGlyphCount x WGlyphContourRange] [contourCount x WContourRange] [edgeCount x WFontEdge] [slug curve blob] [sdf atlas blob]
     */
    uint64_t glyphDataOffset{0};
    uint64_t glyphContourRangeOffset{0};
    uint64_t contourRangeOffset{0};
    uint64_t edgeDataOffset{0};
    uint64_t slugDataOffset{0};
    uint64_t sdfDataOffset{0};
};

bool WriteWFontHeader(Core::Vector<std::byte>& out, const WFontHeader& header);
std::optional<WFontHeader> ReadWFontHeader(const void* data, uint64_t size);
std::optional<WFontHeader> ReadWFontHeader(const Core::Path& path);
std::optional<WFontHeader> ReadWFontHeaderAnyVersion(const Core::Path& path);
} // Assets

#endif //WILL_ENGINE_FONT_FORMAT_H
