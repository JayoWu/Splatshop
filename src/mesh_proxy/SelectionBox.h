#pragma once

// Shared by the CPU geometry tools and the runtime-compiled CUDA kernels.
#ifndef __CUDACC_RTC__
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#endif

namespace mesh_proxy {
constexpr int maxBoxes = 16;

struct BoxRegion {
    glm::mat3 inverseRotation;
    glm::vec3 center, halfSize;

    bool contains(glm::vec3 worldPoint) const {
        auto q = inverseRotation * (worldPoint - center);
        return fabsf(q.x) <= halfSize.x && fabsf(q.y) <= halfSize.y && fabsf(q.z) <= halfSize.z;
    }
};

// A small by-value CUDA argument. Overlapping boxes select each row only once.
struct BoxQuery {
    BoxRegion regions[maxBoxes];
    int count;

    bool contains(glm::vec3 worldPoint) const {
        for (int i = 0; i < count; ++i)
            if (regions[i].contains(worldPoint)) return true;
        return false;
    }
};

#ifndef __CUDACC_RTC__
struct SelectionBox {
    glm::vec3 center{0}, size{1};
    glm::quat rotation{1,0,0,0};

    void setRotation(const glm::mat3& axes) {
        const auto q = glm::quat_cast(axes);
        rotation = q / std::sqrt(glm::dot(q,q));
    }
    BoxRegion region() const {
        return {glm::transpose(glm::mat3_cast(rotation)), center, size * 0.5f};
    }
    glm::mat4 matrix() const {
        glm::mat4 m = glm::mat4_cast(rotation);
        for (int i = 0; i < 3; ++i) m[i] *= size[i];
        m[3] = glm::vec4(center,1);
        return m;
    }
    static SelectionBox bounds(glm::vec3 lo, glm::vec3 hi) {
        return {(lo + hi) * 0.5f, glm::max(hi - lo, glm::vec3(0.0001f))};
    }
    bool valid() const {
        return glm::all(glm::greaterThanEqual(size, glm::vec3(0.0001f)))
            && std::isfinite(glm::dot(center,center) + glm::dot(size,size))
            && std::abs(glm::dot(rotation,rotation) - 1.0f) < 0.001f;
    }
};
#endif
} // namespace mesh_proxy
