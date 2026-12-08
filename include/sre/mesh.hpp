#pragma once

#include "sre/geometry.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sre {

struct Mesh {
    std::vector<Vec3> positions;
    std::vector<std::uint32_t> indices;
};

struct MeshLoadLimits {
    std::size_t max_vertices = 100000;
    std::size_t max_triangles = 100000;
    std::size_t max_file_bytes = 16u * 1024u * 1024u;
};

struct MeshLoadResult {
    bool success = false;
    std::string message;
    Mesh mesh;
};

// Loads the deliberately small Wavefront OBJ subset: v positions and f faces.
// Faces are triangulated as a fan. UVs, normals, materials and groups are ignored.
MeshLoadResult load_obj(const std::string& path,
                        const MeshLoadLimits& limits = {});

} // namespace sre
