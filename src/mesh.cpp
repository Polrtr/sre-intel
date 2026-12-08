#include "sre/mesh.hpp"

#include <cmath>
#include <fstream>
#include <sstream>
#include <string>

namespace sre {
namespace {
bool parse_face_index(const std::string& token, std::size_t vertex_count,
                      std::size_t& result) {
    const std::size_t slash = token.find('/');
    const std::string number = token.substr(0, slash);
    if (number.empty()) return false;
    try {
        std::size_t consumed = 0;
        const long long raw = std::stoll(number, &consumed);
        if (consumed != number.size() || raw == 0) return false;
        const long long resolved = raw > 0
            ? raw - 1
            : static_cast<long long>(vertex_count) + raw;
        if (resolved < 0 || static_cast<unsigned long long>(resolved) >= vertex_count)
            return false;
        result = static_cast<std::size_t>(resolved);
        return true;
    } catch (...) { return false; }
}
} // namespace

MeshLoadResult load_obj(const std::string& path, const MeshLoadLimits& limits) {
    MeshLoadResult result;
    std::ifstream file(path, std::ios::binary);
    if (!file) { result.message = "Cannot open OBJ file"; return result; }

    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0 || static_cast<unsigned long long>(size) > limits.max_file_bytes) {
        result.message = "OBJ file exceeds configured byte limit";
        return result;
    }
    file.seekg(0, std::ios::beg);

    std::string line;
    std::size_t line_number = 0;
    while (std::getline(file, line)) {
        ++line_number;
        std::istringstream input(line);
        std::string kind;
        input >> kind;
        if (kind.empty() || kind[0] == '#') continue;

        if (kind == "v") {
            Vec3 v{};
            if (!(input >> v.x >> v.y >> v.z) ||
                !std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
                result.message = "Invalid vertex at line " + std::to_string(line_number);
                return result;
            }
            if (result.mesh.positions.size() >= limits.max_vertices) {
                result.message = "OBJ vertex limit exceeded";
                return result;
            }
            result.mesh.positions.push_back(v);
        } else if (kind == "f") {
            std::vector<std::size_t> face;
            std::string token;
            while (input >> token) {
                if (!token.empty() && token[0] == '#') break;
                std::size_t index = 0;
                if (!parse_face_index(token, result.mesh.positions.size(), index)) {
                    result.message = "Invalid face index at line " + std::to_string(line_number);
                    return result;
                }
                face.push_back(index);
            }
            if (face.size() < 3) {
                result.message = "Face has fewer than three vertices at line " +
                                 std::to_string(line_number);
                return result;
            }
            const std::size_t new_triangles = face.size() - 2;
            if (new_triangles > limits.max_triangles -
                    result.mesh.indices.size() / 3) {
                result.message = "OBJ triangle limit exceeded";
                return result;
            }
            for (std::size_t i = 1; i + 1 < face.size(); ++i) {
                result.mesh.indices.push_back(static_cast<std::uint32_t>(face[0]));
                result.mesh.indices.push_back(static_cast<std::uint32_t>(face[i]));
                result.mesh.indices.push_back(static_cast<std::uint32_t>(face[i + 1]));
            }
        }
    }

    if (result.mesh.positions.empty() || result.mesh.indices.empty()) {
        result.message = "OBJ contains no renderable triangle mesh";
        return result;
    }
    result.success = true;
    result.message = "OBJ mesh loaded";
    return result;
}

} // namespace sre
