// Meshes as files: STL, OBJ and the model inside a 3MF.

#include "cad/files.h"

#include <cstring>

namespace bro::cad {

std::vector<uint8_t> writeStl(const Skin& s) {
    std::vector<uint8_t> out(84 + s.tri.size() * 50, 0);
    const char title[] = "bro.cad, millimetres";
    std::memcpy(out.data(), title, sizeof title - 1);
    const auto n = static_cast<uint32_t>(s.tri.size());
    std::memcpy(out.data() + 80, &n, 4);
    uint8_t* at = out.data() + 84;
    for (const auto& t : s.tri) {
        const V3 m = norm(cross(s.p[t[1]] - s.p[t[0]], s.p[t[2]] - s.p[t[0]]));
        float f[12];
        size_t k = 0;
        for (const V3& v : {m, s.p[t[0]], s.p[t[1]], s.p[t[2]]}) f[k++] = static_cast<float>(v.x), f[k++] = static_cast<float>(v.y), f[k++] = static_cast<float>(v.z);
        std::memcpy(at, f, sizeof f);
        at += 50;
    }
    return out;
}

namespace {

std::string shortOf(double v) { return numberOf(static_cast<double>(static_cast<int64_t>(std::llround(v * 1e6))) / 1e6); }

std::string plain(const std::string& name) {
    std::string r;
    for (const char c : name.empty() ? std::string("part") : name) r += static_cast<unsigned char>(c) <= ' ' ? '_' : c;
    return r;
}

std::string escaped(const std::string& s) {
    std::string r;
    for (const char c : s) {
        if (c == '&') r += "&amp;";
        else if (c == '<') r += "&lt;";
        else if (c == '>') r += "&gt;";
        else if (c == '"') r += "&quot;";
        else if (static_cast<unsigned char>(c) >= ' ') r += c;
    }
    return r;
}

}  // namespace

std::string writeObj(const std::vector<Named>& parts) {
    std::string s = "# bro.cad, millimetres\n";
    size_t base = 1;
    for (const Named& p : parts) {
        s += "o " + plain(p.name) + "\n";
        for (const V3& v : p.skin->p) s += "v " + shortOf(v.x) + " " + shortOf(v.y) + " " + shortOf(v.z) + "\n";
        for (const auto& t : p.skin->tri) s += "f " + std::to_string(base + t[0]) + " " + std::to_string(base + t[1]) + " " + std::to_string(base + t[2]) + "\n";
        base += p.skin->p.size();
    }
    return s;
}

std::string write3mfModel(const std::vector<Named>& parts) {
    std::string s =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<model unit=\"millimeter\" xml:lang=\"en-US\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\">\n"
        "<metadata name=\"Application\">bro.cad</metadata>\n<resources>\n";
    bool colored = false;
    for (const Named& p : parts) colored = colored || p.colored;
    if (colored) {
        s += "<basematerials id=\"1\">\n";
        for (const Named& p : parts) {
            static const char* hex = "0123456789ABCDEF";
            std::string c = "#";
            for (int i = 20; i >= 0; i -= 4) c += hex[((p.colored ? p.color : 0xB0B0B0u) >> i) & 15];
            s += "<base name=\"" + escaped(p.name.empty() ? "part" : p.name) + "\" displaycolor=\"" + c + "\"/>\n";
        }
        s += "</basematerials>\n";
    }
    for (size_t i = 0; i < parts.size(); ++i) {
        const Named& p = parts[i];
        s += "<object id=\"" + std::to_string(i + 2) + "\" type=\"model\" name=\"" + escaped(p.name.empty() ? "part" : p.name) + "\"";
        if (colored) s += " pid=\"1\" pindex=\"" + std::to_string(i) + "\"";
        s += "><mesh><vertices>\n";
        for (const V3& v : p.skin->p) s += "<vertex x=\"" + shortOf(v.x) + "\" y=\"" + shortOf(v.y) + "\" z=\"" + shortOf(v.z) + "\"/>\n";
        s += "</vertices><triangles>\n";
        for (const auto& t : p.skin->tri) s += "<triangle v1=\"" + std::to_string(t[0]) + "\" v2=\"" + std::to_string(t[1]) + "\" v3=\"" + std::to_string(t[2]) + "\"/>\n";
        s += "</triangles></mesh></object>\n";
    }
    s += "</resources>\n<build>\n";
    for (size_t i = 0; i < parts.size(); ++i) s += "<item objectid=\"" + std::to_string(i + 2) + "\"/>\n";
    return s + "</build>\n</model>\n";
}

}  // namespace bro::cad
