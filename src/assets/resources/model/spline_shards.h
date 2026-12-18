//
// Created by William on 2026-12-18.
//

#ifndef WILL_ENGINE_SPLINE_SHARDS_H
#define WILL_ENGINE_SPLINE_SHARDS_H

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include "assets/resources/model/model_types.h"
#include "core/containers/span.h"
#include "core/math/spline_frames.h"

namespace Assets
{
static constexpr int32_t MAX_SPLINE_SHARDS = 16;
static constexpr int32_t MAX_SPLINE_SHARD_SIDES = 8;
static constexpr int32_t MAX_SPLINE_SHARD_STRIPS = MAX_SPLINE_SHARDS * MAX_SPLINE_SHARD_SIDES;

/**
 * One face of the tube between two jagged lines across it. Lines hold path distances at the face's two corners and its middle.
 */
struct SplineShardStrip
{
    int32_t shard;
    int32_t column;
    float start[3];
    float end[3];
};

/**
 * @param p
 * @return whether `p` shatters: a thick, open, uncapped tube of at most MAX_SPLINE_SHARD_SIDES sides
 */
[[nodiscard]] inline bool CanShardSpline(const SplineParams& p)
{
    return p.shardCount > 1 && p.TubeWall() > 0.0f && !p.bCaps && !p.spline.bClosed && p.sides >= 3 && p.sides <= MAX_SPLINE_SHARD_SIDES;
}

/**
 * @param seed
 * @param a
 * @param b
 * @return in [0, 1)
 */
[[nodiscard]] inline float ShardRandom(uint32_t seed, uint32_t a, uint32_t b)
{
    uint32_t x = seed * 0x9e3779b9u ^ a * 0x85ebca6bu ^ b * 0xc2b2ae35u;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return static_cast<float>(x & 0xffffffu) / static_cast<float>(0x1000000u);
}

/**
 * Voronoi cells on the unrolled tube, broken only at the tube's corners, so every face of a shard is one flat strip.
 * @param p
 * @param pathLength
 * @param out
 * @return strip count
 */
inline int32_t BuildSplineShardStrips(const SplineParams& p, float pathLength, SplineShardStrip (&out)[MAX_SPLINE_SHARD_STRIPS])
{
    if (!CanShardSpline(p) || pathLength <= 0.0f) { return 0; }
    const int32_t n = p.sides;
    const int32_t count = glm::min(p.shardCount, MAX_SPLINE_SHARDS);
    const float faceWidth = 2.0f * (p.radius + p.TubeWall()) * glm::sin(glm::pi<float>() / static_cast<float>(n));

    float seedU[MAX_SPLINE_SHARDS];
    float seedV[MAX_SPLINE_SHARDS];
    for (int32_t k = 0; k < count; k++) {
        seedU[k] = static_cast<float>(n) * ShardRandom(p.shardSeed, static_cast<uint32_t>(k), 0u);
        seedV[k] = pathLength * (static_cast<float>(k) + 0.15f + 0.7f * ShardRandom(p.shardSeed, static_cast<uint32_t>(k), 1u)) / static_cast<float>(count);
    }
    auto across = [&](float u, int32_t k) {
        const float d = glm::abs(u - seedU[k]);
        return glm::min(d, static_cast<float>(n) - d) * faceWidth;
    };
    auto owner = [&](float u, float v) {
        int32_t best = 0;
        float bestD = 1e30f;
        for (int32_t k = 0; k < count; k++) {
            const float a = across(u, k);
            const float d = a * a + (v - seedV[k]) * (v - seedV[k]);
            if (d < bestD) {
                bestD = d;
                best = k;
            }
        }
        return best;
    };
    auto bisect = [&](int32_t a, int32_t b, float u) {
        const float da = across(u, a);
        const float db = across(u, b);
        const float denom = 2.0f * (seedV[b] - seedV[a]);
        if (glm::abs(denom) < 1e-5f) { return (seedV[a] + seedV[b]) * 0.5f; }
        return (db * db - da * da + seedV[b] * seedV[b] - seedV[a] * seedV[a]) / denom;
    };

    const float tearStart = glm::min(p.fractureStart, pathLength * 0.4f);
    const float tearEnd = glm::min(p.fractureEnd, pathLength * 0.4f);
    auto startAt = [&](int32_t corner) { return -tearStart * SplineParams::TearOffset(p.fractureSeed, corner % n, n); };
    auto endAt = [&](int32_t corner) { return pathLength - tearEnd * SplineParams::TearOffset(p.fractureSeed + 1u, corner % n, n); };

    constexpr int32_t SAMPLES = 64;
    const float minStrip = 0.35f * faceWidth;
    const float margin = 0.1f * faceWidth;
    int32_t stripCount = 0;
    for (int32_t j = 0; j < n; j++) {
        const float uc = static_cast<float>(j) + 0.5f;
        int32_t owners[SAMPLES];
        int32_t runs = 0;
        for (int32_t s = 0; s < SAMPLES; s++) {
            const int32_t o = owner(uc, pathLength * (static_cast<float>(s) + 0.5f) / static_cast<float>(SAMPLES));
            if (runs == 0 || owners[runs - 1] != o) { owners[runs++] = o; }
        }

        float lines[SAMPLES + 1][3];
        lines[0][0] = startAt(j);
        lines[0][2] = startAt(j + 1);
        lines[0][1] = (lines[0][0] + lines[0][2]) * 0.5f;
        lines[runs][0] = endAt(j);
        lines[runs][2] = endAt(j + 1);
        lines[runs][1] = (lines[runs][0] + lines[runs][2]) * 0.5f;
        for (int32_t r = 1; r < runs; r++) {
            const int32_t a = owners[r - 1];
            const int32_t b = owners[r];
            const float mid = bisect(a, b, uc) + 0.3f * faceWidth * (ShardRandom(p.shardSeed, static_cast<uint32_t>(j), static_cast<uint32_t>(100 + r)) - 0.5f);
            lines[r][0] = glm::clamp(bisect(a, b, static_cast<float>(j)), mid - 0.5f * faceWidth, mid + 0.5f * faceWidth);
            lines[r][1] = mid;
            lines[r][2] = glm::clamp(bisect(a, b, static_cast<float>(j + 1)), mid - 0.5f * faceWidth, mid + 0.5f * faceWidth);
        }

        // a strip too short to hold its own joins the strip before it, the first one the next; neighbours of one shard join up
        for (int32_t r = 0; r < runs && runs > 1;) {
            const bool bShort = lines[r + 1][1] - lines[r][1] < minStrip;
            const bool bSame = r + 1 < runs && owners[r] == owners[r + 1];
            if (!bShort && !bSame) {
                r++;
                continue;
            }
            const int32_t line = bSame || r == 0 ? r + 1 : r;
            const int32_t run = bSame ? r + 1 : (r == 0 ? 0 : r);
            for (int32_t m = line; m < runs; m++) {
                for (int32_t q = 0; q < 3; q++) { lines[m][q] = lines[m + 1][q]; }
            }
            for (int32_t m = run; m + 1 < runs; m++) { owners[m] = owners[m + 1]; }
            runs--;
            r = 0;
        }

        for (int32_t q = 0; q < 3; q++) {
            for (int32_t r = 1; r < runs; r++) { lines[r][q] = glm::max(lines[r][q], lines[r - 1][q] + margin); }
            for (int32_t r = runs - 1; r >= 1; r--) { lines[r][q] = glm::min(lines[r][q], lines[r + 1][q] - margin); }
        }

        for (int32_t r = 0; r < runs; r++) {
            SplineShardStrip& strip = out[stripCount++];
            strip.shard = owners[r];
            strip.column = j;
            for (int32_t q = 0; q < 3; q++) {
                strip.start[q] = lines[r][q];
                strip.end[q] = lines[r + 1][q];
            }
        }
    }
    return stripCount;
}

/**
 * Past either end the path runs on along the end tangent.
 * @param frames
 * @param along path distance of each frame
 * @param v
 * @return
 */
[[nodiscard]] inline Core::SplineFrame SplineFrameAtDistance(Core::Span<const Core::SplineFrame> frames, Core::Span<const float> along, float v)
{
    const size_t last = frames.Size() - 1;
    if (v <= 0.0f || last == 0) {
        Core::SplineFrame f = frames[0];
        f.pos += f.tangent * glm::min(v, 0.0f);
        return f;
    }
    if (v >= along[last]) {
        Core::SplineFrame f = frames[last];
        f.pos += f.tangent * (v - along[last]);
        return f;
    }
    size_t i = 0;
    while (i + 1 < last && along[i + 1] < v) { i++; }
    const float span = along[i + 1] - along[i];
    return Core::LerpSplineFrame(frames, static_cast<float>(i) + (span > 0.0f ? (v - along[i]) / span : 0.0f), false);
}

/**
 * @param f
 * @param u position around the profile in corner units
 * @param radius
 * @param sides
 * @return
 */
[[nodiscard]] inline Vec3 SplineShardPoint(const Core::SplineFrame& f, float u, float radius, int32_t sides)
{
    const float c0 = glm::floor(u);
    const float t = u - c0;
    const float step = glm::two_pi<float>() / static_cast<float>(sides);
    const glm::vec2 a{glm::cos(c0 * step), glm::sin(c0 * step)};
    const glm::vec2 b{glm::cos((c0 + 1.0f) * step), glm::sin((c0 + 1.0f) * step)};
    const glm::vec2 q = glm::mix(a, b, t) * radius;
    return f.pos + q.x * f.rRight + q.y * f.rUp;
}
}

#endif //WILL_ENGINE_SPLINE_SHARDS_H
