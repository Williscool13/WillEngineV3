//
// Created by William on 2026-07-03.
//

#include "collider_generation.h"

#include <algorithm>
#include <cmath>
#include <glm/gtc/quaternion.hpp>

#include "core/containers/inline_vector.h"
#include "core/math/constants.h"
#include "assets/resources/font/font.h"
#include "assets/resources/font/text3d_layout.h"

namespace Assets
{
static Quat BasisToQuat(const Vec3& x, const Vec3& y, const Vec3& z)
{
    return glm::normalize(glm::quat_cast(Mat3(x, y, z)));
}

/** Orthonormal box basis whose local Z follows `dir`, local X near `rRight`, local Y near `rUp`. */
static Quat SegmentBoxRotation(const Vec3& dir, const Vec3& rRight, const Vec3& rUp)
{
    Vec3 z = dir;
    Vec3 x = rRight - z * glm::dot(rRight, z);
    if (glm::length(x) < DIRECTION_EPSILON) {
        x = rUp - z * glm::dot(rUp, z);
    }
    if (glm::length(x) < DIRECTION_EPSILON) {
        return Quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
    x = glm::normalize(x);
    Vec3 y = glm::normalize(glm::cross(z, x));
    x = glm::cross(y, z);
    return BasisToQuat(x, y, z);
}

void BuildSplineColliderPrimitives(const SplineParams& p, Core::Span<const Core::SplineFrame> frames, Core::Vector<SplineColliderPrimitive>& out)
{
    const int totalRings = static_cast<int>(frames.Size());
    if (totalRings < 2) { return; }

    const bool bClosed = p.spline.bClosed;
    const bool bTube = p.profile.type == SplineProfileType::Tube;
    const float halfW = bTube ? p.radius : std::max(0.001f, p.profile.width * 0.5f);
    const float halfH = bTube ? p.radius : std::max(0.001f, p.profile.height * 0.5f);

    const Vec3 worldUp{0.0f, 1.0f, 0.0f};
    auto horizAxes = [&](const Core::SplineFrame& f, Vec3& across, Vec3& fwd) {
        fwd = f.tangent - worldUp * glm::dot(f.tangent, worldUp);
        if (glm::length(fwd) < DIRECTION_EPSILON) { fwd = f.rRight - worldUp * glm::dot(f.rRight, worldUp); }
        fwd = (glm::length(fwd) < DIRECTION_EPSILON) ? Vec3{0.0f, 0.0f, 1.0f} : glm::normalize(fwd);
        across = glm::normalize(glm::cross(worldUp, fwd));
    };

    const bool bUpright = p.profile.type == SplineProfileType::Wall;
    auto laneCenter = [&](const Core::SplineFrame& f, Vec2 off) -> Vec3 {
        if (p.railing.bEnabled || bUpright) {
            Vec3 across, fwd;
            horizAxes(f, across, fwd);
            return f.pos + (off.x + (p.railing.bEnabled ? p.railing.lateralOffset : 0.0f)) * across + off.y * worldUp;
        }
        return f.pos + off.x * f.rRight + off.y * f.rUp;
    };

    Core::InlineVector<Vec2, 8> laneOffsets{};
    if (p.railing.bEnabled) {
        for (int li = 0; li < static_cast<int>(p.railing.lanes.Size()); li++) { laneOffsets.PushBack(p.railing.lanes[li]); }
    }
    else {
        laneOffsets.PushBack(Vec2{0.0f, 0.0f});
    }

    // Main sweep: one box (or capsule for Tube) per ring-to-ring segment, per lane.
    const int stitchCount = bClosed ? totalRings : totalRings - 1;
    size_t primBound = laneOffsets.Size() * static_cast<size_t>(stitchCount);
    if (p.railing.bEnabled && p.railing.lanes.Size() == 2 && p.bCrossPlanks) { primBound += static_cast<size_t>(stitchCount / std::max(1, p.crossPlankInterval)) + 1; }
    if (p.railing.bEnabled && p.railing.bPosts) { primBound += static_cast<size_t>(static_cast<float>(totalRings) / p.railing.PostSpacing()) + 1; }
    out.Reserve(out.Size() + primBound);
    const float lift = bUpright ? halfH : 0.0f;
    for (int rail = 0; rail < static_cast<int>(laneOffsets.Size()); rail++) {
        const Vec2 laneScale = p.railing.bEnabled ? p.railing.LaneScale(static_cast<size_t>(rail)) : Vec2{1.0f, 1.0f};
        const Vec2 laneOff = laneOffsets[rail] + Vec2{0.0f, lift * laneScale.y};
        for (int i = 0; i < stitchCount; i++) {
            const int nextRing = bClosed ? (i + 1) % totalRings : i + 1;
            const Vec3 c0 = laneCenter(frames[i], laneOff);
            const Vec3 c1 = laneCenter(frames[nextRing], laneOff);
            const Vec3 seg = c1 - c0;
            const float len = glm::length(seg);
            if (len < GEOMETRY_EPSILON) { continue; }
            const Vec3 dir = seg / len;
            const Vec3 mid = (c0 + c1) * 0.5f;

            SplineColliderPrimitive prim{};
            prim.position = mid;
            if (bTube) {
                prim.type = SplineColliderPrimitiveType::Capsule;
                prim.radius = p.radius * 0.5f * (laneScale.x + laneScale.y);
                prim.halfHeight = len * 0.5f;
                // Capsule axis is local Y; orient Y along the segment.
                Vec3 y = dir;
                Vec3 x = frames[i].rRight - y * glm::dot(frames[i].rRight, y);
                if (glm::length(x) < DIRECTION_EPSILON) { x = frames[i].rUp - y * glm::dot(frames[i].rUp, y); }
                x = glm::length(x) < DIRECTION_EPSILON ? Vec3{1.0f, 0.0f, 0.0f} : glm::normalize(x);
                const Vec3 z = glm::normalize(glm::cross(x, y));
                x = glm::cross(y, z);
                prim.rotation = BasisToQuat(x, y, z);
            }
            else {
                prim.type = SplineColliderPrimitiveType::Box;
                prim.halfExtents = Vec3(halfW * laneScale.x, halfH * laneScale.y, len * 0.5f);
                prim.rotation = SegmentBoxRotation(dir, frames[i].rRight, frames[i].rUp);
                if (bUpright) {
                    Vec3 across, fwd;
                    horizAxes(frames[i], across, fwd);
                    prim.halfExtents.y *= glm::sqrt(glm::max(1.0f - dir.y * dir.y, 0.0f));
                    prim.rotation = SegmentBoxRotation(dir, across, worldUp);
                }
            }
            out.PushBack(prim);
        }
    }

    // Cross planks bridge exactly two lanes.
    if (p.railing.bEnabled && p.railing.lanes.Size() == 2 && p.bCrossPlanks) {
        const float plankThickness = std::max(0.001f, p.crossPlankThickness);
        const float halfLength = std::max(0.001f, p.crossPlankLength) * 0.5f;
        const int plankInterval = std::max(1, p.crossPlankInterval);
        const Vec2 laneA = p.railing.lanes[0];
        const Vec2 laneB = p.railing.lanes[1];

        const int plankMaxRing = bClosed ? totalRings : totalRings - 1;
        for (int i = 0; i < plankMaxRing; i += plankInterval) {
            Vec3 across, fwd;
            horizAxes(frames[i], across, fwd);
            const Vec3 centerA = laneCenter(frames[i], laneA) + p.crossPlankHeight * worldUp;
            const Vec3 centerB = laneCenter(frames[i], laneB) + p.crossPlankHeight * worldUp;
            const Vec3 acrossVec = centerB - centerA;
            const float acrossLen = glm::length(acrossVec);
            if (acrossLen < GEOMETRY_EPSILON) { continue; }
            const Vec3 xAxis = acrossVec / acrossLen; // plank long axis (lane A -> lane B)
            Vec3 zAxis = fwd - xAxis * glm::dot(fwd, xAxis);
            zAxis = glm::length(zAxis) < DIRECTION_EPSILON ? fwd : glm::normalize(zAxis);
            const Vec3 yAxis = glm::normalize(glm::cross(zAxis, xAxis)); // thickness (~world up)

            SplineColliderPrimitive prim{};
            prim.type = SplineColliderPrimitiveType::Box;
            prim.position = (centerA + centerB) * 0.5f - plankThickness * 0.5f * yAxis;
            prim.halfExtents = Vec3(acrossLen * 0.5f, plankThickness * 0.5f, halfLength);
            prim.rotation = BasisToQuat(xAxis, yAxis, zAxis);
            out.PushBack(prim);
        }
    }

    // Vertical posts (balusters), plumb along world up.
    if (p.railing.bEnabled && p.railing.bPosts) {
        const float pb = p.railing.postBottom;
        const float pt = p.railing.postTop;
        const float railWidth = (bTube ? 2.0f * p.radius : std::max(p.profile.width, p.profile.height)) * p.railing.MinLaneScale();
        const float hw = std::max(0.001f, std::min(p.railing.postSize.x, railWidth)) * 0.5f;
        const float hd = std::max(0.001f, std::min(p.railing.postSize.y, railWidth)) * 0.5f;
        const bool bRound = p.railing.postShape != SplinePostShape::Box;

        const float postSpacing = p.railing.PostSpacing();
        const float lastRing = static_cast<float>(totalRings - 1);
        const float postEnd = bClosed ? static_cast<float>(totalRings) - POSITION_EPSILON : lastRing + POSITION_EPSILON;
        for (int k = 0; static_cast<float>(k) * postSpacing < postEnd; k++) {
            const float t = static_cast<float>(k) * postSpacing;
            const Core::SplineFrame f = Core::LerpSplineFrame(frames, t, bClosed);
            Vec3 u, w;
            horizAxes(f, u, w);
            Vec3 postBase = f.pos + (p.railing.lateralOffset + p.railing.postLateral) * u;
            const float tuck = bRound ? hw : hd;
            if (!bClosed && totalRings > 1) {
                if (k == 0) { postBase += tuck * glm::normalize(frames[1].pos - frames[0].pos); }
                else if (std::abs(t - lastRing) < POSITION_EPSILON) { postBase += tuck * glm::normalize(frames[totalRings - 2].pos - frames[totalRings - 1].pos); }
            }
            const float halfY = std::max(0.001f, std::abs(pt - pb) * 0.5f);

            SplineColliderPrimitive prim{};
            prim.position = postBase + (pb + pt) * 0.5f * worldUp;
            prim.rotation = BasisToQuat(u, worldUp, w);
            switch (p.railing.postShape) {
                case SplinePostShape::Box:
                    prim.type = SplineColliderPrimitiveType::Box;
                    prim.halfExtents = Vec3(hw, halfY, hd);
                    break;
                case SplinePostShape::Cylinder:
                    prim.type = SplineColliderPrimitiveType::Cylinder;
                    prim.radius = hw;
                    prim.halfHeight = halfY;
                    break;
                case SplinePostShape::Capsule:
                    prim.type = SplineColliderPrimitiveType::Capsule;
                    prim.radius = std::min(hw, halfY);
                    prim.halfHeight = std::max(0.001f, halfY - prim.radius);
                    break;
            }
            out.PushBack(prim);
        }
    }
}

bool CanBuildHollowSplineCollider(const SplineParams& params)
{
    return params.profile.type == SplineProfileType::Tube && !params.railing.bEnabled;
}

void BuildHollowSplineColliderMesh(const SplineParams& p, Core::Span<const Core::SplineFrame> frames, float thickness, Core::TlsfAllocator* scratch, Core::Vector<Vec3>& outPositions, Core::Vector<uint32_t>& outIndices)
{
    const int totalRings = static_cast<int>(frames.Size());
    if (totalRings < 2) { return; }

    const bool bClosed = p.spline.bClosed;
    const int segs = std::max(1, p.segmentsPerSpan);
    const int sides = std::max(3, p.sides);
    constexpr float MITRE_SPLIT_COS = 0.866f;
    const bool bLinear = p.spline.mode == Core::SplineMode::Linear;

    struct HollowRing
    {
        Core::SplineFrame frame;
        Vec3 mitre;
        bool bJoinNext;
    };
    Core::Vector<HollowRing> rings(scratch, Core::AllocTag::Physics);
    rings.Reserve(static_cast<size_t>(totalRings) * 2);
    bool bWrap = bClosed;
    HollowRing closing{};
    bool bHasClosing = false;
    for (int i = 0; i < totalRings; i++) {
        HollowRing out{frames[i], Vec3(0.0f), true};
        const bool bCorner = bLinear && i % segs == 0 && (bClosed || (i > 0 && i < totalRings - 1));
        if (bCorner) {
            const Core::SplineFrame& prev = frames[(i + totalRings - 1) % totalRings];
            const Vec3 sum = prev.tangent + frames[i].tangent;
            if (glm::length(sum) > 1e-3f) {
                out.mitre = glm::normalize(sum);
                if (glm::dot(prev.tangent, frames[i].tangent) < MITRE_SPLIT_COS) {
                    const float roll = glm::radians(p.rollAngle + frames[i].roll);
                    HollowRing in{frames[i], out.mitre, false};
                    in.frame.tangent = prev.tangent;
                    in.frame.rRight = glm::cos(roll) * prev.right + glm::sin(roll) * prev.up;
                    in.frame.rUp = -glm::sin(roll) * prev.right + glm::cos(roll) * prev.up;
                    if (i == 0) {
                        closing = in;
                        bHasClosing = true;
                    }
                    else {
                        rings.PushBack(in);
                    }
                }
            }
        }
        rings.PushBack(out);
    }
    if (bHasClosing) {
        rings.PushBack(closing);
        bWrap = false;
    }

    const int ringCount = static_cast<int>(rings.Size());
    const float wall = glm::max(thickness, 0.0f);
    const int shells = wall > 0.0f ? 2 : 1;
    const auto baseVertex = static_cast<uint32_t>(outPositions.Size());
    outPositions.Reserve(outPositions.Size() + static_cast<size_t>(ringCount) * sides * shells);
    for (int shell = 0; shell < shells; shell++) {
        const float radius = p.radius + (shell == 1 ? wall : 0.0f);
        for (int i = 0; i < ringCount; i++) {
            const Core::SplineFrame& f = rings[i].frame;
            const Vec3 mitre = rings[i].mitre;
            const float mitreFacing = glm::dot(f.tangent, mitre);
            for (int j = 0; j < sides; j++) {
                const float a = glm::two_pi<float>() * static_cast<float>(j) / static_cast<float>(sides);
                Vec3 offset = radius * (cosf(a) * f.rRight + sinf(a) * f.rUp);
                if (mitreFacing > 1e-3f) { offset -= f.tangent * (glm::dot(offset, mitre) / mitreFacing); }
                outPositions.PushBack(f.pos + offset);
            }
        }
    }
    auto vertex = [&](int shell, int ring, int side) { return baseVertex + static_cast<uint32_t>((shell * ringCount + ring) * sides + side); };
    // Winds each quad to face n, so the result does not depend on the handedness of the frame basis.
    auto addQuad = [&](uint32_t q0, uint32_t q1, uint32_t q2, uint32_t q3, const Vec3& n) {
        const Vec3 face = glm::cross(outPositions[q1] - outPositions[q0], outPositions[q2] - outPositions[q0]);
        if (glm::dot(face, n) < 0.0f) { std::swap(q1, q3); }
        for (const uint32_t index : {q0, q1, q2, q0, q2, q3}) { outIndices.PushBack(index); }
    };

    outIndices.Reserve(outIndices.Size() + static_cast<size_t>(ringCount) * sides * 12);
    for (int i = 0; i < ringCount; i++) {
        if (!rings[i].bJoinNext) { continue; }
        if (i == ringCount - 1 && !bWrap) { continue; }
        const int nextRing = (i + 1) % ringCount;
        for (int j = 0; j < sides; j++) {
            const int jn = (j + 1) % sides;
            const Vec3 radial = outPositions[vertex(0, i, j)] - rings[i].frame.pos;
            if (shells == 1) {
                addQuad(vertex(0, i, j), vertex(0, i, jn), vertex(0, nextRing, jn), vertex(0, nextRing, j), radial);
                addQuad(vertex(0, i, j), vertex(0, i, jn), vertex(0, nextRing, jn), vertex(0, nextRing, j), -radial);
                continue;
            }
            addQuad(vertex(0, i, j), vertex(0, i, jn), vertex(0, nextRing, jn), vertex(0, nextRing, j), -radial);
            addQuad(vertex(1, i, j), vertex(1, i, jn), vertex(1, nextRing, jn), vertex(1, nextRing, j), radial);
        }
    }
    if (shells == 2 && !bWrap) {
        for (const int i : {0, ringCount - 1}) {
            const Vec3 n = rings[i].frame.tangent * (i == 0 ? -1.0f : 1.0f);
            for (int j = 0; j < sides; j++) {
                const int jn = (j + 1) % sides;
                addQuad(vertex(0, i, j), vertex(0, i, jn), vertex(1, i, jn), vertex(1, i, j), n);
            }
        }
    }
}

static void HullPyramid(const PyramidParams& p, Core::Vector<Vec3>& out)
{
    Vec3 c[8];
    PyramidCorners(p, c);
    const int count = p.topScale <= POSITION_EPSILON ? 5 : 8;
    out.Reserve(out.Size() + count);
    for (int i = 0; i < count; ++i) { out.PushBack(c[i]); }
}

static void HullSlantedBeam(const SlantedBeamParams& p, Core::Vector<Vec3>& out)
{
    Vec3 c[8];
    SlantedBeamCorners(p, c);
    out.Reserve(out.Size() + 8);
    for (const Vec3& v : c) { out.PushBack(v); }
}

static void HullWedge(const WedgeParams& p, Core::Vector<Vec3>& out)
{
    // Corner pivot (matches GenerateWedge): the side profile in (z, y), extruded along X.
    const float sx = p.sizeX, sz = p.sizeZ;
    const float b = glm::max(p.baseHeight, 0.0f);
    const float top = b + p.sizeY;
    Vec2 profile[5];
    int count = 0;
    profile[count++] = {0.0f, b};
    profile[count++] = {sz, top};
    if (WedgeIsSlab(p)) {
        const float t = p.slabThickness;
        profile[count++] = {sz, top - t};
        if (t < b) {
            profile[count++] = {0.0f, b - t};
        }
        else {
            profile[count++] = {(t - b) * sz / p.sizeY, 0.0f};
        }
    }
    else {
        profile[count++] = {sz, 0.0f};
    }
    const bool bFloorFoot = !WedgeIsSlab(p) || p.slabThickness > b + GEOMETRY_EPSILON;
    if (bFloorFoot && b > 0.0f) { profile[count++] = {0.0f, 0.0f}; }
    out.Reserve(out.Size() + static_cast<size_t>(count) * 2);
    for (int i = 0; i < count; ++i) {
        out.PushBack(Vec3(0.0f, profile[i].y, profile[i].x));
        out.PushBack(Vec3(sx, profile[i].y, profile[i].x));
    }
}

static void HullRing(float y, float radius, int slices, Core::Vector<Vec3>& out)
{
    const float twoPi = 2.0f * glm::pi<float>();
    for (int j = 0; j < slices; j++) {
        const float a = static_cast<float>(j) / static_cast<float>(slices) * twoPi;
        out.PushBack(Vec3(std::cos(a) * radius, y, std::sin(a) * radius));
    }
}

static void HullCone(const ConeParams& p, Core::Vector<Vec3>& out)
{
    // Base at y=0, apex at y=height (matches GenerateCone).
    const int slices = glm::clamp(p.slices, 3, 32);
    out.Reserve(out.Size() + slices * 2);
    HullRing(0.0f, p.radius, slices, out);
    const float topRadius = std::min(p.topRadius, p.radius);
    if (topRadius > POSITION_EPSILON) {
        HullRing(p.height, topRadius, slices, out);
    }
    else {
        out.PushBack(Vec3(0.0f, p.height, 0.0f));
    }
}

static void HullHemisphere(const HemisphereParams& p, Core::Vector<Vec3>& out)
{
    // Dome base at y=0 (radius r), pole at y=r (matches GenerateHemisphere).
    const int slices = glm::clamp(p.slices, 3, 24);
    const float r = p.radius;
    const float h = r * std::max(0.01f, p.heightScale);
    const int stacks = 3;
    out.Reserve(out.Size() + static_cast<size_t>(slices) * stacks + 1);
    for (int i = 0; i < stacks; i++) {
        const float phi = glm::pi<float>() * 0.5f * static_cast<float>(i) / static_cast<float>(stacks); // 0 (base) -> pi/2 (near pole)
        HullRing(h * std::sin(phi), r * std::cos(phi), slices, out);
    }
    out.PushBack(Vec3(0.0f, h, 0.0f));
}

static void PushBoxPrim(const Vec3& center, const Vec3& halfExtents, const Quat& rotation, Core::Vector<SplineColliderPrimitive>& out)
{
    SplineColliderPrimitive prim{};
    prim.type = SplineColliderPrimitiveType::Box;
    prim.position = center;
    prim.halfExtents = halfExtents;
    prim.rotation = rotation;
    out.PushBack(prim);
}

static void PushCapsulePrim(const Vec3& a, const Vec3& b, float radius, Core::Vector<SplineColliderPrimitive>& out)
{
    const Vec3 seg = b - a;
    const float len = glm::length(seg);
    if (len < GEOMETRY_EPSILON) { return; }
    const Vec3 y = seg / len; // capsule axis is local Y
    const Vec3 ref = (std::abs(y.x) < 0.9f) ? Vec3(1.0f, 0.0f, 0.0f) : Vec3(0.0f, 0.0f, 1.0f);
    const Vec3 x = glm::normalize(glm::cross(ref, y));
    const Vec3 z = glm::cross(x, y);

    SplineColliderPrimitive prim{};
    prim.type = SplineColliderPrimitiveType::Capsule;
    prim.position = (a + b) * 0.5f;
    prim.radius = radius;
    prim.halfHeight = len * 0.5f;
    prim.rotation = BasisToQuat(x, y, z);
    out.PushBack(prim);
}

static void PushHullPrim(Core::Span<const Vec3> verts, Core::Vector<SplineColliderPrimitive>& outPrims, Core::Vector<Vec3>& outPositions)
{
    SplineColliderPrimitive prim{};
    prim.type = SplineColliderPrimitiveType::ConvexHull;
    prim.hullOffset = static_cast<uint32_t>(outPositions.Size());
    prim.hullCount = static_cast<uint32_t>(verts.Size());
    outPositions.Reserve(outPositions.Size() + verts.Size());
    for (size_t i = 0; i < verts.Size(); i++) { outPositions.PushBack(verts[i]); }
    outPrims.PushBack(prim);
}

// Box-per-step (X-extruded, corner pivot); mirrors par_shapes_create_staircase.
static void CompoundStaircase(const StaircaseParams& p, Core::Vector<SplineColliderPrimitive>& out, Core::Vector<Vec3>& outPositions)
{
    const int steps = p.stepCount;
    if (steps < 1) { return; }
    const float stepDepth = StaircaseTotalDepth(p) / static_cast<float>(steps);
    const float hw = p.width * 0.5f;
    const bool bSlab = StaircaseIsSlab(p);
    const bool bSkewed = StaircaseIsSkewed(p);
    auto skew = [&](Vec3* points, int count) {
        for (int c = 0; c < count; ++c) { points[c].x = StaircaseSkewX(p, points[c].x, points[c].z); }
    };
    out.Reserve(out.Size() + steps);
    for (int i = 0; i < steps; i++) {
        const float yTop = StaircaseStepTop(p, i);
        const float zMin = static_cast<float>(i) * stepDepth;
        if (!bSlab && !bSkewed) {
            PushBoxPrim(Vec3(hw, yTop * 0.5f, zMin + stepDepth * 0.5f), Vec3(hw, yTop * 0.5f, stepDepth * 0.5f), Quat(1.0f, 0.0f, 0.0f, 0.0f), out);
            continue;
        }
        Vec3 points[12];
        int count = 0;
        if (!bSlab) {
            for (const float x : {0.0f, p.width}) {
                for (const float z : {zMin, zMin + stepDepth}) {
                    points[count++] = Vec3(x, 0.0f, z);
                    points[count++] = Vec3(x, yTop, z);
                }
            }
        }
        else {
            float breaks[4];
            const int32_t breakCount = StaircaseUndersideBreaks(p, zMin, zMin + stepDepth, breaks);
            for (const float x : {0.0f, p.width}) {
                points[count++] = Vec3(x, yTop, zMin);
                points[count++] = Vec3(x, yTop, zMin + stepDepth);
                for (int32_t k = 0; k < breakCount; ++k) { points[count++] = Vec3(x, StaircaseUndersideHeight(p, breaks[k]), breaks[k]); }
            }
        }
        if (bSkewed) { skew(points, count); }
        PushHullPrim(Core::Span<const Vec3>(points, static_cast<size_t>(count)), out, outPositions);
    }

    if (!StaircaseHasSideWalls(p)) { return; }
    const float start = glm::max(p.sideWallStart, 0.0f);
    float breaks[4];
    const int32_t breakCount = StaircaseUndersideBreaks(p, start, StaircaseTotalDepth(p), breaks);
    auto addWall = [&](float x0, float x1) {
        for (int32_t k = 0; k + 1 < breakCount; ++k) {
            Vec3 points[8];
            int count = 0;
            for (const float z : {breaks[k], breaks[k + 1]}) {
                for (const float x : {x0, x1}) {
                    points[count++] = Vec3(x, StaircaseUndersideHeight(p, z), z);
                    points[count++] = Vec3(x, StaircaseLineHeight(p, z) + p.sideWallHeight, z);
                }
            }
            if (bSkewed) { skew(points, count); }
            PushHullPrim(Core::Span<const Vec3>(points, 8), out, outPositions);
        }
    };
    if (p.bSideWallNegX) { addWall(-p.sideWallThickness, 0.0f); }
    if (p.bSideWallPosX) { addWall(p.width, p.width + p.sideWallThickness); }
}

// One ConvexHull per tread (an annular sector: narrow inner, wide outer); mirrors GenerateSpiralStaircase (center pivot, XZ helix around Y). Plus optional cylinder column.
static void CompoundSpiralStaircase(const SpiralStaircaseParams& p, Core::Vector<SplineColliderPrimitive>& out, Core::Vector<Vec3>& outPositions)
{
    const int steps = p.stepCount;
    if (steps <= 0) { return; }
    const int seg = std::max(1, p.arcSegments);
    const float ro = std::max(0.05f, p.outerRadius);
    const float ri = glm::clamp(p.centerColumnRadius, 0.001f, ro - 0.01f);
    const float stepH = std::max(0.001f, p.bSpecifyStepHeight ? p.stepHeight : p.totalHeight / static_cast<float>(steps));
    const float thick = glm::clamp(p.treadThickness, 0.001f, stepH);
    const float dStep = glm::radians(p.bSpecifyDegreesPerStep ? p.degreesPerStep : p.totalSweep / static_cast<float>(steps));
    const float heightPerRad = stepH / std::max(dStep, DIVISION_EPSILON);
    const int subdiv = seg; // one hull per arc-segment so the inner/outer edges facet along the arc, matching the render tread (ramp mode also needs this for the helicoid slope)
    out.Reserve(out.Size() + static_cast<size_t>(steps) * subdiv + 1);
    outPositions.Reserve(outPositions.Size() + static_cast<size_t>(steps) * subdiv * 8);

    for (int i = 0; i < steps; i++) {
        const float a0 = static_cast<float>(i) * dStep;
        const float ytStep = static_cast<float>(i + 1) * stepH;
        for (int s = 0; s < subdiv; s++) {
            const float as = a0 + dStep * static_cast<float>(s) / static_cast<float>(subdiv);
            const float an = a0 + dStep * static_cast<float>(s + 1) / static_cast<float>(subdiv);
            const Vec3 ds(std::cos(as), 0.0f, std::sin(as));
            const Vec3 dn(std::cos(an), 0.0f, std::sin(an));
            const float topS = p.bRamp ? as * heightPerRad : ytStep;
            const float topN = p.bRamp ? an * heightPerRad : ytStep;
            // 8 corners in box-corner order: top quad [0..3], bottom quad [4..7].
            const Vec3 corners[8] = {
                ds * ri + Vec3(0.0f, topS, 0.0f),
                ds * ro + Vec3(0.0f, topS, 0.0f),
                dn * ro + Vec3(0.0f, topN, 0.0f),
                dn * ri + Vec3(0.0f, topN, 0.0f),
                ds * ri + Vec3(0.0f, topS - thick, 0.0f),
                ds * ro + Vec3(0.0f, topS - thick, 0.0f),
                dn * ro + Vec3(0.0f, topN - thick, 0.0f),
                dn * ri + Vec3(0.0f, topN - thick, 0.0f),
            };
            PushHullPrim(Core::Span<const Vec3>(corners, 8), out, outPositions);
        }
    }

    if (p.bShowCenterColumn) {
        const float colTop = static_cast<float>(steps) * stepH;
        SplineColliderPrimitive col{};
        col.type = SplineColliderPrimitiveType::Cylinder;
        col.radius = ri;
        col.halfHeight = colTop * 0.5f;
        col.position = Vec3(0.0f, colTop * 0.5f, 0.0f);
        out.PushBack(col);
    }
}

static void CompoundPipe(const PipeParams& p, Core::Vector<SplineColliderPrimitive>& out, Core::Vector<Vec3>& outPositions)
{
    PipeArcCorner corners[MAX_PIPE_SLICES + 2];
    const int N = p.ArcCorners(corners) - 1;
    const float ro = std::max(0.01f, p.outerRadius);
    const float ri = std::max(0.001f, std::min(p.innerRadius, ro - 0.001f));
    const float hh = p.height * 0.5f;
    auto ring = [&](int j, float r, float y) { return Vec3{std::cos(corners[j].angle) * r * corners[j].scale, y, std::sin(corners[j].angle) * r * corners[j].scale}; };
    out.Reserve(out.Size() + N);
    for (int j = 0; j < N; j++) {
        Vec3 facet[8];
        int count = 0;
        for (const float y : {-hh, hh}) {
            for (const float r : {ri, ro}) {
                facet[count++] = ring(j, r, y);
                facet[count++] = ring(j + 1, r, y);
            }
        }
        PushHullPrim(Core::Span<const Vec3>(facet, 8), out, outPositions);
    }

    const float capDepth = p.CapDepth();
    for (const bool bTop : {true, false}) {
        if (!(bTop ? p.bCapTop : p.bCapBottom)) { continue; }
        const float y0 = bTop ? hh - capDepth : -hh;
        const float y1 = bTop ? hh : -hh + capDepth;
        if (!p.IsPartial()) {
            SplineColliderPrimitive plug{};
            plug.type = SplineColliderPrimitiveType::Cylinder;
            plug.radius = ri;
            plug.halfHeight = 0.5f * (y1 - y0);
            plug.position = Vec3(0.0f, 0.5f * (y0 + y1), 0.0f);
            out.PushBack(plug);
            continue;
        }
        // A partial plug is one wedge per facet so its open ends match the render caps.
        for (int j = 0; j < N; j++) {
            const Vec3 wedge[6] = {
                {0.0f, y0, 0.0f}, ring(j, ri, y0), ring(j + 1, ri, y0),
                {0.0f, y1, 0.0f}, ring(j, ri, y1), ring(j + 1, ri, y1),
            };
            PushHullPrim(Core::Span<const Vec3>(wedge, 6), out, outPositions);
        }
    }
}

// Ring of capsules following the main ring; mirrors GenerateTorus (main circle in XY plane, tube radius = ringRadius*clamp(tube/ring,0.1,0.99)).
// par_shapes maps `stacks` to the main ring (theta) and `slices` to the tube cross-section, so the ring resolution comes from stacks.
static void CompoundTorus(const TorusParams& p, Core::Vector<SplineColliderPrimitive>& out)
{
    const int N = glm::clamp(p.stacks, 3, 48);
    const float rr = std::max(0.01f, p.ringRadius);
    const float tr = std::max(0.001f, p.tubeRadius);
    const float tube = rr * glm::clamp(tr / rr, 0.1f, 0.99f);
    const float twoPi = 2.0f * glm::pi<float>();
    out.Reserve(out.Size() + N);
    for (int j = 0; j < N; j++) {
        const float t0 = twoPi * static_cast<float>(j) / static_cast<float>(N);
        const float t1 = twoPi * static_cast<float>(j + 1) / static_cast<float>(N);
        PushCapsulePrim(Vec3(std::cos(t0) * rr, std::sin(t0) * rr, 0.0f), Vec3(std::cos(t1) * rr, std::sin(t1) * rr, 0.0f), tube, out);
    }
}

// One ConvexHull wedge (annular sector) per slice; mirrors GenerateRing (thin slab at y=0). Wedges tile the annulus exactly (no gaps/overlap, unlike boxes). A solid disc (innerRadius=0) collapses to one thin cylinder.
static void CompoundRing(const RingParams& p, Core::Vector<SplineColliderPrimitive>& out, Core::Vector<Vec3>& outPositions)
{
    const float ro = std::max(0.01f, p.outerRadius);
    const float ri = glm::clamp(p.innerRadius, 0.0f, ro - 0.001f);
    const float hh = 0.02f;
    if (ri <= POSITION_EPSILON) {
        SplineColliderPrimitive col{};
        col.type = SplineColliderPrimitiveType::Cylinder;
        col.radius = ro;
        col.halfHeight = hh;
        out.PushBack(col);
        return;
    }
    const int N = glm::clamp(p.slices, 3, 64);
    const float twoPi = 2.0f * glm::pi<float>();
    out.Reserve(out.Size() + N);
    outPositions.Reserve(outPositions.Size() + static_cast<size_t>(N) * 8);
    for (int j = 0; j < N; j++) {
        const float a0 = twoPi * static_cast<float>(j) / static_cast<float>(N);
        const float a1 = twoPi * static_cast<float>(j + 1) / static_cast<float>(N);
        const Vec3 ds(std::cos(a0), 0.0f, std::sin(a0));
        const Vec3 dn(std::cos(a1), 0.0f, std::sin(a1));
        const Vec3 top(0.0f, hh, 0.0f);
        const Vec3 bot(0.0f, -hh, 0.0f);
        const Vec3 corners[8] = {
            ds * ri + top, ds * ro + top, dn * ro + top, dn * ri + top,
            ds * ri + bot, ds * ro + bot, dn * ro + bot, dn * ri + bot,
        };
        PushHullPrim(Core::Span<const Vec3>(corners, 8), out, outPositions);
    }
}

// Box-per-segment along the arch band; mirrors GenerateArch (outer/inner XY contours extruded in Z).
static void CompoundArch(const ArchParams& p, Core::Vector<SplineColliderPrimitive>& out)
{
    const int N = std::max(1, p.sides);
    const float outerR = p.width * 0.5f;
    const float innerR = std::max(0.01f, outerR - p.thickness);
    const float legH = std::max(0.0f, p.height - outerR);
    const float depth = p.depth;
    const float pi = glm::pi<float>();

    Core::InlineVector<Vec2, 80> outerC{};
    Core::InlineVector<Vec2, 80> innerC{};
    outerC.PushBack(Vec2(outerR, 0.0f));
    innerC.PushBack(Vec2(innerR, 0.0f));
    if (N == 1) {
        outerC.PushBack(Vec2(outerR, legH));
        outerC.PushBack(Vec2(outerR, legH + outerR));
        outerC.PushBack(Vec2(-outerR, legH + outerR));
        outerC.PushBack(Vec2(-outerR, legH));
        innerC.PushBack(Vec2(innerR, legH));
        innerC.PushBack(Vec2(innerR, legH + innerR));
        innerC.PushBack(Vec2(-innerR, legH + innerR));
        innerC.PushBack(Vec2(-innerR, legH));
    }
    else {
        for (int i = 0; i <= N; i++) {
            const float th = pi * static_cast<float>(i) / static_cast<float>(N);
            outerC.PushBack(Vec2(outerR * std::cos(th), legH + outerR * std::sin(th)));
            innerC.PushBack(Vec2(innerR * std::cos(th), legH + innerR * std::sin(th)));
        }
    }
    outerC.PushBack(Vec2(-outerR, 0.0f));
    innerC.PushBack(Vec2(-innerR, 0.0f));

    const int M = static_cast<int>(outerC.Size());
    const Vec3 zAxis(0.0f, 0.0f, 1.0f);
    out.Reserve(out.Size() + (M - 1) + ((p.bFillCorners && N >= 2) ? 2 * N + 2 : 0));
    for (int i = 0; i + 1 < M; i++) {
        const Vec2 mo = (outerC[i] + outerC[i + 1]) * 0.5f;
        const Vec2 mi = (innerC[i] + innerC[i + 1]) * 0.5f;
        const Vec2 center2 = (mo + mi) * 0.5f;
        const Vec2 radial2 = mo - mi;
        const float radialLen = glm::length(radial2);
        const Vec2 tang2 = ((outerC[i + 1] + innerC[i + 1]) - (outerC[i] + innerC[i])) * 0.5f;
        const float tangLen = glm::length(tang2);
        if (radialLen < GEOMETRY_EPSILON || tangLen < GEOMETRY_EPSILON) { continue; }
        const Vec3 xAxis(glm::normalize(radial2), 0.0f);
        const Vec3 yAxis = glm::cross(zAxis, xAxis); // in-plane, perpendicular to radial (unit)
        PushBoxPrim(Vec3(center2.x, center2.y, depth * 0.5f), Vec3(radialLen * 0.5f, tangLen * 0.5f, depth * 0.5f), BasisToQuat(xAxis, yAxis, zAxis), out);
    }

    if (p.bFillCorners && N >= 2) {
        const Vec2 cornerR(outerR, legH + outerR);
        const Vec2 cornerL(-outerR, legH + outerR);
        const auto addCornerBox = [&](const Vec2& A, const Vec2& B, const Vec2& corner) {
            const Vec2 segMid = (A + B) * 0.5f;
            const Vec2 center2 = (segMid + corner) * 0.5f;
            const Vec2 radial2 = corner - segMid;
            const float radialLen = glm::length(radial2);
            const Vec2 tang2 = B - A;
            const float tangLen = glm::length(tang2);
            if (radialLen < GEOMETRY_EPSILON || tangLen < GEOMETRY_EPSILON) { return; }
            const Vec3 xAxis(glm::normalize(radial2), 0.0f);
            const Vec3 yAxis = glm::cross(zAxis, xAxis);
            PushBoxPrim(Vec3(center2.x, center2.y, depth * 0.5f), Vec3(radialLen * 0.5f, tangLen * 0.5f, depth * 0.5f), BasisToQuat(xAxis, yAxis, zAxis), out);
        };
        for (int i = 0; i < N; i++) {
            const float th0 = pi * static_cast<float>(i) / static_cast<float>(N);
            const float th1 = pi * static_cast<float>(i + 1) / static_cast<float>(N);
            const Vec2 A(outerR * std::cos(th0), legH + outerR * std::sin(th0));
            const Vec2 B(outerR * std::cos(th1), legH + outerR * std::sin(th1));
            if (A.x >= 0.0f && B.x >= 0.0f) {
                addCornerBox(A, B, cornerR);
            }
            else if (A.x <= 0.0f && B.x <= 0.0f) {
                addCornerBox(A, B, cornerL);
            }
            else {
                const Vec2 mid = (A + B) * 0.5f;
                addCornerBox(A, mid, cornerR);
                addCornerBox(mid, B, cornerL);
            }
        }
    }
}

// par_shapes platonic vertex tables (native coords; the generators scale by `radius`).
static const float ICOSA_VERTS[12 * 3] = {
    0.000f, 0.000f, 1.000f, 0.894f, 0.000f, 0.447f, 0.276f, 0.851f, 0.447f, -0.724f, 0.526f, 0.447f,
    -0.724f, -0.526f, 0.447f, 0.276f, -0.851f, 0.447f, 0.724f, 0.526f, -0.447f, -0.276f, 0.851f, -0.447f,
    -0.894f, 0.000f, -0.447f, -0.276f, -0.851f, -0.447f, 0.724f, -0.526f, -0.447f, 0.000f, 0.000f, -1.000f,
};
static const float DODECA_VERTS[20 * 3] = {
    0.607f, 0.000f, 0.795f, 0.188f, 0.577f, 0.795f, -0.491f, 0.357f, 0.795f, -0.491f, -0.357f, 0.795f,
    0.188f, -0.577f, 0.795f, 0.982f, 0.000f, 0.188f, 0.304f, 0.934f, 0.188f, -0.795f, 0.577f, 0.188f,
    -0.795f, -0.577f, 0.188f, 0.304f, -0.934f, 0.188f, 0.795f, 0.577f, -0.188f, -0.304f, 0.934f, -0.188f,
    -0.982f, 0.000f, -0.188f, -0.304f, -0.934f, -0.188f, 0.795f, -0.577f, -0.188f, 0.491f, 0.357f, -0.795f,
    -0.188f, 0.577f, -0.795f, -0.607f, 0.000f, -0.795f, -0.188f, -0.577f, -0.795f, 0.491f, -0.357f, -0.795f,
};
static const float OCTA_VERTS[6 * 3] = {
    0.000f, 0.000f, 1.000f, 1.000f, 0.000f, 0.000f, 0.000f, 1.000f, 0.000f,
    -1.000f, 0.000f, 0.000f, 0.000f, -1.000f, 0.000f, 0.000f, 0.000f, -1.000f,
};
static const float TETRA_VERTS[4 * 3] = {
    0.000f, 1.333f, 0.000f, 0.943f, 0.000f, 0.000f, -0.471f, 0.000f, 0.816f, -0.471f, 0.000f, -0.816f,
};

// remapZUp mirrors the generator's Z-up -> Y-up remap {px, pz, -py}; tetra is already Y-up.
static void HullPlatonic(const float* verts, int count, float r, bool remapZUp, Core::Vector<Vec3>& out)
{
    out.Reserve(out.Size() + count);
    for (int i = 0; i < count; i++) {
        const float px = verts[i * 3 + 0], py = verts[i * 3 + 1], pz = verts[i * 3 + 2];
        out.PushBack(remapZUp ? Vec3(px, pz, -py) * r : Vec3(px, py, pz) * r);
    }
}

// Extruded convex door profile (front + back rings); mirrors GenerateDoor's poly construction.
static void HullDoor(const DoorParams& p, Core::Vector<Vec3>& out)
{
    const float w = p.width, h = p.height, d = p.depth, hA = p.archHeight;
    const int sides = std::max(2, p.sides);
    if (w <= 0.0f || h <= 0.0f || d <= 0.0f || hA < 0.0f || hA >= h) { return; }

    const float archStart = h - hA;
    float arcR = 0.0f, thetaStart = 0.0f, thetaEnd = glm::pi<float>();
    Vec2 arcCen(w * 0.5f, archStart);
    if (hA > 0.0f) {
        const float arcC = (w * w * 0.25f - hA * hA) / (2.0f * hA);
        arcCen = Vec2(w * 0.5f, archStart - arcC);
        arcR = hA + arcC;
        thetaStart = std::atan2(arcC, w * 0.5f);
        thetaEnd = glm::pi<float>() - thetaStart;
    }

    Core::InlineVector<Vec2, 40> poly{};
    poly.PushBack(Vec2(0.0f, 0.0f));
    const float seamX = p.bHalf ? w * 0.5f - p.gap : w;
    poly.PushBack(Vec2(seamX, 0.0f));
    if (hA > 0.0f) {
        const float arcFrom = p.bHalf ? std::acos(glm::clamp(-p.gap / arcR, -1.0f, 1.0f)) : thetaStart;
        for (int i = 0; i <= sides; i++) {
            const float t = static_cast<float>(i) / static_cast<float>(sides);
            const float theta = arcFrom + (thetaEnd - arcFrom) * t;
            poly.PushBack(Vec2(arcCen.x + arcR * std::cos(theta), arcCen.y + arcR * std::sin(theta)));
        }
    }
    else {
        poly.PushBack(Vec2(seamX, h));
        poly.PushBack(Vec2(0.0f, h));
    }
    if (p.bFlip) {
        for (Vec2& pt : poly) { pt.x = -pt.x; }
    }
    out.Reserve(out.Size() + poly.Size() * 2);
    for (const Vec2& pt : poly) {
        out.PushBack(Vec3(pt.x, pt.y, 0.0f));
        out.PushBack(Vec3(pt.x, pt.y, d));
    }
}

// Greedy maximal-rectangle cover of the solid cells in GenerateWall's cut grid
static void CompoundWall(const WallParams& p, Core::Vector<SplineColliderPrimitive>& out)
{
    const float sx = p.sizeX, sy = p.sizeY, sz = p.sizeZ;
    if (sx <= 0.0f || sy <= 0.0f || sz <= 0.0f) { return; }

    struct Rect { float x0, y0, x1, y1; };
    Rect holes[WallParams::MAX_OPENINGS];
    int holeCount = 0;
    const int32_t count = glm::clamp(p.openingCount, 0, WallParams::MAX_OPENINGS);
    for (int32_t i = 0; i < count; i++) {
        const WallOpening& o = p.openings[i];
        const Rect r{glm::clamp(o.x, 0.0f, sx), glm::clamp(o.y, 0.0f, sy), glm::clamp(o.x + o.w, 0.0f, sx), glm::clamp(o.y + o.h, 0.0f, sy)};
        if (r.x1 - r.x0 > GEOMETRY_EPSILON && r.y1 - r.y0 > GEOMETRY_EPSILON) { holes[holeCount++] = r; }
    }

    constexpr int MAX_CUTS = 2 + 2 * WallParams::MAX_OPENINGS;
    float xs[MAX_CUTS], ys[MAX_CUTS];
    int xn = 0, yn = 0;
    auto insertCut = [](float* arr, int& n, float v) {
        for (int i = 0; i < n; i++) {
            if (glm::abs(arr[i] - v) < GEOMETRY_EPSILON) { return; }
            if (v < arr[i]) {
                for (int j = n; j > i; j--) { arr[j] = arr[j - 1]; }
                arr[i] = v;
                n++;
                return;
            }
        }
        arr[n++] = v;
    };
    insertCut(xs, xn, 0.0f);
    insertCut(xs, xn, sx);
    insertCut(ys, yn, 0.0f);
    insertCut(ys, yn, sy);
    for (int i = 0; i < holeCount; i++) {
        insertCut(xs, xn, holes[i].x0);
        insertCut(xs, xn, holes[i].x1);
        insertCut(ys, yn, holes[i].y0);
        insertCut(ys, yn, holes[i].y1);
    }

    const int cols = xn - 1, rows = yn - 1;
    out.Reserve(out.Size() + static_cast<size_t>(cols) * rows);
    bool solid[(MAX_CUTS - 1) * (MAX_CUTS - 1)];
    bool used[(MAX_CUTS - 1) * (MAX_CUTS - 1)] = {};
    for (int cy = 0; cy < rows; cy++) {
        for (int cx = 0; cx < cols; cx++) {
            const float mx = (xs[cx] + xs[cx + 1]) * 0.5f;
            const float my = (ys[cy] + ys[cy + 1]) * 0.5f;
            bool inHole = false;
            for (int i = 0; i < holeCount; i++) {
                if (mx > holes[i].x0 && mx < holes[i].x1 && my > holes[i].y0 && my < holes[i].y1) {
                    inHole = true;
                    break;
                }
            }
            solid[cy * cols + cx] = !inHole;
        }
    }

    for (int cy = 0; cy < rows; cy++) {
        for (int cx = 0; cx < cols; cx++) {
            if (!solid[cy * cols + cx] || used[cy * cols + cx]) { continue; }
            int cx1 = cx;
            while (cx1 + 1 < cols && solid[cy * cols + cx1 + 1] && !used[cy * cols + cx1 + 1]) { cx1++; }
            int cy1 = cy;
            bool grow = true;
            while (grow && cy1 + 1 < rows) {
                for (int x = cx; x <= cx1; x++) {
                    if (!solid[(cy1 + 1) * cols + x] || used[(cy1 + 1) * cols + x]) {
                        grow = false;
                        break;
                    }
                }
                if (grow) { cy1++; }
            }
            for (int y = cy; y <= cy1; y++) {
                for (int x = cx; x <= cx1; x++) { used[y * cols + x] = true; }
            }

            SplineColliderPrimitive prim{};
            prim.type = SplineColliderPrimitiveType::Box;
            prim.halfExtents = Vec3((xs[cx1 + 1] - xs[cx]) * 0.5f, (ys[cy1 + 1] - ys[cy]) * 0.5f, sz * 0.5f);
            prim.position = Vec3((xs[cx] + xs[cx1 + 1]) * 0.5f, (ys[cy] + ys[cy1 + 1]) * 0.5f, sz * 0.5f);
            out.PushBack(prim);
        }
    }
}

// One oriented box per member (local Y along the member), mirrors GenerateLattice's membership exactly.
static void CompoundLattice(const LatticeParams& p, Core::Vector<SplineColliderPrimitive>& out)
{
    const float sx = p.sizeX, sy = p.sizeY, sz = p.sizeZ;
    if (sx <= 0.0f || sy <= 0.0f || sz <= 0.0f) { return; }
    const int bays = glm::max(1, p.bayCount);
    const float chord = glm::clamp(p.chordSize, 0.005f, glm::min(sx, sz));
    const float brace = glm::clamp(p.braceSize, 0.005f, glm::min(sx, sz));
    out.Reserve(out.Size() + 4 + 4 * (static_cast<size_t>(bays) + 1) + 8 * static_cast<size_t>(bays));

    auto addMember = [&](Vec3 a, Vec3 b, float t) {
        const Vec3 seg = b - a;
        const float len = glm::length(seg);
        if (len < GEOMETRY_EPSILON) { return; }
        const Vec3 y = seg / len;
        const Vec3 ref = (std::abs(y.y) < 0.99f) ? Vec3(0.0f, 1.0f, 0.0f) : Vec3(1.0f, 0.0f, 0.0f);
        const Vec3 x = glm::normalize(glm::cross(ref, y));
        const Vec3 z = glm::cross(x, y);
        PushBoxPrim((a + b) * 0.5f, Vec3(t * 0.5f, len * 0.5f, t * 0.5f), BasisToQuat(x, y, z), out);
    };

    const float ch = chord * 0.5f, bh = brace * 0.5f;
    const float cxs[2] = {ch, sx - ch}, czs[2] = {ch, sz - ch};
    const float bayH = sy / static_cast<float>(bays);
    auto ringY = [&](int i) { return glm::clamp(static_cast<float>(i) * bayH, bh, sy - bh); };

    for (int ix = 0; ix < 2; ix++) {
        for (int iz = 0; iz < 2; iz++) {
            addMember({cxs[ix], 0, czs[iz]}, {cxs[ix], sy, czs[iz]}, chord);
        }
    }
    for (int i = 0; i <= bays; i++) {
        const float y = ringY(i);
        addMember({cxs[0], y, czs[0]}, {cxs[1], y, czs[0]}, brace);
        addMember({cxs[0], y, czs[1]}, {cxs[1], y, czs[1]}, brace);
        addMember({cxs[0], y, czs[0]}, {cxs[0], y, czs[1]}, brace);
        addMember({cxs[1], y, czs[0]}, {cxs[1], y, czs[1]}, brace);
    }
    for (int i = 0; i < bays; i++) {
        const float y0 = ringY(i), y1 = ringY(i + 1);
        for (int face = 0; face < 4; face++) {
            Vec3 c0, c1;
            if (face < 2) {
                c0 = {cxs[0], 0, czs[face]};
                c1 = {cxs[1], 0, czs[face]};
            }
            else {
                c0 = {cxs[face - 2], 0, czs[0]};
                c1 = {cxs[face - 2], 0, czs[1]};
            }
            if (p.pattern == 0 || ((i + face) & 1) == 0) {
                addMember({c0.x, y0, c0.z}, {c1.x, y1, c1.z}, brace);
            }
            if (p.pattern == 0 || ((i + face) & 1) == 1) {
                addMember({c1.x, y0, c1.z}, {c0.x, y1, c0.z}, brace);
            }
        }
    }
}

// Web slab + one box per rib (flanks folded into the rib box), mirrors GenerateCorrugatedPanel's profile.
static void CompoundCorrugatedPanel(const CorrugatedPanelParams& p, Core::Vector<SplineColliderPrimitive>& out)
{
    const float sx = p.sizeX, sy = p.sizeY, base = p.sizeZ;
    if (sx <= 0.0f || sy <= 0.0f || base <= 0.0f) { return; }
    const int ribs = glm::max(1, p.ribCount);
    out.Reserve(out.Size() + 1 + ribs);

    SplineColliderPrimitive web{};
    web.type = SplineColliderPrimitiveType::Box;
    web.halfExtents = Vec3(sx * 0.5f, sy * 0.5f, base * 0.5f);
    web.position = web.halfExtents;
    out.PushBack(web);

    for (int i = 0; i < ribs; i++) {
        const CorrugatedRib rib = CorrugatedPanelRib(p, i);
        if (rib.depth <= 0.0f || rib.width <= 0.0f) { continue; }
        SplineColliderPrimitive prim{};
        prim.type = SplineColliderPrimitiveType::Box;
        prim.halfExtents = Vec3(rib.width * 0.5f + rib.flank * 0.5f, sy * 0.5f, rib.depth * 0.5f);
        prim.position = Vec3(rib.center, sy * 0.5f, base + rib.depth * 0.5f);
        out.PushBack(prim);
    }
}

static void CompoundTerraceRamp(const TerraceParams& p, Core::Vector<SplineColliderPrimitive>& out, Core::Vector<Vec3>& outPositions)
{
    const float run = TerraceRun(p);
    const float top = p.baseHeight + p.stepRise * static_cast<float>(p.stepCount);
    if (top <= GEOMETRY_EPSILON) { return; }
    const TerraceRect outer = TerraceLevelRect(p, run, 0);

    if (!p.bFloor) {
        constexpr int32_t SIDES[4] = {TERRACE_SIDE_NEG_X, TERRACE_SIDE_POS_X, TERRACE_SIDE_NEG_Z, TERRACE_SIDE_POS_Z};
        Core::InlineVector<Vec3, 256> points[4];
        auto nearestSide = [&](const Vec3& c) {
            const float d[4] = {c.x, p.sizeX - c.x, c.z, p.sizeZ - c.z};
            int best = -1;
            for (int i = 0; i < 4; ++i) {
                if ((p.sides & SIDES[i]) && (best < 0 || d[i] < d[best])) { best = i; }
            }
            return best;
        };
        auto addPoint = [&](int side, const Vec3& q) {
            for (const Vec3& e : points[side]) {
                if (glm::distance(e, q) < GEOMETRY_EPSILON) { return; }
            }
            if (points[side].Size() < points[side].GetCapacity()) { points[side].PushBack(q); }
        };
        TerraceRampPieces(p, [&](const Vec3* v, int count) {
            Vec3 centroid{0.0f};
            for (int c = 0; c < count; ++c) { centroid += v[c]; }
            const int side = nearestSide(centroid / static_cast<float>(count));
            if (side < 0) { return; }
            for (int c = 0; c < count; ++c) {
                addPoint(side, v[c]);
                addPoint(side, Vec3(v[c].x, 0.0f, v[c].z));
            }
        });
        for (const auto& hull : points) {
            if (hull.Size() >= 4) { PushHullPrim(hull, out, outPositions); }
        }
        return;
    }

    if (p.direction == TerraceDirection::Up) {
        Core::InlineVector<Vec3, 512> points;
        auto addPoint = [&](const Vec3& v) {
            for (const Vec3& q : points) {
                if (glm::distance(q, v) < GEOMETRY_EPSILON) { return; }
            }
            if (points.Size() < points.GetCapacity()) { points.PushBack(v); }
        };
        addPoint({outer.x0, 0.0f, outer.z0});
        addPoint({outer.x1, 0.0f, outer.z0});
        addPoint({outer.x1, 0.0f, outer.z1});
        addPoint({outer.x0, 0.0f, outer.z1});
        TerraceRampPieces(p, [&](const Vec3* v, int count) {
            for (int c = 0; c < count; ++c) { addPoint(v[c]); }
        });
        PushHullPrim(points, out, outPositions);
        return;
    }

    if (p.baseHeight > 0.0f) {
        SplineColliderPrimitive slab{};
        slab.type = SplineColliderPrimitiveType::Box;
        slab.halfExtents = Vec3((outer.x1 - outer.x0) * 0.5f, p.baseHeight * 0.5f, (outer.z1 - outer.z0) * 0.5f);
        slab.position = Vec3((outer.x0 + outer.x1) * 0.5f, p.baseHeight * 0.5f, (outer.z0 + outer.z1) * 0.5f);
        out.PushBack(slab);
    }
    if (run <= DIVISION_EPSILON) { return; }

    auto addWedge = [&](int32_t side) {
        const bool bAlongX = side == TERRACE_SIDE_NEG_X || side == TERRACE_SIDE_POS_X;
        const float extent = bAlongX ? p.sizeX : p.sizeZ;
        const float across0 = bAlongX ? outer.z0 : outer.x0;
        const float across1 = bAlongX ? outer.z1 : outer.x1;
        const float dLanding = glm::min(run, extent);
        const float dFloor = glm::min(run * static_cast<float>(p.stepCount + 1), extent);
        const Vec2 profile[5] = {{-p.lipWidth, 0.0f}, {-p.lipWidth, top}, {dLanding, top}, {dFloor, TerraceRampHeight(p, run, dFloor)}, {dFloor, 0.0f}};
        Vec3 corners[10];
        for (int i = 0; i < 5; ++i) {
            const float d = (side == TERRACE_SIDE_POS_X || side == TERRACE_SIDE_POS_Z) ? extent - profile[i].x : profile[i].x;
            corners[i] = bAlongX ? Vec3(d, profile[i].y, across0) : Vec3(across0, profile[i].y, d);
            corners[i + 5] = bAlongX ? Vec3(d, profile[i].y, across1) : Vec3(across1, profile[i].y, d);
        }
        PushHullPrim(Core::Span<const Vec3>(corners, 10), out, outPositions);
    };
    for (const int32_t side : {TERRACE_SIDE_NEG_X, TERRACE_SIDE_POS_X, TERRACE_SIDE_NEG_Z, TERRACE_SIDE_POS_Z}) {
        if (p.sides & side) { addWedge(side); }
    }
}

static void CompoundTerrace(const TerraceParams& p, Core::Vector<SplineColliderPrimitive>& out, Core::Vector<Vec3>& outPositions)
{
    if (p.profile == TerraceProfile::Ramp) {
        CompoundTerraceRamp(p, out, outPositions);
        return;
    }
    const int32_t levels = TerraceLevelCount(p);
    const float run = TerraceRun(p);
    auto addBox = [&](float x0, float z0, float x1, float z1, float h) {
        if (x1 - x0 <= GEOMETRY_EPSILON || z1 - z0 <= GEOMETRY_EPSILON || h <= 0.0f) { return; }
        SplineColliderPrimitive prim{};
        prim.type = SplineColliderPrimitiveType::Box;
        prim.halfExtents = Vec3((x1 - x0) * 0.5f, h * 0.5f, (z1 - z0) * 0.5f);
        prim.position = Vec3((x0 + x1) * 0.5f, h * 0.5f, (z0 + z1) * 0.5f);
        out.PushBack(prim);
    };
    for (int32_t k = 0; k < levels; ++k) {
        const TerraceRect o = TerraceLevelRect(p, run, k);
        const float h = TerraceLevelHeight(p, k);
        if (k + 1 == levels) {
            if (p.bFloor) { addBox(o.x0, o.z0, o.x1, o.z1, h); }
            continue;
        }
        const TerraceRect i = TerraceLevelRect(p, run, k + 1);
        addBox(o.x0, o.z0, o.x1, i.z0, h);
        addBox(o.x0, i.z1, o.x1, o.z1, h);
        addBox(o.x0, i.z0, i.x0, i.z1, h);
        addBox(i.x1, i.z0, o.x1, i.z1, h);
    }
}

static void CompoundPilaster(const PilasterParams& p, Core::Vector<SplineColliderPrimitive>& out, Core::Vector<Vec3>& outPositions)
{
    const int32_t segmentCount = glm::clamp(p.segmentCount, 1, MAX_PILASTER_SEGMENTS);
    float y0 = 0.0f;
    for (int32_t i = 0; i < segmentCount; ++i) {
        const float h = p.segments[i].height;
        const float y1 = y0 + h;
        glm::vec2 bottom, top;
        PilasterSegmentSizes(p, i, bottom, top);
        if (h > POSITION_EPSILON && glm::max(bottom.x, top.x) > POSITION_EPSILON && glm::max(bottom.y, top.y) > POSITION_EPSILON) {
            if (!p.bLoft || bottom == top) {
                PushBoxPrim(Vec3(0.0f, y0 + 0.5f * h, 0.5f * bottom.y), Vec3(0.5f * bottom.x, 0.5f * h, 0.5f * bottom.y), Quat(1.0f, 0.0f, 0.0f, 0.0f), out);
            }
            else {
                const Vec3 hull[8] = {
                    {-0.5f * bottom.x, y0, 0.0f}, {0.5f * bottom.x, y0, 0.0f}, {0.5f * bottom.x, y0, bottom.y}, {-0.5f * bottom.x, y0, bottom.y},
                    {-0.5f * top.x, y1, 0.0f}, {0.5f * top.x, y1, 0.0f}, {0.5f * top.x, y1, top.y}, {-0.5f * top.x, y1, top.y},
                };
                PushHullPrim(Core::Span<const Vec3>(hull, 8), out, outPositions);
            }
        }
        y0 = y1;
    }
}

static void CompoundCofferedSlab(const CofferedSlabParams& p, Core::Vector<SplineColliderPrimitive>& out)
{
    const float sx = glm::max(p.sizeX, 0.01f);
    const float sz = glm::max(p.sizeZ, 0.01f);
    const float beamDepth = glm::max(p.beamDepth, 0.0f);
    const float thickness = glm::max(p.slabThickness, 0.001f);
    const CofferedSlabArc arc = CofferedSlabArcOf(p);
    const int32_t arcSegments = CofferedSlabArcSegments(p);

    // Flat-slab box from x0 to x1; bent, it follows the vault at its midpoint and widens to cover the outer radius.
    auto pushBox = [&](float x0, float x1, float y0, float y1, float z0, float z1) {
        const Vec3 centre(0.5f * (x0 + x1), 0.5f * (y0 + y1), 0.5f * (z0 + z1));
        Vec3 half(0.5f * (x1 - x0), 0.5f * (y1 - y0), 0.5f * (z1 - z0));
        if (!arc.IsBent()) {
            PushBoxPrim(centre, half, Quat(1.0f, 0.0f, 0.0f, 0.0f), out);
            return;
        }
        half.x *= (arc.radius + y1) / arc.radius;
        PushBoxPrim(arc.Point(centre), half, glm::angleAxis(-arc.Angle(centre.x), Vec3(0.0f, 0.0f, 1.0f)), out);
    };
    auto pushSpan = [&](float y0, float y1, float z0, float z1) {
        for (int32_t k = 0; k < arcSegments; ++k) {
            pushBox(sx * static_cast<float>(k) / static_cast<float>(arcSegments), sx * static_cast<float>(k + 1) / static_cast<float>(arcSegments), y0, y1, z0, z1);
        }
    };

    pushSpan(beamDepth, beamDepth + thickness, 0.0f, sz);
    if (beamDepth <= 0.0f) { return; }

    glm::vec2 bands[MAX_COFFERED_BANDS];
    const int32_t bandCountX = CofferedSlabBeamBands(p, sx, glm::clamp(p.cellsX, 1, 64), bands, MAX_COFFERED_BANDS);
    for (int32_t b = 0; b < bandCountX; ++b) {
        pushBox(bands[b].x, bands[b].y, 0.0f, beamDepth, 0.0f, sz);
    }
    const int32_t bandCountZ = CofferedSlabBeamBands(p, sz, glm::clamp(p.cellsZ, 1, 64), bands, MAX_COFFERED_BANDS);
    for (int32_t b = 0; b < bandCountZ; ++b) {
        pushSpan(0.0f, beamDepth, bands[b].x, bands[b].y);
    }
}

bool CanBuildProceduralCollider(const ProceduralParams& params)
{
    return std::holds_alternative<BoxParams>(params)
        || std::holds_alternative<WedgeParams>(params)
        || std::holds_alternative<CylinderParams>(params)
        || std::holds_alternative<ConeParams>(params)
        || (std::holds_alternative<HemisphereParams>(params) && !std::get<HemisphereParams>(params).IsHollow())
        || std::holds_alternative<SphereParams>(params)
        || std::holds_alternative<SubdividedSphereParams>(params)
        || std::holds_alternative<CapsuleParams>(params)
        || std::holds_alternative<PlaneParams>(params)
        || std::holds_alternative<StaircaseParams>(params)
        || std::holds_alternative<SpiralStaircaseParams>(params)
        || (std::holds_alternative<PipeParams>(params) && !std::get<PipeParams>(params).IsSloped())
        || std::holds_alternative<TorusParams>(params)
        || std::holds_alternative<RingParams>(params)
        || std::holds_alternative<ArchParams>(params)
        || std::holds_alternative<DoorParams>(params)
        || std::holds_alternative<WallParams>(params)
        || std::holds_alternative<LatticeParams>(params)
        || std::holds_alternative<CorrugatedPanelParams>(params)
        || std::holds_alternative<TerraceParams>(params)
        || std::holds_alternative<PyramidParams>(params)
        || std::holds_alternative<SlantedBeamParams>(params)
        || std::holds_alternative<PilasterParams>(params)
        || (std::holds_alternative<CofferedSlabParams>(params) && !std::get<CofferedSlabParams>(params).bPolar)
        || std::holds_alternative<TetrahedronParams>(params)
        || std::holds_alternative<OctahedronParams>(params)
        || std::holds_alternative<IcosahedronParams>(params)
        || std::holds_alternative<DodecahedronParams>(params);
}

bool BuildProceduralCollider(const ProceduralParams& params, PhysicsColliderKind& outKind, Core::Vector<SplineColliderPrimitive>& outPrimitives, Core::Vector<Vec3>& outPositions)
{
    // Shapes with an exact Jolt primitive become a single-primitive Compound (cheaper, exact inertia).
    if (const auto* p = std::get_if<BoxParams>(&params); p && p->IsFractured()) {
        outKind = PhysicsColliderKind::ConvexHull;
        const int32_t nx = p->FractureCellsX();
        const int32_t nz = p->FractureCellsZ();
        outPositions.Reserve(outPositions.Size() + static_cast<size_t>(2 * (nx + 1) * (nz + 1)));
        for (const bool bTop : {true, false}) {
            for (int32_t i = 0; i <= nx; i++) {
                for (int32_t k = 0; k <= nz; k++) { outPositions.PushBack(p->FractureCorner(i, k, bTop)); }
            }
        }
        return true;
    }
    if (const auto* p = std::get_if<BoxParams>(&params)) {
        // Corner pivot (matches GenerateBox): (0,0,0)..(size); center the box primitive.
        outKind = PhysicsColliderKind::Compound;
        SplineColliderPrimitive prim{};
        prim.type = SplineColliderPrimitiveType::Box;
        prim.halfExtents = Vec3(p->sizeX * 0.5f, p->sizeY * 0.5f, p->sizeZ * 0.5f);
        prim.position = prim.halfExtents;
        outPrimitives.PushBack(prim);
        return true;
    }
    if (const auto* p = std::get_if<PlaneParams>(&params)) {
        // Centered XZ at y=0 (matches GeneratePlane); a flat hull is degenerate, so use a thin box.
        outKind = PhysicsColliderKind::Compound;
        SplineColliderPrimitive prim{};
        prim.type = SplineColliderPrimitiveType::Box;
        prim.halfExtents = Vec3(std::max(0.001f, p->sizeX * 0.5f), 0.01f, std::max(0.001f, p->sizeZ * 0.5f));
        outPrimitives.PushBack(prim);
        return true;
    }
    if (const auto* p = std::get_if<CapsuleParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        SplineColliderPrimitive prim{};
        prim.type = SplineColliderPrimitiveType::Capsule;
        prim.radius = p->radius;
        prim.halfHeight = std::max(0.0f, p->height * 0.5f - p->radius);
        outPrimitives.PushBack(prim);
        return true;
    }
    if (const auto* p = std::get_if<SphereParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        SplineColliderPrimitive prim{};
        prim.type = SplineColliderPrimitiveType::Sphere;
        prim.radius = p->radius;
        outPrimitives.PushBack(prim);
        return true;
    }
    if (const auto* p = std::get_if<SubdividedSphereParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        SplineColliderPrimitive prim{};
        prim.type = SplineColliderPrimitiveType::Sphere;
        prim.radius = p->radius;
        outPrimitives.PushBack(prim);
        return true;
    }
    if (const auto* p = std::get_if<CylinderParams>(&params)) {
        // Centered Y (matches GenerateCylinder).
        outKind = PhysicsColliderKind::Compound;
        SplineColliderPrimitive prim{};
        prim.type = SplineColliderPrimitiveType::Cylinder;
        prim.radius = p->radius;
        prim.halfHeight = p->height * 0.5f;
        outPrimitives.PushBack(prim);
        return true;
    }

    // Swept / stepped shapes become a Compound of oriented primitives following the generator's layout.
    if (const auto* p = std::get_if<StaircaseParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundStaircase(*p, outPrimitives, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<SpiralStaircaseParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundSpiralStaircase(*p, outPrimitives, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<PipeParams>(&params)) {
        if (p->IsSloped()) { return false; }
        outKind = PhysicsColliderKind::Compound;
        CompoundPipe(*p, outPrimitives, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<TorusParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundTorus(*p, outPrimitives);
        return true;
    }
    if (const auto* p = std::get_if<RingParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundRing(*p, outPrimitives, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<ArchParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundArch(*p, outPrimitives);
        return true;
    }
    if (const auto* p = std::get_if<WallParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundWall(*p, outPrimitives);
        return true;
    }
    if (const auto* p = std::get_if<LatticeParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundLattice(*p, outPrimitives);
        return true;
    }
    if (const auto* p = std::get_if<CorrugatedPanelParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundCorrugatedPanel(*p, outPrimitives);
        return true;
    }
    if (const auto* p = std::get_if<TerraceParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundTerrace(*p, outPrimitives, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<PilasterParams>(&params)) {
        outKind = PhysicsColliderKind::Compound;
        CompoundPilaster(*p, outPrimitives, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<CofferedSlabParams>(&params); p != nullptr && !p->bPolar) {
        outKind = PhysicsColliderKind::Compound;
        CompoundCofferedSlab(*p, outPrimitives);
        return true;
    }

    // Shapes with no matching Jolt primitive fall back to a ConvexHull of analytic vertices.
    if (const auto* p = std::get_if<WedgeParams>(&params)) {
        outKind = PhysicsColliderKind::ConvexHull;
        HullWedge(*p, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<PyramidParams>(&params)) {
        outKind = PhysicsColliderKind::ConvexHull;
        HullPyramid(*p, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<SlantedBeamParams>(&params)) {
        outKind = PhysicsColliderKind::ConvexHull;
        HullSlantedBeam(*p, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<ConeParams>(&params)) {
        outKind = PhysicsColliderKind::ConvexHull;
        HullCone(*p, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<HemisphereParams>(&params)) {
        if (p->IsHollow()) { return false; }
        outKind = PhysicsColliderKind::ConvexHull;
        HullHemisphere(*p, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<DoorParams>(&params)) {
        outKind = PhysicsColliderKind::ConvexHull;
        HullDoor(*p, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<TetrahedronParams>(&params)) {
        outKind = PhysicsColliderKind::ConvexHull;
        HullPlatonic(TETRA_VERTS, 4, p->radius, false, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<OctahedronParams>(&params)) {
        outKind = PhysicsColliderKind::ConvexHull;
        HullPlatonic(OCTA_VERTS, 6, p->radius, true, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<IcosahedronParams>(&params)) {
        outKind = PhysicsColliderKind::ConvexHull;
        HullPlatonic(ICOSA_VERTS, 12, p->radius, true, outPositions);
        return true;
    }
    if (const auto* p = std::get_if<DodecahedronParams>(&params)) {
        outKind = PhysicsColliderKind::ConvexHull;
        HullPlatonic(DODECA_VERTS, 20, p->radius, true, outPositions);
        return true;
    }
    return false;
}

void ApplyProceduralRepeat(const ProceduralRepeat& repeat, PhysicsColliderKind& kind, Core::Vector<SplineColliderPrimitive>& primitives, Core::Vector<Vec3>& positions)
{
    if (!repeat.IsActive()) { return; }
    if (kind == PhysicsColliderKind::ConvexHull) {
        if (positions.IsEmpty()) { return; }
        SplineColliderPrimitive hull{};
        hull.type = SplineColliderPrimitiveType::ConvexHull;
        hull.hullOffset = 0;
        hull.hullCount = static_cast<uint32_t>(positions.Size());
        primitives.Clear();
        primitives.PushBack(hull);
        kind = PhysicsColliderKind::Compound;
    }
    if (kind != PhysicsColliderKind::Compound) { return; }

    const size_t basePrimitiveCount = primitives.Size();
    const int32_t count = repeat.Total();
    primitives.Reserve(basePrimitiveCount * count);
    for (int32_t k = 1; k < count; ++k) {
        const Vec3 offset = repeat.Offset(k);
        for (size_t i = 0; i < basePrimitiveCount; ++i) {
            SplineColliderPrimitive prim = primitives[i];
            if (prim.type == SplineColliderPrimitiveType::ConvexHull) {
                const auto hullOffset = static_cast<uint32_t>(positions.Size());
                for (uint32_t v = 0; v < prim.hullCount; ++v) {
                    const Vec3 moved = positions[prim.hullOffset + v] + offset;
                    positions.PushBack(moved);
                }
                prim.hullOffset = hullOffset;
            }
            else {
                prim.position += offset;
            }
            primitives.PushBack(prim);
        }
    }
}

bool BuildText3DColliderPrimitives(const Font& font, const Text3DParams& params, Core::Vector<SplineColliderPrimitive>& out)
{
    const float emSize = font.header.emSize > 0.0f ? font.header.emSize : 1.0f;
    const float scale = params.scale / emSize;
    const float halfDepth = params.depth * 0.5f;

    Text3DGlyphPlacements placements;
    LayoutText3D(font, params, placements);
    out.Reserve(out.Size() + placements.Size());

    for (uint32_t p = 0; p < placements.Size(); ++p) {
        const WGlyphInfo& g = font.glyphs[placements[p].glyphIndex];
        const WGlyphContourRange& gcr = font.glyphContourRanges[placements[p].glyphIndex];
        if (gcr.contourCount == 0) { continue; }

        // Plane bounds are the glyph's outline box in the same font-unit space BuildText3DGeometry extrudes; the pen offset bakes in before scaling.
        const float x0 = (placements[p].penX + g.planeLeft) * scale;
        const float x1 = (placements[p].penX + g.planeRight) * scale;
        const float y0 = (placements[p].penY + g.planeBottom) * scale;
        const float y1 = (placements[p].penY + g.planeTop) * scale;
        const Vec3 he((x1 - x0) * 0.5f, (y1 - y0) * 0.5f, halfDepth);
        if (he.x > GEOMETRY_EPSILON && he.y > GEOMETRY_EPSILON && he.z > GEOMETRY_EPSILON) {
            Vec3 center((x0 + x1) * 0.5f, (y0 + y1) * 0.5f, 0.0f);
            Quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
            if (params.bendRadius != 0.0f) {
                const float r = params.bendRadius;
                const float theta = center.x / r;
                center = Vec3(r * std::sin(theta), center.y, r * std::cos(theta) - r);
                rotation = Quat(std::cos(theta * 0.5f), 0.0f, std::sin(theta * 0.5f), 0.0f);
            }
            PushBoxPrim(center, he, rotation, out);
        }
    }

    return !out.IsEmpty();
}
} // Assets
