#pragma once

#include <glm/glm.hpp>

#include "ChunkManager.hpp"

enum class RaycastStatus {
    Hit,
    Miss,
    Unknown
};

struct BlockRaycastResult {
    RaycastStatus status = RaycastStatus::Miss;

    glm::ivec3 blockPosition{0};
    glm::ivec3 faceNormal{0};

    float distance = 0.0f;
};

class BlockRaycaster {
public:
    static BlockRaycastResult Cast(
        const glm::vec3& origin,
        const glm::vec3& direction,
        float maxDistance,
        const ChunkManager& world
    );
};