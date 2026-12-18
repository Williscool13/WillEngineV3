//
// Created by William on 2026-07-03.
//

#include "procedural_geometry.h"

#include <algorithm>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include "core/containers/heap_array.h"
#include "core/math/constants.h"
#include "par/par_shapes.h"
#include "tracy/Tracy.hpp"

namespace Assets
{
bool GenerateKleinBottleGeometry(const Assets::KleinBottleParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices)
{
    ZoneScopedN("GenerateKleinBottleGeometry");

    outVertices.Clear();
    outIndices.Clear();

    par_shapes_mesh* m = par_shapes_create_klein_bottle(std::max(3, p.slices), std::max(3, p.stacks));
    if (!m) { return false; }

    for (int i = 0; i < m->npoints; ++i) {
        Assets::FullVertex v{};
        v.position = Vec3{m->points[i * 3], m->points[i * 3 + 1], m->points[i * 3 + 2]} * p.scale;
        v.normal = m->normals ? glm::normalize(Vec3{m->normals[i * 3], m->normals[i * 3 + 1], m->normals[i * 3 + 2]}) : Vec3{0, 1, 0};
        v.uv = {m->tcoords ? m->tcoords[i * 2] : 0.0f, m->tcoords ? m->tcoords[i * 2 + 1] : 0.0f};
        v.tangent = {1, 0, 0, 1};
        v.color = {1, 1, 1, 1};
        outVertices.PushBack(v);
    }
    for (int i = 0; i < m->ntriangles * 3; ++i) { outIndices.PushBack(static_cast<uint32_t>(m->triangles[i])); }
    par_shapes_free_mesh(m);

    return !outVertices.IsEmpty() && !outIndices.IsEmpty();
}

bool GenerateTrefoilKnotGeometry(const Assets::TrefoilKnotParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices)
{
    ZoneScopedN("GenerateTrefoilKnotGeometry");

    outVertices.Clear();
    outIndices.Clear();

    const float tubeRadius = glm::clamp(p.tubeRadius, 0.5f, 3.0f);
    par_shapes_mesh* m = par_shapes_create_trefoil_knot(std::max(3, p.slices), std::max(3, p.stacks), tubeRadius);
    if (!m) { return false; }

    for (int i = 0; i < m->npoints; ++i) {
        Assets::FullVertex v{};
        v.position = Vec3{m->points[i * 3], m->points[i * 3 + 1], m->points[i * 3 + 2]} * p.scale;
        v.normal = m->normals ? glm::normalize(Vec3{m->normals[i * 3], m->normals[i * 3 + 1], m->normals[i * 3 + 2]}) : Vec3{0, 1, 0};
        v.uv = {m->tcoords ? m->tcoords[i * 2] : 0.0f, m->tcoords ? m->tcoords[i * 2 + 1] : 0.0f};
        v.tangent = {1, 0, 0, 1};
        v.color = {1, 1, 1, 1};
        outVertices.PushBack(v);
    }
    for (int i = 0; i < m->ntriangles * 3; ++i) { outIndices.PushBack(static_cast<uint32_t>(m->triangles[i])); }
    par_shapes_free_mesh(m);

    return !outVertices.IsEmpty() && !outIndices.IsEmpty();
}

bool GenerateCurvedRampGeometry(const Assets::CurvedRampParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices)
{
    ZoneScopedN("GenerateCurvedRampGeometry");

    outVertices.Clear();
    outIndices.Clear();

    const float w = std::max(0.01f, p.width);
    const float h = std::max(0.01f, p.height);
    const float R = glm::clamp(p.radius, 0.01f, h);
    const int seg = std::max(2, p.segments);
    const float pi = glm::pi<float>();
    const float hw = w * 0.5f;
    const float fl = p.bHalfPipe ? std::max(0.0f, p.flatLength) : 0.0f;
    const float lip = std::max(0.0f, p.lipHeight);

    // Profile in YZ plane. Normals point toward the concave (rider) side.
    // Curve 1 center: (Z=R, Y=R). Angle PI (top) to 3PI/2 (bottom).
    // Curve 2 center: (Z=R+fl, Y=R). Angle -PI/2 (bottom) to 0 (top).
    const int profCapacity = (h > R ? 2 : 0) + (seg + 1)
        + (p.bHalfPipe ? (fl > 0.0f ? 1 : 0) + (seg + 1) + (h > R ? 2 : 0) : 0);
    Core::HeapArray<Vec3> profile(&scratch, Core::AllocTag::AssetModel, static_cast<size_t>(profCapacity));
    Core::HeapArray<Vec3> profileN(&scratch, Core::AllocTag::AssetModel, static_cast<size_t>(profCapacity));
    int pi_ = 0;

    if (h > R) {
        profile[pi_] = {0.0f, lip + h, 0.0f};
        profileN[pi_] = {0.0f, 0.0f, 1.0f};
        pi_++;
        profile[pi_] = {0.0f, lip + R, 0.0f};
        profileN[pi_] = {0.0f, 0.0f, 1.0f};
        pi_++;
    }

    for (int i = 0; i <= seg; i++) {
        const float t = static_cast<float>(i) / seg;
        const float angle = pi + t * (pi * 0.5f);
        const float z = R + R * cosf(angle);
        const float y = lip + R + R * sinf(angle);
        profile[pi_] = {0.0f, y, z};
        profileN[pi_] = glm::normalize(Vec3{0.0f, -sinf(angle), -cosf(angle)});
        pi_++;
    }

    if (p.bHalfPipe) {
        if (fl > 0.0f) {
            profile[pi_] = {0.0f, lip, R + fl};
            profileN[pi_] = {0.0f, 1.0f, 0.0f};
            pi_++;
        }

        const float zCenter2 = R + fl;
        for (int i = 0; i <= seg; i++) {
            const float t = static_cast<float>(i) / seg;
            const float angle = -pi * 0.5f + t * (pi * 0.5f);
            const float z = zCenter2 + R * cosf(angle);
            const float y = lip + R + R * sinf(angle);
            profile[pi_] = {0.0f, y, z};
            profileN[pi_] = glm::normalize(Vec3{0.0f, -sinf(angle), -cosf(angle)});
            pi_++;
        }

        if (h > R) {
            const float zBack = 2.0f * R + fl;
            profile[pi_] = {0.0f, lip + R, zBack};
            profileN[pi_] = {0.0f, 0.0f, -1.0f};
            pi_++;
            profile[pi_] = {0.0f, lip + h, zBack};
            profileN[pi_] = {0.0f, 0.0f, -1.0f};
            pi_++;
        }
    }

    const int profCount = profCapacity;
    const float totalDepth = p.bHalfPipe ? 2.0f * R + fl : R;

    auto pushVert = [&](Vec3 pos, Vec3 n, float u, float v) {
        Assets::FullVertex vtx{};
        vtx.position = pos;
        vtx.normal = n;
        vtx.uv = {u, v};
        vtx.tangent = {1, 0, 0, 1};
        vtx.color = {1, 1, 1, 1};
        outVertices.PushBack(vtx);
    };

    // Riding surface: extrude profile along X
    uint32_t surfBase = static_cast<uint32_t>(outVertices.Size());
    for (int side = 0; side < 2; side++) {
        const float x = side == 0 ? -hw : hw;
        const float u = side == 0 ? 0.0f : 1.0f;
        for (int i = 0; i < profCount; i++) {
            const float v = static_cast<float>(i) / (profCount - 1);
            pushVert({x, profile[i].y, profile[i].z}, profileN[i], u, v);
        }
    }
    for (int i = 0; i < profCount - 1; i++) {
        uint32_t a0 = surfBase + i;
        uint32_t a1 = surfBase + i + 1;
        uint32_t b0 = surfBase + profCount + i;
        uint32_t b1 = surfBase + profCount + i + 1;
        const uint32_t tri[6] = {a0, a1, b0, b0, a1, b1};
        outIndices.Append(tri, tri + 6);
    }

    // Back wall at Z=0
    {
        uint32_t base = static_cast<uint32_t>(outVertices.Size());
        Vec3 n = {0, 0, -1};
        pushVert({-hw, 0, 0}, n, 0, 0);
        pushVert({hw, 0, 0}, n, 1, 0);
        pushVert({hw, lip + h, 0}, n, 1, 1);
        pushVert({-hw, lip + h, 0}, n, 0, 1);
        const uint32_t tri[6] = {base, base + 2, base + 1, base, base + 3, base + 2};
        outIndices.Append(tri, tri + 6);
    }

    // Far wall (half-pipe only)
    if (p.bHalfPipe) {
        uint32_t base = static_cast<uint32_t>(outVertices.Size());
        Vec3 n = {0, 0, 1};
        pushVert({-hw, 0, totalDepth}, n, 0, 0);
        pushVert({hw, 0, totalDepth}, n, 1, 0);
        pushVert({hw, lip + h, totalDepth}, n, 1, 1);
        pushVert({-hw, lip + h, totalDepth}, n, 0, 1);
        const uint32_t tri[6] = {base, base + 1, base + 2, base, base + 2, base + 3};
        outIndices.Append(tri, tri + 6);
    }

    // Bottom
    {
        uint32_t base = static_cast<uint32_t>(outVertices.Size());
        Vec3 n = {0, -1, 0};
        pushVert({-hw, 0, 0}, n, 0, 0);
        pushVert({hw, 0, 0}, n, 1, 0);
        pushVert({hw, 0, totalDepth}, n, 1, 1);
        pushVert({-hw, 0, totalDepth}, n, 0, 1);
        const uint32_t tri[6] = {base, base + 1, base + 2, base, base + 2, base + 3};
        outIndices.Append(tri, tri + 6);
    }

    // Side walls
    auto emitFan = [&](uint32_t base, int count, int side) {
        for (int i = 1; i < count - 1; i++) {
            if (side == 0) {
                const uint32_t tri[3] = {base, base + (uint32_t)(i + 1), base + (uint32_t)i};
                outIndices.Append(tri, tri + 3);
            }
            else {
                const uint32_t tri[3] = {base, base + (uint32_t)i, base + (uint32_t)(i + 1)};
                outIndices.Append(tri, tri + 3);
            }
        }
    };

    auto sideUV = [&](int i) -> Vec2 {
        return {profile[i].z / std::max(totalDepth, 0.01f), profile[i].y / std::max(h, 0.01f)};
    };

    // Profile split index: end of curve 1 + flat section (where Y=0 before curve 2)
    const int splitIdx = (h > R ? 2 : 0) + (seg + 1) + (fl > 0.0f ? 1 : 0);

    for (int side = 0; side < 2; side++) {
        const float x = side == 0 ? -hw : hw;
        const Vec3 n = side == 0 ? Vec3{-1, 0, 0} : Vec3{1, 0, 0};

        if (!p.bHalfPipe) {
            uint32_t base = static_cast<uint32_t>(outVertices.Size());
            pushVert({x, 0, 0}, n, 0, 0);
            pushVert({x, lip + h, 0}, n, 0, 1);
            for (int i = 0; i < profCount; i++) {
                auto uv = sideUV(i);
                pushVert({x, profile[i].y, profile[i].z}, n, uv.x, uv.y);
            }
            pushVert({x, 0, totalDepth}, n, 1, 0);
            emitFan(base, 2 + profCount + 1, side);
        }
        else {
            // Near fan: bottom-near corner, wall 1, curve 1, flat
            {
                uint32_t base = static_cast<uint32_t>(outVertices.Size());
                pushVert({x, 0, 0}, n, 0, 0);
                pushVert({x, lip + h, 0}, n, 0, 1);
                for (int i = 0; i < splitIdx; i++) {
                    auto uv = sideUV(i);
                    pushVert({x, profile[i].y, profile[i].z}, n, uv.x, uv.y);
                }
                emitFan(base, 2 + splitIdx, side);
            }
            // Far fan: bottom-far corner, curve 2, wall 2
            {
                uint32_t base = static_cast<uint32_t>(outVertices.Size());
                pushVert({x, 0, totalDepth}, n, 1, 0);
                for (int i = splitIdx; i < profCount; i++) {
                    auto uv = sideUV(i);
                    pushVert({x, profile[i].y, profile[i].z}, n, uv.x, uv.y);
                }
                pushVert({x, lip + h, totalDepth}, n, 1, 1);
                emitFan(base, 1 + (profCount - splitIdx) + 1, side);
            }
        }
    }

    return !outVertices.IsEmpty() && !outIndices.IsEmpty();
}

bool GenerateBowlGeometry(const Assets::BowlParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices)
{
    ZoneScopedN("GenerateBowlGeometry");

    outVertices.Clear();
    outIndices.Clear();

    const float outerR = std::max(0.01f, p.radius);
    const float h = std::max(0.01f, p.height);
    const float cR = glm::clamp(p.curveRadius, 0.01f, h);
    const float flatR = glm::clamp(p.flatRadius, 0.0f, outerR - cR);
    const float lip = std::max(0.0f, p.lipHeight);
    const int N = std::max(3, p.slices);
    const int seg = std::max(2, p.segments);
    const float pi = glm::pi<float>();

    // Profile in YR plane (R = radial distance from center, Y = height).
    // Revolved around Y axis. Normals point inward (toward bowl center).
    // Curve center: (R = flatR, Y = cR). Angle 0 (wall) to -PI/2 (floor).
    const int profCapacity = (h > cR ? 2 : 0) + (seg + 1) + (flatR > 0.0f ? 1 : 0);
    Core::HeapArray<float> profR(&scratch, Core::AllocTag::AssetModel, static_cast<size_t>(profCapacity));
    Core::HeapArray<float> profY(&scratch, Core::AllocTag::AssetModel, static_cast<size_t>(profCapacity));
    Core::HeapArray<Vec2> profN(&scratch, Core::AllocTag::AssetModel, static_cast<size_t>(profCapacity));
    int pci = 0;

    // Vertical wall above the curve (if h > cR)
    if (h > cR) {
        profR[pci] = flatR + cR; profY[pci] = lip + h; profN[pci] = {-1.0f, 0.0f}; pci++;
        profR[pci] = flatR + cR; profY[pci] = lip + cR; profN[pci] = {-1.0f, 0.0f}; pci++;
    }

    // Quarter-circle from wall down to floor
    for (int i = 0; i <= seg; i++) {
        const float t = static_cast<float>(i) / seg;
        const float angle = -t * (pi * 0.5f); // 0 to -PI/2
        profR[pci] = flatR + cR * cosf(angle);
        profY[pci] = lip + cR + cR * sinf(angle);
        profN[pci] = {-cosf(angle), -sinf(angle)};
        pci++;
    }

    // Flat floor (if flatR > 0)
    if (flatR > 0.0f) {
        profR[pci] = 0.0f; profY[pci] = lip; profN[pci] = {0.0f, 1.0f}; pci++;
    }

    const int profCount = profCapacity;

    // Revolve profile around Y axis
    for (int j = 0; j <= N; j++) {
        const float theta = static_cast<float>(j) / N * 2.0f * pi;
        const float cx = cosf(theta), cz = sinf(theta);
        for (int i = 0; i < profCount; i++) {
            Assets::FullVertex v{};
            v.position = {cx * profR[i], profY[i], cz * profR[i]};
            v.normal = {cx * profN[i].x, profN[i].y, cz * profN[i].x};
            v.uv = {static_cast<float>(j) / N, static_cast<float>(i) / (profCount - 1)};
            v.tangent = {-cz, 0, cx, 1.0f};
            v.color = {1, 1, 1, 1};
            outVertices.PushBack(v);
        }
    }

    for (int j = 0; j < N; j++) {
        for (int i = 0; i < profCount - 1; i++) {
            uint32_t a0 = j * profCount + i;
            uint32_t a1 = j * profCount + i + 1;
            uint32_t b0 = (j + 1) * profCount + i;
            uint32_t b1 = (j + 1) * profCount + i + 1;
            const uint32_t tri[6] = {a0, a1, b0, b0, a1, b1};
            outIndices.Append(tri, tri + 6);
        }
    }

    // Bottom face at Y=0 (pivot point)
    {
        uint32_t base = static_cast<uint32_t>(outVertices.Size());
        Assets::FullVertex cv{};
        cv.position = {0, 0, 0};
        cv.normal = {0, -1, 0};
        cv.uv = {0.5f, 0.5f};
        cv.tangent = {1, 0, 0, 1};
        cv.color = {1, 1, 1, 1};
        outVertices.PushBack(cv);

        const float rimR = flatR + cR;
        for (int j = 0; j < N; j++) {
            const float theta = static_cast<float>(j) / N * 2.0f * pi;
            Assets::FullVertex v{};
            v.position = {cosf(theta) * rimR, 0.0f, sinf(theta) * rimR};
            v.normal = {0, -1, 0};
            v.uv = {cosf(theta) * 0.5f + 0.5f, sinf(theta) * 0.5f + 0.5f};
            v.tangent = {1, 0, 0, 1};
            v.color = {1, 1, 1, 1};
            outVertices.PushBack(v);
        }
        for (int j = 0; j < N; j++) {
            const uint32_t tri[3] = {base, base + 1 + (uint32_t)j, base + 1 + (uint32_t)((j + 1) % N)};
            outIndices.Append(tri, tri + 3);
        }
    }

    // Outer wall (vertical cylinder at R = flatR + cR, from Y=0 to Y=lip+h)
    {
        const float wallR = flatR + cR;
        uint32_t base = static_cast<uint32_t>(outVertices.Size());
        for (int j = 0; j <= N; j++) {
            const float theta = static_cast<float>(j) / N * 2.0f * pi;
            const float cx = cosf(theta), cz = sinf(theta);
            for (int k = 0; k < 2; k++) {
                Assets::FullVertex v{};
                v.position = {cx * wallR, k == 0 ? 0.0f : lip + h, cz * wallR};
                v.normal = {cx, 0, cz};
                v.uv = {static_cast<float>(j) / N, static_cast<float>(k)};
                v.tangent = {-cz, 0, cx, 1.0f};
                v.color = {1, 1, 1, 1};
                outVertices.PushBack(v);
            }
        }
        for (int j = 0; j < N; j++) {
            uint32_t a0 = base + j * 2, a1 = base + j * 2 + 1;
            uint32_t b0 = base + (j + 1) * 2, b1 = base + (j + 1) * 2 + 1;
            const uint32_t tri[6] = {a0, a1, b0, a1, b1, b0};
            outIndices.Append(tri, tri + 6);
        }
    }

    return !outVertices.IsEmpty() && !outIndices.IsEmpty();
}

bool GenerateHemisphereGeometry(const Assets::HemisphereParams& p, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices)
{
    const int N = std::max(3, p.slices);
    const int HR = std::max(2, p.stacks);
    const float ro = std::max(0.001f, p.radius);
    const float hs = std::max(0.01f, p.heightScale);
    const float pi = glm::pi<float>();
    const bool bHollow = p.IsHollow();

    auto vert = [](Vec3 pos, Vec3 normal, Vec2 uv, Vec3 tangent) {
        Assets::FullVertex v{};
        v.position = pos;
        v.normal = normal;
        v.uv = uv;
        v.tangent = {tangent.x, tangent.y, tangent.z, 1.0f};
        v.color = {1, 1, 1, 1};
        return v;
    };

    // Ellipsoidal dome with semi-axes (a, b): pole fan + HR rings down to the equator at y=0.
    auto addDome = [&](float a, float b, bool bOutward) {
        const float sign = bOutward ? 1.0f : -1.0f;
        const auto pole = static_cast<uint32_t>(outVertices.Size());
        outVertices.PushBack(vert({0.0f, b, 0.0f}, {0.0f, sign, 0.0f}, {0.5f, 1.0f}, {1.0f, 0.0f, 0.0f}));
        const auto firstRing = static_cast<uint32_t>(outVertices.Size());
        for (int i = 1; i <= HR; i++) {
            const float phi = pi * 0.5f * (1.0f - static_cast<float>(i) / static_cast<float>(HR));
            const Vec2 n = glm::normalize(Vec2{b * cosf(phi), a * sinf(phi)}) * sign;
            for (int j = 0; j <= N; j++) {
                const float angle = static_cast<float>(j) / static_cast<float>(N) * 2.0f * pi;
                const float cx = cosf(angle), cz = sinf(angle);
                outVertices.PushBack(vert({cx * a * cosf(phi), b * sinf(phi), cz * a * cosf(phi)}, {cx * n.x, n.y, cz * n.x},
                                          {static_cast<float>(j) / static_cast<float>(N), static_cast<float>(HR - i) / static_cast<float>(HR)}, {-cz, 0.0f, cx}));
            }
        }
        auto tri = [&](uint32_t x, uint32_t y, uint32_t z) {
            const uint32_t t[] = {x, bOutward ? y : z, bOutward ? z : y};
            outIndices.Append(t, t + 3);
        };
        const uint32_t ringVerts = static_cast<uint32_t>(N + 1);
        for (uint32_t j = 0; j < static_cast<uint32_t>(N); j++) {
            tri(pole, firstRing + j + 1, firstRing + j);
        }
        for (uint32_t i = 0; i + 1 < static_cast<uint32_t>(HR); i++) {
            for (uint32_t j = 0; j < static_cast<uint32_t>(N); j++) {
                const uint32_t a0 = firstRing + i * ringVerts + j, a1 = a0 + 1;
                const uint32_t b0 = a0 + ringVerts, b1 = b0 + 1;
                tri(a0, a1, b0);
                tri(b0, a1, b1);
            }
        }
    };

    addDome(ro, ro * hs, true);

    // Base: a disc on the solid dome, the rim between the two shells on the hollow one. Faces -Y.
    const float ri = bHollow ? p.innerRadius : 0.0f;
    if (bHollow) {
        // Inner shell keeps the wall thickness at the crown too.
        addDome(ri, std::max(0.001f, ro * hs - (ro - ri)), false);
    }
    const auto baseStart = static_cast<uint32_t>(outVertices.Size());
    for (int j = 0; j <= N; j++) {
        const float angle = static_cast<float>(j) / static_cast<float>(N) * 2.0f * pi;
        const float cx = cosf(angle), cz = sinf(angle);
        outVertices.PushBack(vert({cx * ro, 0.0f, cz * ro}, {0.0f, -1.0f, 0.0f}, {cx * 0.5f + 0.5f, cz * 0.5f + 0.5f}, {1.0f, 0.0f, 0.0f}));
        outVertices.PushBack(vert({cx * ri, 0.0f, cz * ri}, {0.0f, -1.0f, 0.0f}, {cx * 0.5f * ri / ro + 0.5f, cz * 0.5f * ri / ro + 0.5f}, {1.0f, 0.0f, 0.0f}));
    }
    for (uint32_t j = 0; j < static_cast<uint32_t>(N); j++) {
        const uint32_t o0 = baseStart + 2 * j, i0 = o0 + 1, o1 = o0 + 2, i1 = o0 + 3;
        const uint32_t t[] = {i0, o0, o1, i0, o1, i1};
        outIndices.Append(t, t + 6);
    }

    return !outVertices.IsEmpty() && !outIndices.IsEmpty();
}

bool GeneratePipeGeometry(const Assets::PipeParams& p, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices)
{
    Assets::PipeArcCorner corners[Assets::MAX_PIPE_SLICES + 2];
    const int N = p.ArcCorners(corners) - 1;
    const float ro = std::max(0.01f, p.outerRadius);
    const float ri = std::max(0.001f, std::min(p.innerRadius, ro - 0.001f));
    const float hh = p.height * 0.5f;
    const float drop = p.IsSloped() ? p.innerDrop : 0.0f;
    const float slopeStart = drop != 0.0f ? glm::clamp(ro - std::max(p.lipWidth, 0.0f), std::min(ri + 0.01f, ro), ro) : ro;

    auto vert = [](Vec3 pos, Vec3 normal, Vec2 uv, Vec3 tangent) {
        Assets::FullVertex v{};
        v.position = pos;
        v.normal = normal;
        v.uv = uv;
        v.tangent = {tangent.x, tangent.y, tangent.z, 1.0f};
        v.color = {1, 1, 1, 1};
        return v;
    };
    auto ring = [&](int j, float r, float y) { return Vec3{cosf(corners[j].angle) * r * corners[j].scale, y, sinf(corners[j].angle) * r * corners[j].scale}; };

    auto addWall = [&](float radius, float yBottom, float yTop, bool bOutward) {
        const auto base = static_cast<uint32_t>(outVertices.Size());
        for (int j = 0; j <= N; j++) {
            const float cx = cosf(corners[j].angle), cz = sinf(corners[j].angle);
            const Vec3 n = bOutward ? Vec3{cx, 0, cz} : Vec3{-cx, 0, -cz};
            const float u = static_cast<float>(j) / static_cast<float>(N);
            outVertices.PushBack(vert(ring(j, radius, yBottom), n, {u, 0.0f}, {-cz, 0, cx}));
            outVertices.PushBack(vert(ring(j, radius, yTop), n, {u, 1.0f}, {-cz, 0, cx}));
        }
        for (uint32_t j = 0; j < static_cast<uint32_t>(N); j++) {
            const uint32_t a0 = base + j * 2, a1 = a0 + 1, b0 = a0 + 2, b1 = a0 + 3;
            if (bOutward) {
                const uint32_t t[] = {a0, a1, b0, a1, b1, b0};
                outIndices.Append(t, t + 6);
            }
            else {
                const uint32_t t[] = {a0, b0, a1, a1, b0, b1};
                outIndices.Append(t, t + 6);
            }
        }
    };

    // Annular band from rOuter at yOuter to rInner at yInner; top faces +Y, bottom faces -Y.
    auto addBand = [&](float rOuter, float yOuter, float rInner, float yInner, bool bTop) {
        if (rOuter - rInner <= POSITION_EPSILON) { return; }
        const float slope = (yOuter - yInner) / (rOuter - rInner);
        const float uSign = bTop ? -1.0f : 1.0f;
        auto pushPair = [&](int j, float frameAngle) {
            const float cx = cosf(corners[j].angle), cz = sinf(corners[j].angle);
            const Vec3 n = glm::normalize(Vec3{0.0f, 1.0f, 0.0f} - slope * Vec3{cx, 0.0f, cz}) * (bTop ? 1.0f : -1.0f);
            const Vec3 axisX{cosf(frameAngle), 0.0f, sinf(frameAngle)};
            const Vec3 axisZ{-axisX.z, 0.0f, axisX.x};
            const Vec3 axis = axisX * uSign;
            const Vec3 tangent = glm::normalize(axis - n * glm::dot(axis, n));
            for (const Vec3 pos : {ring(j, rOuter, yOuter), ring(j, rInner, yInner)}) {
                outVertices.PushBack(vert(pos, n, {uSign * glm::dot(pos, axisX), glm::dot(pos, axisZ)}, tangent));
            }
        };
        const auto base = static_cast<uint32_t>(outVertices.Size());
        if (p.bFacetUVs) {
            for (int j = 0; j < N; j++) {
                const float mid = p.FacetMidAngle(corners, j);
                pushPair(j, mid);
                pushPair(j + 1, mid);
            }
        }
        else {
            for (int j = 0; j <= N; j++) { pushPair(j, 0.0f); }
        }
        const uint32_t stride = p.bFacetUVs ? 4 : 2;
        for (uint32_t j = 0; j < static_cast<uint32_t>(N); j++) {
            const uint32_t oa = base + j * stride, oi = oa + 1, na = oa + 2, ni = oa + 3;
            if (bTop) {
                const uint32_t t[] = {oa, oi, na, oi, ni, na};
                outIndices.Append(t, t + 6);
            }
            else {
                const uint32_t t[] = {oa, na, oi, oi, na, ni};
                outIndices.Append(t, t + 6);
            }
        }
    };

    // Pie over the swept arc at the bore radius; faces +Y when bUp.
    auto addDisc = [&](float radius, float y, bool bUp) {
        const Vec3 n{0.0f, bUp ? 1.0f : -1.0f, 0.0f};
        const Vec3 tangent{bUp ? -1.0f : 1.0f, 0.0f, 0.0f};
        const float uSign = bUp ? -1.0f : 1.0f;
        const auto centre = static_cast<uint32_t>(outVertices.Size());
        outVertices.PushBack(vert({0.0f, y, 0.0f}, n, {0.0f, 0.0f}, tangent));
        for (int j = 0; j <= N; j++) {
            const Vec3 pos = ring(j, radius, y);
            outVertices.PushBack(vert(pos, n, {uSign * pos.x, pos.z}, tangent));
        }
        for (uint32_t j = 0; j < static_cast<uint32_t>(N); j++) {
            const uint32_t a = centre + 1 + j, b = a + 1;
            const uint32_t t[] = {centre, bUp ? b : a, bUp ? a : b};
            outIndices.Append(t, t + 3);
        }
    };

    const float boreBottom = -hh - drop;
    const float boreTop = hh - drop;
    const float capDepth = p.CapDepth();
    const float wallBottom = p.bCapBottom ? boreBottom + capDepth : boreBottom;
    const float wallTop = p.bCapTop ? boreTop - capDepth : boreTop;
    const bool bOpenBore = wallTop - wallBottom > POSITION_EPSILON;

    addWall(ro, -hh, hh, true);
    if (bOpenBore) { addWall(ri, wallBottom, wallTop, false); }
    for (const float y : {hh, -hh}) {
        const bool bTop = y > 0.0f;
        addBand(ro, y, slopeStart, y, bTop);
        addBand(slopeStart, y, ri, y - drop, bTop);
    }
    if (p.bCapTop) {
        addDisc(ri, boreTop, true);
        if (bOpenBore) { addDisc(ri, wallTop, false); }
    }
    if (p.bCapBottom) {
        addDisc(ri, boreBottom, false);
        if (bOpenBore) { addDisc(ri, wallBottom, true); }
    }

    if (p.IsPartial()) {
        // Flat quad in the radial plane at angle; profile corners given as (radius, y), wound to face along n.
        auto addCapQuad = [&](int j, Vec3 n, const Vec2 (&profile)[4]) {
            const float cx = cosf(corners[j].angle), cz = sinf(corners[j].angle);
            Vec3 pos[4];
            for (int k = 0; k < 4; k++) { pos[k] = ring(j, profile[k].x, profile[k].y); }
            if (glm::dot(glm::cross(pos[1] - pos[0], pos[2] - pos[0]), n) < 0.0f) {
                std::swap(pos[1], pos[3]);
            }
            const Vec3 tangent{cx, 0.0f, cz};
            const auto base = static_cast<uint32_t>(outVertices.Size());
            for (const Vec3& q : pos) { outVertices.PushBack(vert(q, n, {glm::dot(q, tangent), q.y}, tangent)); }
            const uint32_t t[] = {base, base + 1, base + 2, base, base + 2, base + 3};
            outIndices.Append(t, t + 6);
        };
        // Split at the lip so each piece is convex.
        const Vec2 lip[4] = {{ro, -hh}, {ro, hh}, {slopeStart, hh}, {slopeStart, -hh}};
        const Vec2 slope[4] = {{slopeStart, -hh}, {slopeStart, hh}, {ri, hh - drop}, {ri, -hh - drop}};
        for (const int j : {0, N}) {
            const float side = j == 0 ? 1.0f : -1.0f;
            const Vec3 n = Vec3{sinf(corners[j].angle), 0.0f, -cosf(corners[j].angle)} * side;
            if (ro - slopeStart > POSITION_EPSILON) { addCapQuad(j, n, lip); }
            addCapQuad(j, n, slope);
            if (p.bCapTop) {
                const Vec2 plug[4] = {{0.0f, wallTop}, {ri, wallTop}, {ri, boreTop}, {0.0f, boreTop}};
                addCapQuad(j, n, plug);
            }
            if (p.bCapBottom) {
                const Vec2 plug[4] = {{0.0f, boreBottom}, {ri, boreBottom}, {ri, wallBottom}, {0.0f, wallBottom}};
                addCapQuad(j, n, plug);
            }
        }
    }

    // Every quad is planar, so unwelding per triangle gives each facet one normal.
    if (p.bFlatShaded) {
        const Core::Vector<Assets::FullVertex> welded(outVertices);
        outVertices.Clear();
        outVertices.Reserve(outIndices.Size());
        for (size_t i = 0; i + 2 < outIndices.Size(); i += 3) {
            const Assets::FullVertex tri[3] = {welded[outIndices[i]], welded[outIndices[i + 1]], welded[outIndices[i + 2]]};
            const Vec3 n = glm::normalize(glm::cross(tri[1].position - tri[0].position, tri[2].position - tri[0].position));
            for (Assets::FullVertex v : tri) {
                const Vec3 t = Vec3(v.tangent);
                v.normal = n;
                v.tangent = Vec4(glm::normalize(t - n * glm::dot(t, n)), v.tangent.w);
                outVertices.PushBack(v);
            }
        }
        for (size_t i = 0; i < outIndices.Size(); i++) { outIndices[i] = static_cast<uint32_t>(i); }
    }

    return !outVertices.IsEmpty() && !outIndices.IsEmpty();
}

bool GeneratePolarCofferedSlabGeometry(const Assets::CofferedSlabParams& p, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices)
{
    const float ri = glm::max(p.innerRadius, 0.0f);
    const float ro = glm::max(p.outerRadius, ri + 0.01f);
    const float depth = glm::max(p.beamDepth, 0.0f);
    const float top = depth + glm::max(p.slabThickness, 0.001f);
    const int32_t sectors = glm::clamp(p.cellsX, 1, 64);
    const int32_t rings = glm::clamp(p.cellsZ, 1, 64);
    const int32_t sides = p.polygonSides > 0 ? glm::clamp(p.polygonSides, 3, 256) : glm::max(64, sectors * 4);
    const float halfW = glm::max(p.beamWidth, 0.001f) * 0.5f;
    const float halfGap = glm::min(glm::max(p.twinGap, 0.0f), p.beamWidth * 0.9f) * 0.5f;
    const float turn = static_cast<float>(sides);
    const float facetChord = 2.0f * glm::sin(glm::pi<float>() / turn);

    // u runs 0..sides around the circle, one unit per facet, radii on the facet vertices; f picks the facet so u = f + 1 lands exactly on its end vertex.
    auto facetOf = [&](float u) { return glm::clamp(static_cast<int32_t>(glm::floor(u)), 0, sides - 1); };
    auto point = [&](int32_t f, float u, float r, float y) {
        const float a0 = static_cast<float>(f) / turn * glm::two_pi<float>();
        const float a1 = static_cast<float>(f + 1) / turn * glm::two_pi<float>();
        const float t = u - static_cast<float>(f);
        return Vec3(r * glm::mix(glm::cos(a0), glm::cos(a1), t), y, r * glm::mix(glm::sin(a0), glm::sin(a1), t));
    };
    auto facetNormal = [&](int32_t f) {
        const float a = (static_cast<float>(f) + 0.5f) / turn * glm::two_pi<float>();
        return Vec3(glm::cos(a), 0.0f, glm::sin(a));
    };

    auto addBand = [](Core::Vector<glm::vec2>& out, float c, float hw, float hg, float lo, float hi) {
        const glm::vec2 band{glm::max(c - hw, lo), glm::min(c + hw, hi)};
        if (hg > 0.0f) {
            if (glm::min(c - hg, band.y) > band.x) { out.PushBack({band.x, glm::min(c - hg, band.y)}); }
            if (band.y > glm::max(c + hg, band.x)) { out.PushBack({glm::max(c + hg, band.x), band.y}); }
        }
        else if (band.y > band.x) {
            out.PushBack(band);
        }
    };
    auto inBands = [](const glm::vec2* bands, size_t count, float v) {
        for (size_t i = 0; i < count; ++i) {
            if (v > bands[i].x && v < bands[i].y) { return true; }
        }
        return false;
    };
    auto sortUnique = [](float* v, size_t count) {
        std::sort(v, v + count);
        size_t unique = count > 0 ? 1 : 0;
        for (size_t i = 1; i < count; ++i) {
            if (v[i] - v[unique - 1] > GEOMETRY_EPSILON) { v[unique++] = v[i]; }
        }
        return unique;
    };

    Core::Vector<glm::vec2> ringBands(&scratch, Core::AllocTag::AssetModel);
    Core::Vector<float> ringCentres(&scratch, Core::AllocTag::AssetModel);
    if (depth > 0.0f) {
        const bool bGeometric = p.bGeometricRings && ri > 0.01f;
        for (int32_t i = 0; i <= rings; ++i) {
            const float s = static_cast<float>(i) / static_cast<float>(rings);
            const float c = bGeometric ? ri * glm::pow(ro / ri, s) : glm::mix(ri, ro, s);
            ringCentres.PushBack(c);
            if (!p.bEdgeBeams && (i == 0 || i == rings)) { continue; }
            addBand(ringBands, c, halfW, halfGap, ri, ro);
        }
    }
    Core::Vector<float> rs(&scratch, Core::AllocTag::AssetModel);
    rs.PushBack(ri);
    rs.PushBack(ro);
    for (const glm::vec2& band : ringBands) {
        rs.PushBack(band.x);
        rs.PushBack(band.y);
    }
    const size_t radialBreaks = sortUnique(rs.Data(), rs.Size());
    while (rs.Size() > radialBreaks) { rs.PopBack(); }
    const size_t rows = rs.Size() - 1;

    // Per row: radial beam bands in u (width held in metres at the row's mid radius, so beams taper slightly within a row) and the u breaks they make.
    struct RowRange
    {
        size_t bandStart;
        size_t bandCount;
        size_t breakStart;
        size_t breakCount;
    };
    Core::Vector<RowRange> rowRanges(&scratch, Core::AllocTag::AssetModel);
    Core::Vector<glm::vec2> sectorBands(&scratch, Core::AllocTag::AssetModel);
    Core::Vector<float> breaks(&scratch, Core::AllocTag::AssetModel);
    for (size_t j = 0; j < rows; ++j) {
        RowRange range{sectorBands.Size(), 0, breaks.Size(), 0};
        const float unitsPerMetre = 1.0f / (0.5f * (rs[j] + rs[j + 1]) * facetChord);
        if (depth > 0.0f) {
            for (int32_t k = 0; k < sectors; ++k) {
                const float c = turn * static_cast<float>(k) / static_cast<float>(sectors);
                for (const float shift : {0.0f, turn, -turn}) {
                    addBand(sectorBands, c + shift, halfW * unitsPerMetre, halfGap * unitsPerMetre, 0.0f, turn);
                }
            }
        }
        range.bandCount = sectorBands.Size() - range.bandStart;
        for (int32_t f = 0; f <= sides; ++f) { breaks.PushBack(static_cast<float>(f)); }
        for (size_t i = range.bandStart; i < sectorBands.Size(); ++i) {
            breaks.PushBack(sectorBands[i].x);
            breaks.PushBack(sectorBands[i].y);
        }
        range.breakCount = sortUnique(breaks.Data() + range.breakStart, breaks.Size() - range.breakStart);
        while (breaks.Size() > range.breakStart + range.breakCount) { breaks.PopBack(); }
        rowRanges.PushBack(range);
    }
    auto filledCrossing = [&](size_t row, float u) {
        if (p.crossingFill <= 0.0f || halfGap <= 0.0f) { return false; }
        const float rMid = 0.5f * (rs[row] + rs[row + 1]);
        int32_t ring = -1;
        for (int32_t i = 0; i < static_cast<int32_t>(ringCentres.Size()); ++i) {
            if (glm::abs(rMid - ringCentres[i]) < halfGap) { ring = i; }
        }
        if (ring < 0) { return false; }
        const float halfGapU = halfGap / (rMid * facetChord);
        for (int32_t k = 0; k < sectors; ++k) {
            const float d = glm::mod(u - turn * static_cast<float>(k) / static_cast<float>(sectors) + 0.5f * turn, turn) - 0.5f * turn;
            if (glm::abs(d) < halfGapU) { return p.IsCrossingFilled(ring, k); }
        }
        return false;
    };
    auto bottomAt = [&](size_t row, float u) {
        const RowRange& range = rowRanges[row];
        const bool bRingBeam = inBands(ringBands.Data(), ringBands.Size(), 0.5f * (rs[row] + rs[row + 1]));
        return bRingBeam || inBands(sectorBands.Data() + range.bandStart, range.bandCount, u) || filledCrossing(row, u) ? 0.0f : depth;
    };

    auto addQuad = [&](const Vec3& n, Vec3 q0, Vec3 q1, Vec3 q2, Vec3 q3) {
        if (glm::dot(glm::cross(q1 - q0, q2 - q0), n) < 0.0f) { std::swap(q1, q3); }
        const Vec3 t = glm::abs(n.y) > 0.5f ? Vec3(n.y > 0.0f ? -1.0f : 1.0f, 0.0f, 0.0f) : glm::normalize(Vec3(n.z, 0.0f, -n.x));
        const Vec3 b = glm::cross(n, t);
        const auto base = static_cast<uint32_t>(outVertices.Size());
        for (const Vec3& q : {q0, q1, q2, q3}) {
            Assets::FullVertex v{};
            v.position = q;
            v.normal = n;
            v.uv = {glm::dot(q, t), glm::dot(q, b)};
            v.tangent = {t.x, t.y, t.z, 1.0f};
            v.color = {1, 1, 1, 1};
            outVertices.PushBack(v);
        }
        for (const uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) { outIndices.PushBack(base + k); }
    };

    for (int32_t f = 0; f < sides; ++f) {
        const float u0 = static_cast<float>(f);
        addQuad({0, 1, 0}, point(f, u0, ri, top), point(f, u0 + 1.0f, ri, top), point(f, u0 + 1.0f, ro, top), point(f, u0, ro, top));
    }
    for (size_t j = 0; j < rows; ++j) {
        const float* b = breaks.Data() + rowRanges[j].breakStart;
        const size_t segs = rowRanges[j].breakCount - 1;
        const float r0 = rs[j];
        const float r1 = rs[j + 1];
        for (size_t i = 0; i < segs; ++i) {
            const float uMid = 0.5f * (b[i] + b[i + 1]);
            const int32_t f = facetOf(uMid);
            const float y = bottomAt(j, uMid);
            addQuad({0, -1, 0}, point(f, b[i], r0, y), point(f, b[i + 1], r0, y), point(f, b[i + 1], r1, y), point(f, b[i], r1, y));
        }
        // Radial beam sides face the coffer, whose underside is higher; the wrap closes u = 0 against the last segment.
        for (size_t i = 0; i < segs; ++i) {
            const size_t prev = (i + segs - 1) % segs;
            const float ya = bottomAt(j, 0.5f * (b[prev] + b[prev + 1]));
            const float yb = bottomAt(j, 0.5f * (b[i] + b[i + 1]));
            if (ya == yb) { continue; }
            const float u = b[i];
            const int32_t f = facetOf(0.5f * (b[i] + b[i + 1]));
            const Vec3 radial = point(f, u, r1, 0.0f) - point(f, u, r0, 0.0f);
            const Vec3 along = point(f, b[i + 1], r1, 0.0f) - point(f, u, r1, 0.0f);
            Vec3 n = glm::normalize(glm::cross(Vec3(0.0f, 1.0f, 0.0f), radial));
            if ((glm::dot(n, along) > 0.0f) != (yb > ya)) { n = -n; }
            const float lo = glm::min(ya, yb);
            const float hi = glm::max(ya, yb);
            addQuad(n, point(f, u, r0, lo), point(f, u, r1, lo), point(f, u, r1, hi), point(f, u, r0, hi));
        }
    }
    // Ring-beam sides plus the inner and outer edges, split on both neighbouring rows' breaks; the hole and the outside count as solid up to the top.
    Core::Vector<float> merged(&scratch, Core::AllocTag::AssetModel);
    for (size_t j = 0; j <= rows; ++j) {
        merged.Clear();
        if (j > 0) {
            const float* b = breaks.Data() + rowRanges[j - 1].breakStart;
            merged.Append(b, b + rowRanges[j - 1].breakCount);
        }
        if (j < rows) {
            const float* b = breaks.Data() + rowRanges[j].breakStart;
            merged.Append(b, b + rowRanges[j].breakCount);
        }
        const size_t count = sortUnique(merged.Data(), merged.Size());
        const float r = rs[j];
        for (size_t i = 0; i + 1 < count; ++i) {
            const float uMid = 0.5f * (merged[i] + merged[i + 1]);
            const float yIn = j > 0 ? bottomAt(j - 1, uMid) : top;
            const float yOut = j < rows ? bottomAt(j, uMid) : top;
            if (yIn == yOut) { continue; }
            const int32_t f = facetOf(uMid);
            const Vec3 n = facetNormal(f) * (yOut > yIn ? 1.0f : -1.0f);
            const float lo = glm::min(yIn, yOut);
            const float hi = glm::max(yIn, yOut);
            addQuad(n, point(f, merged[i], r, lo), point(f, merged[i + 1], r, lo), point(f, merged[i + 1], r, hi), point(f, merged[i], r, hi));
        }
    }
    return !outIndices.IsEmpty();
}

bool GenerateNonAnalyticProceduralGeometry(const Assets::ProceduralParams& params, Core::TlsfAllocator& scratch, Core::Vector<Assets::FullVertex>& outVertices, Core::Vector<uint32_t>& outIndices)
{
    if (const auto* p = std::get_if<Assets::CofferedSlabParams>(&params); p != nullptr && p->bPolar) { return GeneratePolarCofferedSlabGeometry(*p, scratch, outVertices, outIndices); }
    if (const auto* p = std::get_if<Assets::HemisphereParams>(&params); p != nullptr && p->IsHollow()) { return GenerateHemisphereGeometry(*p, outVertices, outIndices); }
    if (const auto* p = std::get_if<Assets::PipeParams>(&params); p != nullptr && p->IsSloped()) { return GeneratePipeGeometry(*p, outVertices, outIndices); }
    if (const auto* p = std::get_if<Assets::KleinBottleParams>(&params)) { return GenerateKleinBottleGeometry(*p, scratch, outVertices, outIndices); }
    if (const auto* p = std::get_if<Assets::TrefoilKnotParams>(&params)) { return GenerateTrefoilKnotGeometry(*p, scratch, outVertices, outIndices); }
    if (const auto* p = std::get_if<Assets::CurvedRampParams>(&params)) { return GenerateCurvedRampGeometry(*p, scratch, outVertices, outIndices); }
    if (const auto* p = std::get_if<Assets::BowlParams>(&params)) { return GenerateBowlGeometry(*p, scratch, outVertices, outIndices); }
    return false;
}
} // Assets
