#include "Mesh.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace rt {

// ------------------------------------------------------------------ MeshData
void MeshData::finish(bool smooth) {
    if (smooth) {
        // Area-weighted vertex normals for the corners that have none.
        std::vector<Vec3> acc(positions.size());
        for (const Triangle& t : triangles) {
            const Vec3 fn = cross(positions[t.v[1]] - positions[t.v[0]], positions[t.v[2]] - positions[t.v[0]]);
            for (uint32_t v : t.v) acc[v] += fn;
        }
        const int32_t base = static_cast<int32_t>(normals.size());
        for (const Vec3& a : acc) normals.push_back(normalize(a));  // zero for unused vertices
        for (Triangle& t : triangles)
            for (int k = 0; k < 3; ++k)
                if (t.n[k] < 0) t.n[k] = base + static_cast<int32_t>(t.v[k]);
    }
    std::vector<AABB> boxes(triangles.size());
    bounds = AABB();
    for (size_t i = 0; i < triangles.size(); ++i) {
        for (uint32_t v : triangles[i].v) boxes[i].expand(positions[v]);
        bounds.expand(boxes[i]);
    }
    bvh.build(boxes);
}

namespace {

void addPolygon(MeshData& m, const std::vector<std::pair<long, long>>& corners) {
    for (size_t i = 1; i + 1 < corners.size(); ++i) {
        MeshData::Triangle t{};
        const size_t idx[3] = {0, i, i + 1};
        for (int k = 0; k < 3; ++k) {
            t.v[k] = static_cast<uint32_t>(corners[idx[k]].first);
            t.n[k] = static_cast<int32_t>(corners[idx[k]].second);
        }
        m.triangles.push_back(t);
    }
}

bool loadObj(std::istream& in, const std::string& path, MeshData& m, std::string& error) {
    std::string line;
    int lineNo = 0;
    auto resolve = [](long idx, size_t size) -> long { return idx < 0 ? static_cast<long>(size) + idx : idx - 1; };
    std::vector<std::pair<long, long>> corners;  // (position, normal)
    try {
        while (std::getline(in, line)) {
            ++lineNo;
            std::istringstream ss(line);
            std::string tag;
            ss >> tag;
            if (tag == "v") {
                Vec3 p;
                ss >> p.x >> p.y >> p.z;
                m.positions.push_back(p);
            } else if (tag == "vn") {
                Vec3 n;
                ss >> n.x >> n.y >> n.z;
                m.normals.push_back(normalize(n));
            } else if (tag == "f") {
                corners.clear();
                std::string token;
                while (ss >> token) {
                    long v = 0, n = 0;
                    const size_t s1 = token.find('/');
                    v = std::stol(token.substr(0, s1));
                    if (s1 != std::string::npos) {
                        const size_t s2 = token.find('/', s1 + 1);
                        if (s2 != std::string::npos && s2 + 1 < token.size()) n = std::stol(token.substr(s2 + 1));
                    }
                    const long vi = resolve(v, m.positions.size());
                    const long ni = n != 0 ? resolve(n, m.normals.size()) : -1;
                    if (vi < 0 || vi >= static_cast<long>(m.positions.size()) ||
                        ni >= static_cast<long>(m.normals.size())) {
                        error = path + ":" + std::to_string(lineNo) + ": face index out of range";
                        return false;
                    }
                    corners.emplace_back(vi, ni);
                }
                addPolygon(m, corners);
            }
        }
    } catch (const std::exception&) {
        error = path + ":" + std::to_string(lineNo) + ": malformed line";
        return false;
    }
    return true;
}

// --- PLY (the format of the Stanford scans: bunny, dragon, Buddha, ...)
enum class PlyType { Int8, UInt8, Int16, UInt16, Int32, UInt32, Float32, Float64, Invalid };

PlyType plyType(const std::string& name) {
    if (name == "char" || name == "int8") return PlyType::Int8;
    if (name == "uchar" || name == "uint8") return PlyType::UInt8;
    if (name == "short" || name == "int16") return PlyType::Int16;
    if (name == "ushort" || name == "uint16") return PlyType::UInt16;
    if (name == "int" || name == "int32") return PlyType::Int32;
    if (name == "uint" || name == "uint32") return PlyType::UInt32;
    if (name == "float" || name == "float32") return PlyType::Float32;
    if (name == "double" || name == "float64") return PlyType::Float64;
    return PlyType::Invalid;
}

struct PlyProperty {
    std::string name;
    PlyType type = PlyType::Invalid;
    bool isList = false;
    PlyType countType = PlyType::Invalid;
};

struct PlyElement {
    std::string name;
    size_t count = 0;
    std::vector<PlyProperty> properties;
};

class PlyData {
public:
    PlyData(const std::string& data, size_t pos, bool ascii, bool bigEndian)
        : data_(data), pos_(pos), ascii_(ascii), swap_(bigEndian != hostIsBigEndian()) {}

    double read(PlyType type) {
        if (ascii_) {
            while (pos_ < data_.size() && std::isspace(static_cast<unsigned char>(data_[pos_]))) ++pos_;
            if (pos_ >= data_.size()) throw std::runtime_error("unexpected end of data");
            const char* start = data_.c_str() + pos_;
            char* end = nullptr;
            const double v = std::strtod(start, &end);
            if (end == start) throw std::runtime_error("expected a number");
            pos_ += static_cast<size_t>(end - start);
            return v;
        }
        switch (type) {
            case PlyType::Int8: return binary<int8_t>();
            case PlyType::UInt8: return binary<uint8_t>();
            case PlyType::Int16: return binary<int16_t>();
            case PlyType::UInt16: return binary<uint16_t>();
            case PlyType::Int32: return binary<int32_t>();
            case PlyType::UInt32: return binary<uint32_t>();
            case PlyType::Float32: return binary<float>();
            case PlyType::Float64: return binary<double>();
            default: throw std::runtime_error("invalid property type");
        }
    }

private:
    static bool hostIsBigEndian() {
        const uint16_t one = 1;
        unsigned char first;
        std::memcpy(&first, &one, 1);
        return first == 0;
    }
    template <class T>
    double binary() {
        if (pos_ + sizeof(T) > data_.size()) throw std::runtime_error("unexpected end of data");
        unsigned char bytes[sizeof(T)];
        std::memcpy(bytes, data_.data() + pos_, sizeof(T));
        if (swap_) std::reverse(bytes, bytes + sizeof(T));
        T value;
        std::memcpy(&value, bytes, sizeof(T));
        pos_ += sizeof(T);
        return static_cast<double>(value);
    }

    const std::string& data_;
    size_t pos_;
    bool ascii_;
    bool swap_;
};

bool loadPly(std::istream& in, const std::string& path, MeshData& m, std::string& error) {
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto fail = [&](const std::string& msg) {
        error = path + ": " + msg;
        return false;
    };

    // Header: plain text lines up to "end_header".
    size_t pos = 0;
    auto nextLine = [&](std::string& line) {
        if (pos >= data.size()) return false;
        size_t end = data.find('\n', pos);
        if (end == std::string::npos) end = data.size();
        line = data.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        pos = end + 1;
        return true;
    };
    std::string line;
    if (!nextLine(line) || line != "ply") return fail("not a PLY file (it must start with 'ply')");
    bool ascii = false, bigEndian = false, formatSeen = false, ended = false;
    std::vector<PlyElement> elements;
    while (nextLine(line)) {
        std::istringstream ss(line);
        std::string word;
        ss >> word;
        if (word == "format") {
            std::string format;
            ss >> format;
            if (format == "ascii") ascii = true;
            else if (format == "binary_little_endian") bigEndian = false;
            else if (format == "binary_big_endian") bigEndian = true;
            else return fail("unknown PLY format '" + format + "'");
            formatSeen = true;
        } else if (word == "element") {
            PlyElement e;
            ss >> e.name >> e.count;
            if (!ss) return fail("malformed header line '" + line + "'");
            elements.push_back(e);
        } else if (word == "property") {
            if (elements.empty()) return fail("property before any element");
            PlyProperty p;
            std::string type;
            ss >> type;
            if (type == "list") {
                std::string countType, itemType;
                ss >> countType >> itemType >> p.name;
                p.isList = true;
                p.countType = plyType(countType);
                p.type = plyType(itemType);
                if (p.countType == PlyType::Invalid) return fail("unknown PLY type in '" + line + "'");
            } else {
                ss >> p.name;
                p.type = plyType(type);
            }
            if (p.type == PlyType::Invalid || p.name.empty()) return fail("unknown PLY type in '" + line + "'");
            elements.back().properties.push_back(p);
        } else if (word == "end_header") {
            ended = true;
            break;
        }  // comment, obj_info and unknown lines are skipped
    }
    if (!formatSeen || !ended) return fail("incomplete PLY header");

    PlyData body(data, pos, ascii, bigEndian);
    size_t vertexCount = 0;
    std::vector<std::pair<long, long>> corners;
    try {
        for (const PlyElement& e : elements) {
            const bool isVertex = e.name == "vertex";
            const bool isFace = e.name == "face";
            int xyz[3] = {-1, -1, -1}, nxyz[3] = {-1, -1, -1};
            for (size_t i = 0; i < e.properties.size(); ++i) {
                const std::string& n = e.properties[i].name;
                for (int k = 0; k < 3; ++k) {
                    if (n == std::string(1, "xyz"[k])) xyz[k] = static_cast<int>(i);
                    if (n == std::string("n") + "xyz"[k]) nxyz[k] = static_cast<int>(i);
                }
            }
            if (isVertex && (xyz[0] < 0 || xyz[1] < 0 || xyz[2] < 0)) return fail("vertices have no x, y and z");
            const bool hasNormals = isVertex && nxyz[0] >= 0 && nxyz[1] >= 0 && nxyz[2] >= 0;
            if (isVertex) {
                vertexCount = e.count;
                m.positions.reserve(e.count);
                if (hasNormals) m.normals.reserve(e.count);
            }
            if (isFace) m.triangles.reserve(e.count * 2);
            std::vector<double> values(e.properties.size());
            for (size_t item = 0; item < e.count; ++item) {
                for (size_t i = 0; i < e.properties.size(); ++i) {
                    const PlyProperty& p = e.properties[i];
                    if (!p.isList) {
                        values[i] = body.read(p.type);
                        continue;
                    }
                    const double count = body.read(p.countType);
                    if (count < 0 || count > 1e6) return fail("invalid list length");
                    const bool indices = isFace && (p.name == "vertex_indices" || p.name == "vertex_index");
                    if (indices) corners.clear();
                    for (size_t k = 0; k < static_cast<size_t>(count); ++k) {
                        const double v = body.read(p.type);
                        if (!indices) continue;
                        if (v < 0 || v >= static_cast<double>(vertexCount)) return fail("face index out of range");
                        corners.emplace_back(static_cast<long>(v), hasNormals ? static_cast<long>(v) : -1);
                    }
                    if (indices) addPolygon(m, corners);
                }
                if (isVertex) {
                    m.positions.push_back({values[xyz[0]], values[xyz[1]], values[xyz[2]]});
                    if (hasNormals) m.normals.push_back(normalize({values[nxyz[0]], values[nxyz[1]], values[nxyz[2]]}));
                }
            }
        }
    } catch (const std::exception& ex) {
        return fail(ex.what());
    }
    if (!m.normals.empty()) {  // per-vertex normals: every corner uses the normal of its vertex
        for (MeshData::Triangle& t : m.triangles)
            for (int k = 0; k < 3; ++k) t.n[k] = static_cast<int32_t>(t.v[k]);
    }
    return true;
}

std::string lowerExtension(const std::string& path) {
    const size_t dot = path.find_last_of('.');
    std::string ext = dot == std::string::npos ? "" : path.substr(dot + 1);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

}  // namespace

std::shared_ptr<const MeshData> MeshData::load(const std::string& path, bool smooth, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open mesh file '" + path + "'";
        return nullptr;
    }
    auto data = std::make_shared<MeshData>();
    const bool ok = lowerExtension(path) == "ply" ? loadPly(in, path, *data, error) : loadObj(in, path, *data, error);
    if (!ok) return nullptr;
    if (data->triangles.empty()) {
        error = "mesh file '" + path + "' contains no faces";
        return nullptr;
    }
    data->finish(smooth);
    return data;
}

// ---------------------------------------------------------------------- Mesh
Mesh::Mesh(std::shared_ptr<const MeshData> data, const Transform& transform, std::shared_ptr<const Material> material)
    : data_(std::move(data)), xf_(transform), material_(std::move(material)) {
    bounds_ = data_->bounds.transformed(xf_);
}

std::unique_ptr<Mesh> Mesh::load(const std::string& path, const Transform& transform,
                                 std::shared_ptr<const Material> material, bool smooth, std::string& error) {
    auto data = MeshData::load(path, smooth, error);
    if (!data) return nullptr;
    return std::make_unique<Mesh>(std::move(data), transform, std::move(material));
}

bool Mesh::intersect(const Ray& ray, double tmin, double tmax, SurfaceHit& hit) const {
    if (!bounds_.hit(ray, tmin, tmax)) return false;
    const MeshData& m = *data_;
    const Ray local(xf_.pointToLocal(ray.origin), xf_.vectorToLocal(ray.dir));
    uint32_t bestTri = 0;
    double bestU = 0, bestV = 0;
    const bool found = m.bvh.closest(local, tmin, tmax, [&](uint32_t index, double lo, double& hi) {
        // Moller-Trumbore ray/triangle test.
        const MeshData::Triangle& tri = m.triangles[index];
        const Vec3& p0 = m.positions[tri.v[0]];
        const Vec3 e1 = m.positions[tri.v[1]] - p0;
        const Vec3 e2 = m.positions[tri.v[2]] - p0;
        const Vec3 pv = cross(local.dir, e2);
        const double det = dot(e1, pv);
        if (std::fabs(det) < 1e-300) return false;
        const double inv = 1.0 / det;
        const Vec3 tv = local.origin - p0;
        const double u = dot(tv, pv) * inv;
        if (u < 0 || u > 1) return false;
        const Vec3 qv = cross(tv, e1);
        const double v = dot(local.dir, qv) * inv;
        if (v < 0 || u + v > 1) return false;
        const double t = dot(e2, qv) * inv;
        if (t <= lo || t >= hi) return false;
        hi = t;
        bestTri = index;
        bestU = u;
        bestV = v;
        return true;
    });
    if (!found) return false;

    const MeshData::Triangle& tri = m.triangles[bestTri];
    const Vec3& p0 = m.positions[tri.v[0]];
    const Vec3 geometric = normalize(cross(m.positions[tri.v[1]] - p0, m.positions[tri.v[2]] - p0));
    Vec3 n = geometric;
    if (tri.n[0] >= 0 && tri.n[1] >= 0 && tri.n[2] >= 0) {
        const Vec3 s = m.normals[tri.n[0]] * (1 - bestU - bestV) + m.normals[tri.n[1]] * bestU +
                       m.normals[tri.n[2]] * bestV;
        if (dot(s, s) > 1e-24) {
            n = normalize(s);
            if (dot(n, geometric) < 0) n = -n;  // keep the shading normal on the geometric side
        }
    }
    hit.t = tmax;
    hit.local = local.at(tmax);
    hit.localNormal = n;
    hit.normal = xf_.normalToWorld(n);
    hit.material = material_.get();
    return true;
}

}  // namespace rt
