//
// Created by William on 2026-04-19.
//

#include "render_utils.h"


Vec2 OctEncode(Vec3 n)
{
    n /= glm::abs(n.x) + glm::abs(n.y) + glm::abs(n.z);
    if (n.z < 0.0f) {
        float x = n.x;
        n.x = (1.0f - glm::abs(n.y)) * (n.x >= 0.0f ? 1.0f : -1.0f);
        n.y = (1.0f - glm::abs(x)) * (n.y >= 0.0f ? 1.0f : -1.0f);
    }
    return glm::vec2(n.x, n.y);
}

Vec3 OctDecode(Vec2 f)
{
    glm::vec3 n = glm::vec3(f.x, f.y, 1.0f - glm::abs(f.x) - glm::abs(f.y));
    float t = glm::clamp(-n.z, 0.0f, 1.0f);
    n.x += n.x >= 0.0f ? -t : t;
    n.y += n.y >= 0.0f ? -t : t;
    return glm::normalize(n);
}
