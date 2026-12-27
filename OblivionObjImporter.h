#pragma once

#include <cmath>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace ob
{
    struct ImportedObjMesh
    {
        // Renderer layout: position(3), normal(3), color(3), uv(2).
        std::vector<float> vertices;
        std::vector<uint32_t> indices;
        std::string meshName;
    };

    namespace obj_import_detail
    {
        struct VertexKey
        {
            int position = -1;
            int texcoord = -1;
            int normal = -1;

            bool operator==(const VertexKey& other) const
            {
                return position == other.position && texcoord == other.texcoord &&
                    normal == other.normal;
            }
        };

        struct VertexKeyHash
        {
            size_t operator()(const VertexKey& key) const
            {
                size_t h = static_cast<size_t>(key.position + 1);
                h = h * 16777619u ^ static_cast<size_t>(key.texcoord + 1);
                h = h * 16777619u ^ static_cast<size_t>(key.normal + 1);
                return h;
            }
        };

        inline bool ResolveIndex(const std::string& text, size_t count, int& out)
        {
            if (text.empty() || count > static_cast<size_t>(INT32_MAX))
                return false;
            char* end = nullptr;
            const long value = std::strtol(text.c_str(), &end, 10);
            if (!end || *end != '\0' || value == 0 ||
                value < static_cast<long>(INT32_MIN) ||
                value > static_cast<long>(INT32_MAX))
                return false;

            const long resolved = value > 0 ? value - 1 : static_cast<long>(count) + value;
            if (resolved < 0 || resolved >= static_cast<long>(count))
                return false;
            out = static_cast<int>(resolved);
            return true;
        }

        inline bool ParseFaceVertex(const std::string& token, size_t positionCount,
            size_t texcoordCount, size_t normalCount, VertexKey& out)
        {
            const size_t firstSlash = token.find('/');
            const size_t secondSlash = firstSlash == std::string::npos
                ? std::string::npos : token.find('/', firstSlash + 1);
            const std::string position = token.substr(0, firstSlash);
            if (!ResolveIndex(position, positionCount, out.position))
                return false;

            if (firstSlash != std::string::npos)
            {
                const size_t texcoordEnd = secondSlash == std::string::npos
                    ? token.size() : secondSlash;
                const std::string texcoord = token.substr(firstSlash + 1,
                    texcoordEnd - firstSlash - 1);
                if (!texcoord.empty() && !ResolveIndex(texcoord, texcoordCount, out.texcoord))
                    return false;
                if (secondSlash != std::string::npos)
                {
                    const std::string normal = token.substr(secondSlash + 1);
                    if (!normal.empty() && !ResolveIndex(normal, normalCount, out.normal))
                        return false;
                }
            }
            return true;
        }
    }

    inline bool LoadWavefrontObj(const std::string& path, ImportedObjMesh& out,
        std::string& error, const std::atomic<bool>* cancelRequested = nullptr)
    {
        std::ifstream file(path);
        if (!file.is_open())
        {
            error = "Could not open OBJ file.";
            return false;
        }

        std::vector<float> positions;
        std::vector<float> texcoords;
        std::vector<float> normals;
        ImportedObjMesh loaded;
        std::unordered_map<obj_import_detail::VertexKey, uint32_t,
            obj_import_detail::VertexKeyHash> vertexMap;
        std::vector<uint8_t> needsGeneratedNormal;
        std::string line;
        size_t lineNumber = 0;

        while (std::getline(file, line))
        {
            if (cancelRequested && cancelRequested->load(std::memory_order_acquire))
            {
                error = "OBJ load canceled.";
                return false;
            }
            ++lineNumber;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::istringstream row(line);
            std::string tag;
            row >> tag;
            if (tag.empty() || tag[0] == '#') continue;

            if (tag == "v")
            {
                float x = 0, y = 0, z = 0;
                if (!(row >> x >> y >> z) || !std::isfinite(x) ||
                    !std::isfinite(y) || !std::isfinite(z))
                {
                    error = "Invalid position at OBJ line " + std::to_string(lineNumber) + ".";
                    return false;
                }
                positions.insert(positions.end(), { x, y, z });
            }
            else if (tag == "vt")
            {
                float u = 0, v = 0;
                if (!(row >> u) || !std::isfinite(u))
                {
                    error = "Invalid texture coordinate at OBJ line " + std::to_string(lineNumber) + ".";
                    return false;
                }
                if (!(row >> v)) v = 0.0f;
                if (!std::isfinite(v))
                {
                    error = "Invalid texture coordinate at OBJ line " + std::to_string(lineNumber) + ".";
                    return false;
                }
                texcoords.insert(texcoords.end(), { u, v });
            }
            else if (tag == "vn")
            {
                float x = 0, y = 0, z = 0;
                if (!(row >> x >> y >> z) || !std::isfinite(x) ||
                    !std::isfinite(y) || !std::isfinite(z))
                {
                    error = "Invalid normal at OBJ line " + std::to_string(lineNumber) + ".";
                    return false;
                }
                normals.insert(normals.end(), { x, y, z });
            }
            else if (tag == "f")
            {
                std::vector<uint32_t> face;
                std::string token;
                while (row >> token)
                {
                    if (cancelRequested && cancelRequested->load(std::memory_order_acquire))
                    {
                        error = "OBJ load canceled.";
                        return false;
                    }
                    if (!token.empty() && token[0] == '#') break;
                    obj_import_detail::VertexKey key;
                    if (!obj_import_detail::ParseFaceVertex(token,
                        positions.size() / 3, texcoords.size() / 2,
                        normals.size() / 3, key))
                    {
                        error = "Invalid face reference at OBJ line " + std::to_string(lineNumber) + ".";
                        return false;
                    }

                    auto found = vertexMap.find(key);
                    if (found == vertexMap.end())
                    {
                        if (loaded.vertices.size() / 11 >= UINT32_MAX)
                        {
                            error = "OBJ has too many unique vertices.";
                            return false;
                        }
                        const uint32_t index = static_cast<uint32_t>(loaded.vertices.size() / 11);
                        const size_t p = static_cast<size_t>(key.position) * 3;
                        loaded.vertices.insert(loaded.vertices.end(), {
                            positions[p], positions[p + 1], positions[p + 2],
                            0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f });
                        if (key.normal >= 0)
                        {
                            const size_t n = static_cast<size_t>(key.normal) * 3;
                            loaded.vertices[index * 11 + 3] = normals[n];
                            loaded.vertices[index * 11 + 4] = normals[n + 1];
                            loaded.vertices[index * 11 + 5] = normals[n + 2];
                        }
                        if (key.texcoord >= 0)
                        {
                            const size_t t = static_cast<size_t>(key.texcoord) * 2;
                            loaded.vertices[index * 11 + 9] = texcoords[t];
                            loaded.vertices[index * 11 + 10] = 1.0f - texcoords[t + 1];
                        }
                        needsGeneratedNormal.push_back(key.normal < 0 ? 1 : 0);
                        vertexMap.emplace(key, index);
                        face.push_back(index);
                    }
                    else face.push_back(found->second);
                }

                if (face.size() < 3)
                {
                    error = "Face has fewer than three vertices at OBJ line " + std::to_string(lineNumber) + ".";
                    return false;
                }
                for (size_t i = 1; i + 1 < face.size(); ++i)
                {
                    const uint32_t a = face[0], b = face[i], c = face[i + 1];
                    if (a == b || b == c || c == a) continue;
                    loaded.indices.insert(loaded.indices.end(), { a, b, c });
                }
            }
        }

        if (!file.eof() && file.fail())
        {
            error = "Error while reading OBJ file.";
            return false;
        }
        if (loaded.vertices.empty() || loaded.indices.empty())
        {
            error = "OBJ contains no renderable triangle faces.";
            return false;
        }

        std::vector<float> generatedNormals(loaded.vertices.size(), 0.0f);
        for (size_t i = 0; i + 2 < loaded.indices.size(); i += 3)
        {
            if (cancelRequested && cancelRequested->load(std::memory_order_acquire))
            {
                error = "OBJ load canceled.";
                return false;
            }
            const uint32_t a = loaded.indices[i], b = loaded.indices[i + 1], c = loaded.indices[i + 2];
            const size_t ao = static_cast<size_t>(a) * 11;
            const size_t bo = static_cast<size_t>(b) * 11;
            const size_t co = static_cast<size_t>(c) * 11;
            const float abx = loaded.vertices[bo] - loaded.vertices[ao];
            const float aby = loaded.vertices[bo + 1] - loaded.vertices[ao + 1];
            const float abz = loaded.vertices[bo + 2] - loaded.vertices[ao + 2];
            const float acx = loaded.vertices[co] - loaded.vertices[ao];
            const float acy = loaded.vertices[co + 1] - loaded.vertices[ao + 1];
            const float acz = loaded.vertices[co + 2] - loaded.vertices[ao + 2];
            const float nx = aby * acz - abz * acy;
            const float ny = abz * acx - abx * acz;
            const float nz = abx * acy - aby * acx;
            if (nx * nx + ny * ny + nz * nz <= 1.0e-20f) continue;
            for (uint32_t index : { a, b, c })
            {
                if (!needsGeneratedNormal[index]) continue;
                const size_t offset = static_cast<size_t>(index) * 11 + 3;
                generatedNormals[offset] += nx;
                generatedNormals[offset + 1] += ny;
                generatedNormals[offset + 2] += nz;
            }
        }
        for (size_t i = 0; i < needsGeneratedNormal.size(); ++i)
        {
            const size_t offset = i * 11 + 3;
            float x = needsGeneratedNormal[i] ? generatedNormals[offset] : loaded.vertices[offset];
            float y = needsGeneratedNormal[i] ? generatedNormals[offset + 1] : loaded.vertices[offset + 1];
            float z = needsGeneratedNormal[i] ? generatedNormals[offset + 2] : loaded.vertices[offset + 2];
            const float length = std::sqrt(x * x + y * y + z * z);
            if (length > 1.0e-12f && std::isfinite(length))
            {
                loaded.vertices[offset] = x / length;
                loaded.vertices[offset + 1] = y / length;
                loaded.vertices[offset + 2] = z / length;
            }
            else
            {
                loaded.vertices[offset] = 0.0f;
                loaded.vertices[offset + 1] = 1.0f;
                loaded.vertices[offset + 2] = 0.0f;
            }
        }

        loaded.meshName = path;
        out = std::move(loaded);
        error.clear();
        return true;
    }
}
