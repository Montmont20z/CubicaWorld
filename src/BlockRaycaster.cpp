#include "BlockRaycaster.hpp"
#include "ChunkManager.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

BlockRaycastResult BlockRaycaster::Cast(
    const glm::vec3& origin,
    const glm::vec3& direction,
    float maxDistance,
    const ChunkManager& world
) {
    BlockRaycastResult result{};

    if (maxDistance < 0.0f || glm::length(direction) < 1e-8f)
        return result;

    const glm::vec3 dir = glm::normalize(direction);

    // Initial voxel.
    // Convert world position into the voxel grid's coordinate space.
    // X and Z blocks are centred on integer coordinates.
    const glm::vec3 gridOrigin = origin + glm::vec3(0.5f, 0.0f, 0.5f);

    glm::ivec3 voxel = glm::ivec3(glm::floor(gridOrigin));

    // Direction of traversal for each axis.
    glm::ivec3 step(
        dir.x > 0 ? 1 : dir.x < 0 ? -1 : 0,
        dir.y > 0 ? 1 : dir.y < 0 ? -1 : 0,
        dir.z > 0 ? 1 : dir.z < 0 ? -1 : 0
    );
    
    // When starting exactly on a voxel boundary and moving
    // in the negative direction, start in the voxel being entered.
    for (int axis = 0; axis < 3; ++axis) {
        if (step[axis] < 0) {
            const float nearestBoundary = std::round(origin[axis]);

            if (std::abs(origin[axis] - nearestBoundary) < 1e-6f) {
                --voxel[axis];
            }
        }
    }

    const float infinity = std::numeric_limits<float>::infinity();

    // Distance along the ray between voxel boundary crossings.
    glm::vec3 tDelta(
        dir.x != 0.0f ? 1.0f / std::abs(dir.x) : infinity,
        dir.y != 0.0f ? 1.0f / std::abs(dir.y) : infinity,
        dir.z != 0.0f ? 1.0f / std::abs(dir.z) : infinity
    );

    // Distance to the first boundary on each axis.
    glm::vec3 tMax;

    for (int axis = 0; axis < 3; ++axis) {
        if (step[axis] > 0) {
            tMax[axis] =
                (static_cast<float>(voxel[axis] + 1) - gridOrigin[axis])
                / dir[axis];
        }
        else if (step[axis] < 0) {
            tMax[axis] =
                (gridOrigin[axis] - static_cast<float>(voxel[axis]))
                / -dir[axis];
        }
        else {
            tMax[axis] = infinity;
        }
    }

    // Check the starting voxel.
    auto query = world.QueryBlock(voxel);

    if (query == BlockQueryResult::Unknown) {
        result.status = RaycastStatus::Unknown;
        result.blockPosition = voxel;
        result.distance = 0.0f;
        return result;
    }

    if (query == BlockQueryResult::Solid) {
        result.status = RaycastStatus::Hit;
        result.blockPosition = voxel;
        result.faceNormal = glm::ivec3(0);
        result.distance = 0.0f;
        return result;
    }

    float distance = 0.0f;

    while (true) {

        // Find the next voxel boundary.
        distance = std::min({
            tMax.x,
            tMax.y,
            tMax.z
        });

        if (distance > maxDistance)
            break;

        // Handle simultaneous boundary crossings.
        const float tieEpsilon =
            1e-6f * std::max(1.0f, std::abs(distance));

        const bool crossX =
            std::abs(tMax.x - distance) <= tieEpsilon;

        const bool crossY =
            std::abs(tMax.y - distance) <= tieEpsilon;

        const bool crossZ =
            std::abs(tMax.z - distance) <= tieEpsilon;

        // Advance all tied axes simultaneously.
        if (crossX) {
            voxel.x += step.x;
            tMax.x += tDelta.x;
        }

        if (crossY) {
            voxel.y += step.y;
            tMax.y += tDelta.y;
        }

        if (crossZ) {
            voxel.z += step.z;
            tMax.z += tDelta.z;
        }

        // Deterministic face-normal priority for ties: X, then Y, then Z.
        glm::ivec3 normal(0);

        if (crossX)
            normal.x = -step.x;
        else if (crossY)
            normal.y = -step.y;
        else if (crossZ)
            normal.z = -step.z;

        query = world.QueryBlock(voxel);

        // Unknown chunks must not be silently treated as air.
        if (query == BlockQueryResult::Unknown) {
            result.status = RaycastStatus::Unknown;
            result.blockPosition = voxel;
            result.faceNormal = normal;
            result.distance = distance;
            return result;
        }

        if (query == BlockQueryResult::Solid) {
            result.status = RaycastStatus::Hit;
            result.blockPosition = voxel;
            result.faceNormal = normal;
            result.distance = distance;
            return result;
        }
    }

    result.status = RaycastStatus::Miss;
    result.distance = maxDistance;
    return result;
}