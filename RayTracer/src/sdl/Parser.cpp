#include "Parser.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>

#include "../geometry/Csg.h"
#include "../geometry/Mesh.h"
#include "../geometry/Primitive.h"
#include "../scene/Scene.h"

namespace rt {

namespace {

namespace fs = std::filesystem;

std::string toUpper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string toLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

// One item inside ( ... ): `key=value`, a bare WORD, or a bare number.
struct Entry {
    enum class Kind { KeyValue, Word, Number } kind;
    std::string key;
    std::string value;
    int line = 0;
};

// Scene objects are first collected as a tree and only turned into shapes
// once the whole block is read, because a BOOL's own transform may appear
// after its children and has to be applied to all of them.
struct Node {
    enum class Type { Primitive, Mesh, Bool } type = Type::Primitive;
    Primitive::Kind primitive = Primitive::Kind::Sphere;
    Csg::Op op = Csg::Op::Union;
    Vec3 dims{1, 1, 1};
    Vec3 rotation{0, 0, 0};
    Vec3 position{0, 0, 0};
    std::shared_ptr<const Material> material;
    std::string meshFile;
    bool smooth = false;
    std::vector<std::unique_ptr<Node>> children;
    int line = 0, col = 0;
};

class Parser {
public:
    Parser(const std::string& text, std::string source, std::string baseDir, Scene& scene)
        : s_(text), source_(std::move(source)), baseDir_(std::move(baseDir)), scene_(scene) {
        defaultMaterial_ = std::make_shared<const Material>(Material::wall());
    }

    ParseOutput run() {
        skipSpace();
        const int l = line_, c = col_;
        if (eof()) fail("empty scene file", l, c);
        if (toUpper(ident()) != "OBJECTS") fail("a scene must start with OBJECTS[", l, c);
        skipSpace();
        expect('[', "after OBJECTS");
        for (;;) {
            skipSpace();
            if (eof()) {  // the 2017 parser did not require the closing bracket
                warn("OBJECTS[ is not closed with ']'", line_);
                break;
            }
            if (accept(']')) break;
            item();
        }
        skipSpace();
        if (!eof()) warn("text after the closing ']' is ignored", line_);
        if (!cameraSeen_) warn("no CAMERA block; using a camera at the origin looking along +z", 1);
        if (scene_.lights.empty()) warn("no LIGHT block; only ambient and emissive light will be visible", 1);
        scene_.build();
        return std::move(out_);
    }

private:
    // ----------------------------------------------------------------- cursor
    [[noreturn]] void fail(const std::string& msg, int line, int col) const {
        throw ParseError(source_ + ":" + std::to_string(line) + ":" + std::to_string(col) + ": error: " + msg);
    }
    [[noreturn]] void fail(const std::string& msg) const { fail(msg, line_, col_); }
    void warn(const std::string& msg, int line) {
        out_.warnings.push_back(source_ + ":" + std::to_string(line) + ": warning: " + msg);
    }

    bool eof() const { return pos_ >= s_.size(); }
    char peek(size_t ahead = 0) const { return pos_ + ahead < s_.size() ? s_[pos_ + ahead] : '\0'; }
    char get() {
        const char c = s_[pos_++];
        if (c == '\n') { ++line_; col_ = 1; }
        else { ++col_; }
        return c;
    }
    void skipSpace() {
        while (!eof()) {
            const char c = peek();
            if (std::isspace(static_cast<unsigned char>(c))) {
                get();
            } else if (c == '#' || (c == '/' && peek(1) == '/')) {
                while (!eof() && peek() != '\n') get();
            } else if (c == '/' && peek(1) == '*') {
                const int l = line_, cc = col_;
                get(); get();
                while (!eof() && !(peek() == '*' && peek(1) == '/')) get();
                if (eof()) fail("unterminated /* comment", l, cc);
                get(); get();
            } else {
                break;
            }
        }
    }
    bool accept(char c) {
        if (peek() != c || eof()) return false;
        get();
        return true;
    }
    void expect(char c, const char* where) {
        if (!accept(c)) {
            const std::string got = eof() ? "end of file" : std::string("'") + peek() + "'";
            fail(std::string("expected '") + c + "' " + where + ", found " + got);
        }
    }
    std::string ident() {
        const char c = peek();
        if (!(std::isalpha(static_cast<unsigned char>(c)) || c == '_')) {
            fail(eof() ? "unexpected end of file" : std::string("unexpected '") + c + "'");
        }
        std::string out;
        while (!eof() && (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_')) out += get();
        return out;
    }
    // The value after '=': runs to ';', ')', '}', a newline or a comment.
    std::string rawValue() {
        while (!eof() && (peek() == ' ' || peek() == '\t')) get();
        std::string out;
        while (!eof()) {
            const char c = peek();
            if (c == ';' || c == ')' || c == '}' || c == '\n' || c == '#' || (c == '/' && peek(1) == '/')) break;
            out += get();
        }
        accept(';');
        return trim(out);
    }
    std::vector<Entry> section() {
        std::vector<Entry> list;
        for (;;) {
            skipSpace();
            if (eof()) fail("missing ')'");
            const char c = peek();
            if (c == ')') { get(); break; }
            if (c == ';' || c == ',') { get(); continue; }
            const int l = line_;
            if (std::isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '+' || c == '.') {
                std::string num;
                while (!eof() && (std::isdigit(static_cast<unsigned char>(peek())) || std::strchr("+-.eE", peek()))) num += get();
                list.push_back({Entry::Kind::Number, "", num, l});
                continue;
            }
            const std::string word = ident();
            while (!eof() && (peek() == ' ' || peek() == '\t')) get();
            if (accept('=')) list.push_back({Entry::Kind::KeyValue, word, rawValue(), l});
            else list.push_back({Entry::Kind::Word, word, "", l});
        }
        return list;
    }

    // ------------------------------------------------------------ values
    double number(const std::string& text, int line) const {
        const std::string t = trim(text);
        if (t.empty()) return 0;  // the 2017 parser read "a=;" as 0
        char* end = nullptr;
        const double v = std::strtod(t.c_str(), &end);
        if (end != t.c_str() + t.size()) fail("'" + t + "' is not a number", line, 1);
        return v;
    }
    Vec3 triple(const std::string& text, int line) const {
        std::string t = text;
        for (char& c : t) if (c == ',') c = ' ';
        std::istringstream ss(t);
        std::vector<double> vals;
        std::string tok;
        while (ss >> tok) vals.push_back(number(tok, line));
        if (vals.size() == 1) return Vec3{vals[0]};
        if (vals.size() == 3) return Vec3{vals[0], vals[1], vals[2]};
        fail("expected one or three numbers, got '" + text + "'", line, 1);
    }
    bool boolean(const std::string& text, int line) const {
        const std::string t = toLower(trim(text));
        if (t == "1" || t == "true" || t == "yes" || t == "on") return true;
        if (t == "0" || t == "false" || t == "no" || t == "off") return false;
        fail("expected true/false, got '" + text + "'", line, 1);
    }
    // Reads ( x=..; y=..; z=..; ) or ( 1 2 3 ). `names` is "xyz", "abc" or "rgb".
    Vec3 vec(const std::vector<Entry>& entries, const char* names, Vec3 value, const char* section) {
        int positional = 0;
        for (const Entry& e : entries) {
            if (e.kind == Entry::Kind::Number) {
                if (positional < 3) value[positional++] = number(e.value, e.line);
                else warn(std::string("too many numbers in ") + section + "(...)", e.line);
                continue;
            }
            if (e.kind == Entry::Kind::Word) {
                warn("ignoring '" + e.key + "' in " + section + "(...)", e.line);
                continue;
            }
            const std::string k = toLower(e.key);
            int axis = -1;
            if (k.size() == 1) {
                for (int i = 0; i < 3; ++i)
                    if (k[0] == names[i] || k[0] == "xyz"[i] || k[0] == "abc"[i]) axis = i;
            }
            if (axis < 0) warn("unknown key '" + e.key + "' in " + section + "(...) ignored", e.line);
            else value[axis] = number(e.value, e.line);
        }
        return value;
    }

    // ------------------------------------------------------------ resources
    std::string resolve(const std::string& name, const char* subdir) const {
        const fs::path direct = fs::path(baseDir_) / name;
        if (fs::exists(direct)) return direct.string();
        for (const fs::path& candidate : {fs::path(baseDir_) / subdir / name, fs::path(baseDir_) / ".." / subdir / name}) {
            if (fs::exists(candidate)) return candidate.lexically_normal().string();
        }
        return direct.string();
    }
    std::shared_ptr<const Texture> texture(const std::string& name, int line, bool quiet) {
        const std::string path = resolve(name, "textures");
        auto it = textures_.find(path);
        if (it != textures_.end()) return it->second;
        std::string err;
        std::shared_ptr<const Texture> tex = Texture::load(path, err);
        if (!tex && !quiet) warn(err, line);
        textures_[path] = tex;
        return tex;
    }

    // ------------------------------------------------------------ materials
    std::shared_ptr<const Material> material(const std::vector<Entry>& entries) {
        // MATERIAL(name) on its own shares the named material.
        if (entries.size() == 1 && entries[0].kind == Entry::Kind::Word) {
            auto it = materials_.find(toUpper(entries[0].key));
            if (it != materials_.end()) return it->second;
        }
        Material m;
        for (const Entry& e : entries) {
            if (e.kind == Entry::Kind::Number) {
                warn("stray number '" + e.value + "' in MATERIAL(...)", e.line);
            } else if (e.kind == Entry::Kind::Word) {
                const std::string w = toUpper(e.key);
                if (w == "GLASS") m = Material::glass();
                else if (w == "WALL") m = Material::wall();
                else if (w == "MIRROR") m = Material::mirror();
                else if (w == "CHECKER" || w == "CHECKERS" || w == "CHECKERED") m.checker = true;
                else if (materials_.count(w)) m = *materials_[w];
                else fail("unknown material '" + e.key + "' (define it first with MATERIAL " + e.key + "(...))", e.line, 1);
            } else {
                materialKey(m, e);
            }
        }
        return std::make_shared<const Material>(m);
    }

    void materialKey(Material& m, const Entry& e) {
        const std::string k = toLower(e.key);
        const std::string& v = e.value;
        const int l = e.line;
        auto component = [&](const char* prefix, Color& c) {
            const size_t n = std::strlen(prefix);
            if (k.size() == n + 1 && k.compare(0, n, prefix) == 0) {
                const int idx = k[n] == 'r' ? 0 : k[n] == 'g' ? 1 : k[n] == 'b' ? 2 : -1;
                if (idx >= 0) { c[idx] = number(v, l); return true; }
            }
            return false;
        };
        if (k == "texture") {
            const bool checkered = toLower(v).find("checker") != std::string::npos;
            if (checkered) m.checker = true;
            m.texture = texture(v, l, checkered);
        } else if (k == "texturetype") {
            m.textureIsEmissive = toLower(trim(v)) == "emissive";
        } else if (k == "reflectivity") { m.reflectivity = number(v, l);
        } else if (k == "transparency") { m.transparency = number(v, l);
        } else if (k == "ior" || k == "refindex" || k == "refractiveindex") { m.ior = number(v, l);
        } else if (k == "specularexponent" || k == "shininess") { m.specularExponent = number(v, l);
        } else if (k == "specularfraction" || k == "c") { /* accepted for compatibility; unused in 2017 as well */
        } else if (k == "fresnel") { m.fresnel = boolean(v, l);
        } else if (k == "tint") { m.tint = triple(v, l);
        } else if (k == "reflecttint" || k == "reflectiontint") { m.reflectTint = triple(v, l);
        } else if (k == "ambient") { m.ambient = triple(v, l);
        } else if (k == "diffuse") { m.diffuse = triple(v, l);
        } else if (k == "specular") { m.specular = triple(v, l);
        } else if (k == "emissive") { m.emissive = triple(v, l);
        } else if (k == "mapping") {
            const std::string mode = toLower(trim(v));
            if (mode == "planar") m.mapping = TextureMapping::Planar;
            else if (mode == "box") m.mapping = TextureMapping::Box;
            else if (mode == "spherical") m.mapping = TextureMapping::Spherical;
            else if (mode == "cylindrical") m.mapping = TextureMapping::Cylindrical;
            else fail("mapping must be planar, box, spherical or cylindrical", l, 1);
        } else if (k == "texturescale") { m.textureScale = number(v, l);
        } else if (k == "checker") { m.checker = boolean(v, l);
        } else if (k == "checkerscale") { m.checkerScale = number(v, l);
        } else if (k == "checkerfactor") { m.checkerFactor = number(v, l);
        } else if (k == "bump") { m.bump = number(v, l);
        } else if (k == "bumpscale") { m.bumpScale = number(v, l);
        } else if (component("ambient", m.ambient) || component("diffuse", m.diffuse) ||
                   component("specular", m.specular) || component("emissive", m.emissive)) {
        } else {
            warn("unknown material key '" + e.key + "' ignored", l);
        }
    }

    // ------------------------------------------------------------ blocks
    void item() {
        const int l = line_, c = col_;
        const std::string kw = toUpper(ident());
        skipSpace();
        if (kw == "CAMERA") { expect('{', "after CAMERA"); camera(); return; }
        if (kw == "LIGHT") { expect('{', "after LIGHT"); light(); return; }
        if (kw == "SCENE" || kw == "SETTINGS") { expect('{', "after SCENE"); settings(); return; }
        if (kw == "MATERIAL") {
            const std::string name = ident();
            skipSpace();
            expect('(', "after the material name");
            const std::vector<Entry> entries = section();
            const std::string key = toUpper(name);
            if (key == "GLASS" || key == "WALL" || key == "MIRROR") fail("'" + name + "' is a built-in material", l, c);
            materials_[key] = material(entries);
            return;
        }
        std::unique_ptr<Node> node = shape(kw, l, c);
        if (std::unique_ptr<Shape> s = build(*node, Transform())) scene_.add(std::move(s));
    }

    template <class Fn>
    void body(const char* what, Fn&& onMember) {
        for (;;) {
            skipSpace();
            if (eof()) fail(std::string("missing '}' that closes ") + what);
            if (accept('}')) return;
            const int l = line_;
            const std::string name = ident();
            skipSpace();
            if (accept('(')) onMember(toUpper(name), section(), std::string(), l, true);
            else if (accept('=')) onMember(toLower(name), std::vector<Entry>{}, rawValue(), l, false);
            else fail("expected '(' or '=' after '" + name + "'");
        }
    }

    void camera() {
        cameraSeen_ = true;
        Camera& cam = scene_.camera;
        body("CAMERA", [&](const std::string& name, const std::vector<Entry>& e, const std::string& v, int l, bool isSection) {
            if (isSection) {
                if (name == "POSITION") cam.position = vec(e, "xyz", cam.position, "POSITION");
                else if (name == "LOOKAT") cam.lookAt = vec(e, "xyz", cam.lookAt, "LOOKAT");
                else if (name == "UP") cam.up = vec(e, "xyz", cam.up, "UP");
                else warn("unknown CAMERA section " + name + "(...) ignored", l);
            } else if (name == "fov") { cam.fovDegrees = number(v, l);
            } else if (name == "aperture") { cam.aperture = number(v, l);
            } else if (name == "focus" || name == "focusdistance") { cam.focusDistance = number(v, l);
            } else { warn("unknown CAMERA key '" + name + "' ignored", l); }
        });
    }

    void light() {
        Light light;
        double intensity = 1;
        body("LIGHT", [&](const std::string& name, const std::vector<Entry>& e, const std::string& v, int l, bool isSection) {
            if (isSection) {
                if (name == "POSITION") light.position = vec(e, "xyz", light.position, "POSITION");
                else if (name == "COLOR" || name == "COLOUR") light.color = vec(e, "rgb", Color{1, 1, 1}, "COLOR");
                else warn("unknown LIGHT section " + name + "(...) ignored", l);
            } else if (name == "radius") { light.radius = number(v, l);
            } else if (name == "intensity") { intensity = number(v, l);
            } else if (name == "color" || name == "colour") { light.color = triple(v, l);
            } else { warn("unknown LIGHT key '" + name + "' ignored", l); }
        });
        light.color *= intensity;
        scene_.lights.push_back(light);
    }

    void settings() {
        body("SCENE", [&](const std::string& name, const std::vector<Entry>& e, const std::string& v, int l, bool isSection) {
            if (isSection) {
                if (name == "AMBIENT") scene_.ambient = vec(e, "rgb", scene_.ambient, "AMBIENT");
                else if (name == "BACKGROUND") scene_.background = vec(e, "rgb", scene_.background, "BACKGROUND");
                else if (name == "HORIZON") {
                    scene_.horizon = vec(e, "rgb", scene_.horizon, "HORIZON");
                    scene_.hasHorizon = true;
                } else warn("unknown SCENE section " + name + "(...) ignored", l);
            } else if (name == "ior") { scene_.ior = number(v, l);
            } else { warn("unknown SCENE key '" + name + "' ignored", l); }
        });
    }

    std::unique_ptr<Node> shape(const std::string& kw, int l, int c) {
        auto node = std::make_unique<Node>();
        node->line = l;
        node->col = c;
        if (kw == "BOOL") {
            expect('<', "after BOOL");
            boolBody(*node);
            return node;
        }
        if (kw == "BAR" || kw == "BOX" || kw == "CUBE") node->primitive = Primitive::Kind::Box;
        else if (kw == "SPHERE") node->primitive = Primitive::Kind::Sphere;
        else if (kw == "CYLINDER") node->primitive = Primitive::Kind::Cylinder;
        else if (kw == "CONE") node->primitive = Primitive::Kind::Cone;
        else if (kw == "PLANE") node->primitive = Primitive::Kind::Plane;
        else if (kw == "MESH") node->type = Node::Type::Mesh;
        else fail("unknown block '" + kw + "'", l, c);
        expect('{', ("after " + kw).c_str());
        body(kw.c_str(), [&](const std::string& name, const std::vector<Entry>& e, const std::string& v, int ln, bool isSection) {
            if (isSection) transformOrMaterial(*node, name, e, ln);
            else if (name == "file" && node->type == Node::Type::Mesh) node->meshFile = v;
            else if (name == "smooth" && node->type == Node::Type::Mesh) node->smooth = boolean(v, ln);
            else if (name == "material") node->material = material({Entry{Entry::Kind::Word, v, "", ln}});
            else warn("unknown " + kw + " key '" + name + "' ignored", ln);
        });
        if (node->type == Node::Type::Mesh && node->meshFile.empty()) fail("MESH needs file=<name>.obj or file=<name>.ply", l, c);
        return node;
    }

    void boolBody(Node& node) {
        node.type = Node::Type::Bool;
        skipSpace();
        const int l = line_, c = col_;
        const std::string op = toUpper(ident());
        if (op == "ADD" || op == "UNION") node.op = Csg::Op::Union;
        else if (op == "SUBSTRACT" || op == "SUBTRACT" || op == "DIFFERENCE") node.op = Csg::Op::Difference;
        else if (op == "MULTIPLY" || op == "INTERSECT" || op == "INTERSECTION") node.op = Csg::Op::Intersection;
        else fail("unknown BOOL operation '" + op + "' (use ADD, SUBSTRACT or MULTIPLY)", l, c);
        skipSpace();
        if (!accept(':')) accept(';');
        for (;;) {
            skipSpace();
            if (accept('>')) break;
            if (eof() || peek() == ']') {  // tolerated by the 2017 parser as well
                warn("BOOL< is not closed with '>'", node.line);
                break;
            }
            const int il = line_, ic = col_;
            const std::string name = ident();
            skipSpace();
            if (peek() == '{' || peek() == '<') {
                std::unique_ptr<Node> child = shape(toUpper(name), il, ic);
                if (child->type == Node::Type::Mesh) fail("MESH cannot be used inside BOOL (a mesh is not a closed solid)", il, ic);
                node.children.push_back(std::move(child));
            } else if (accept('(')) {
                transformOrMaterial(node, toUpper(name), section(), il);
            } else if (accept('=')) {
                const std::string v = rawValue();
                if (toLower(name) == "material") node.material = material({Entry{Entry::Kind::Word, v, "", il}});
                else warn("unknown BOOL key '" + name + "' ignored", il);
            } else {
                fail("expected an object, '(' or '=' after '" + name + "'", il, ic);
            }
        }
        if (node.children.empty()) fail("BOOL< ... > needs at least two objects", node.line, node.col);
        if (node.children.size() == 1) warn("BOOL< ... > with a single object", node.line);
    }

    void transformOrMaterial(Node& node, const std::string& name, const std::vector<Entry>& e, int l) {
        if (name == "DIMENSIONS" || name == "SCALE") node.dims = vec(e, "abc", Vec3{1, 1, 1}, "DIMENSIONS");
        else if (name == "ROTATION") node.rotation = vec(e, "abc", Vec3{0, 0, 0}, "ROTATION");
        else if (name == "POSITION") node.position = vec(e, "xyz", Vec3{0, 0, 0}, "POSITION");
        else if (name == "MATERIAL") node.material = material(e);
        else warn("unknown section " + name + "(...) ignored", l);
    }

    // ------------------------------------------------------------ building
    std::unique_ptr<Shape> build(const Node& node, const Transform& parent) {
        const Transform xf = parent * Transform::fromSRT(node.dims, node.rotation, node.position);
        if (!xf.isInvertible()) {
            warn("object has a zero DIMENSIONS value and is skipped", node.line);
            return nullptr;
        }
        switch (node.type) {
            case Node::Type::Primitive:
                return std::make_unique<Primitive>(node.primitive, xf, node.material ? node.material : defaultMaterial_);
            case Node::Type::Mesh: {
                // Every MESH of the same file shares one copy of the triangles and their BVH.
                const std::string path = resolve(node.meshFile, "meshes");
                std::shared_ptr<const MeshData>& data = meshes_[path + (node.smooth ? "|smooth" : "")];
                if (!data) {
                    std::string err;
                    data = MeshData::load(path, node.smooth, err);
                    if (!data) fail(err, node.line, node.col);
                }
                return std::make_unique<Mesh>(data, xf, node.material ? node.material : defaultMaterial_);
            }
            case Node::Type::Bool: {
                std::vector<std::unique_ptr<Shape>> kids;
                for (const auto& child : node.children)
                    if (auto s = build(*child, xf)) kids.push_back(std::move(s));
                if (kids.empty()) return nullptr;
                if (node.op == Csg::Op::Difference) {
                    std::unique_ptr<Shape> first = std::move(kids.front());
                    if (kids.size() == 1) return first;
                    std::vector<std::unique_ptr<Shape>> rest(std::make_move_iterator(kids.begin() + 1),
                                                             std::make_move_iterator(kids.end()));
                    return std::make_unique<Csg>(Csg::Op::Difference, std::move(first),
                                                 balanced(Csg::Op::Union, rest, 0, rest.size(), nullptr), node.material);
                }
                return balanced(node.op, kids, 0, kids.size(), node.material);
            }
        }
        return nullptr;
    }

    // Builds a balanced tree so n-ary unions stay shallow.
    std::unique_ptr<Shape> balanced(Csg::Op op, std::vector<std::unique_ptr<Shape>>& items, size_t b, size_t e,
                                    const std::shared_ptr<const Material>& mat) {
        if (e - b == 1) return std::move(items[b]);
        const size_t mid = b + (e - b) / 2;
        auto left = balanced(op, items, b, mid, mat);
        auto right = balanced(op, items, mid, e, mat);
        return std::make_unique<Csg>(op, std::move(left), std::move(right), mat);
    }

    const std::string& s_;
    size_t pos_ = 0;
    int line_ = 1, col_ = 1;
    std::string source_;
    std::string baseDir_;
    Scene& scene_;
    ParseOutput out_;
    bool cameraSeen_ = false;
    std::shared_ptr<const Material> defaultMaterial_;
    std::map<std::string, std::shared_ptr<const Material>> materials_;
    std::map<std::string, std::shared_ptr<const Texture>> textures_;
    std::map<std::string, std::shared_ptr<const MeshData>> meshes_;
};

}  // namespace

ParseOutput parseSceneString(const std::string& text, const std::string& baseDir, Scene& scene,
                             const std::string& sourceName) {
    Parser parser(text, sourceName, baseDir, scene);
    return parser.run();
}

ParseOutput parseSceneFile(const std::string& path, Scene& scene) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw ParseError(path + ": error: cannot open scene file");
    std::ostringstream ss;
    ss << in.rdbuf();
    const fs::path p(path);
    return parseSceneString(ss.str(), p.has_parent_path() ? p.parent_path().string() : std::string("."), scene,
                            path);
}

}  // namespace rt
