#include "geo/crs.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace bro::geo {

namespace {

using K = Crs::Kind;

constexpr double kWgsF = 1 / 298.257223563, kGrsF = 1 / 298.257222101;
constexpr double kAiryA = 6377563.396, kAiryF = 1 / 299.3249646;
constexpr std::array<double, 7> kOsgb{446.448, -125.157, 542.06, 0.1502, 0.247, 0.8421, -20.4894};
constexpr double kUsFoot = 1200.0 / 3937.0;

struct Row {
    int epsg;
    const char* name;
    K kind;
    double lon0, lat0, lat1, lat2, k0, fe, fn;
    char datum;  // w: WGS84, g: GRS80 systems that are WGS84 to a metre or two, o: OSGB36
};
constexpr Row kRows[] = {
    {4326, "WGS 84", K::LonLat, 0, 0, 0, 0, 1, 0, 0, 'w'},
    {4269, "NAD83", K::LonLat, 0, 0, 0, 0, 1, 0, 0, 'g'},
    {4258, "ETRS89", K::LonLat, 0, 0, 0, 0, 1, 0, 0, 'g'},
    {4277, "OSGB36", K::LonLat, 0, 0, 0, 0, 1, 0, 0, 'o'},
    {3857, "WGS 84 / Pseudo-Mercator", K::WebMercator, 0, 0, 0, 0, 1, 0, 0, 'w'},
    {3395, "WGS 84 / World Mercator", K::Mercator, 0, 0, 0, 0, 1, 0, 0, 'w'},
    {27700, "OSGB36 / British National Grid", K::TransverseMercator, -2, 49, 0, 0, 0.9996012717, 400000, -100000, 'o'},
    {2193, "NZGD2000 / New Zealand Transverse Mercator 2000", K::TransverseMercator, 173, 0, 0, 0, 0.9996, 1600000, 10000000, 'g'},
    {2180, "ETRF2000-PL / CS92", K::TransverseMercator, 19, 0, 0, 0, 0.9993, 500000, -5300000, 'g'},
    {3006, "SWEREF99 TM", K::TransverseMercator, 15, 0, 0, 0, 0.9996, 500000, 0, 'g'},
    {2157, "IRENET95 / Irish Transverse Mercator", K::TransverseMercator, -8, 53.5, 0, 0, 0.99982, 600000, 750000, 'g'},
    {3035, "ETRS89-extended / LAEA Europe", K::LambertAzimuthal, 10, 52, 0, 0, 1, 4321000, 3210000, 'g'},
    {3034, "ETRS89-extended / LCC Europe", K::LambertConic, 10, 52, 35, 65, 1, 4000000, 2800000, 'g'},
    {2154, "RGF93 / Lambert-93", K::LambertConic, 3, 46.5, 49, 44, 1, 700000, 6600000, 'g'},
    {3347, "NAD83 / Statistics Canada Lambert", K::LambertConic, -91.86666666666666, 63.390675, 49, 77, 1, 6200000, 3000000, 'g'},
    {3978, "NAD83 / Canada Atlas Lambert", K::LambertConic, -95, 49, 49, 77, 1, 0, 0, 'g'},
    {5070, "NAD83 / Conus Albers", K::Albers, -96, 23, 29.5, 45.5, 1, 0, 0, 'g'},
    {3338, "NAD83 / Alaska Albers", K::Albers, -154, 50, 55, 65, 1, 0, 0, 'g'},
    {3005, "NAD83 / BC Albers", K::Albers, -126, 45, 50, 58.5, 1, 1000000, 0, 'g'},
    {3310, "NAD83 / California Albers", K::Albers, -120, 0, 34, 40.5, 1, 0, -4000000, 'g'},
    {3577, "GDA94 / Australian Albers", K::Albers, 132, 0, -18, -36, 1, 0, 0, 'g'},
    {6931, "WGS 84 / NSIDC EASE-Grid 2.0 North", K::LambertAzimuthal, 0, 90, 0, 0, 1, 0, 0, 'w'},
    {6932, "WGS 84 / NSIDC EASE-Grid 2.0 South", K::LambertAzimuthal, 0, -90, 0, 0, 1, 0, 0, 'w'},
    {3031, "WGS 84 / Antarctic Polar Stereographic", K::PolarStereographic, 0, -90, -71, 0, 1, 0, 0, 'w'},
    {3413, "WGS 84 / NSIDC Sea Ice Polar Stereographic North", K::PolarStereographic, -45, 90, 70, 0, 1, 0, 0, 'w'},
    {3995, "WGS 84 / Arctic Polar Stereographic", K::PolarStereographic, 0, 90, 71, 0, 1, 0, 0, 'w'},
    {8857, "WGS 84 / Equal Earth Greenwich", K::EqualEarth, 0, 0, 0, 0, 1, 0, 0, 'w'},
};
// Universal Transverse Mercator: codes, the zone of the first, and the datum.
struct Zones {
    int from, to, zone;
    bool south;
    const char* name;
    char datum;
};
constexpr Zones kZones[] = {
    {32601, 32660, 1, false, "WGS 84 / UTM zone ", 'w'},  {32701, 32760, 1, true, "WGS 84 / UTM zone ", 'w'},
    {26901, 26923, 1, false, "NAD83 / UTM zone ", 'g'},   {25828, 25838, 28, false, "ETRS89 / UTM zone ", 'g'},
    {28348, 28358, 48, true, "GDA94 / MGA zone ", 'g'},   {7846, 7859, 46, true, "GDA2020 / MGA zone ", 'g'},
};

void setDatum(Crs& c, char d) {
    c.a = d == 'o' ? kAiryA : 6378137.0;
    c.f = d == 'o' ? kAiryF : d == 'w' ? kWgsF : kGrsF;
    c.shift = d == 'o' ? kOsgb : std::array<double, 7>{};
}

double taup(double tau, double e) {
    const double t1 = std::hypot(1.0, tau), s = std::sinh(e * std::atanh(e * tau / t1));
    return std::hypot(1.0, s) * tau - s * t1;
}
double tauOf(double tp, double e) {
    const double e2m = 1 - e * e;
    double tau = tp / e2m;
    for (int i = 0; i < 8; ++i) {
        const double ta = taup(tau, e);
        const double d = (tp - ta) * (1 + e2m * tau * tau) / (e2m * std::hypot(1.0, tau) * std::hypot(1.0, ta));
        tau += d;
        if (std::fabs(d) < 1e-14 * std::max(1.0, std::fabs(tau))) break;
    }
    return tau;
}
double turnTo180(double d) { return d - 360 * std::floor((d + 180) / 360); }

}  // namespace

bool crsOf(int epsg, Crs& out) {
    if (epsg == 900913 || epsg == 102100 || epsg == 102113) epsg = 3857;
    for (const Row& r : kRows)
        if (r.epsg == epsg) {
            out = Crs{};
            out.epsg = epsg;
            out.name = r.name;
            out.kind = r.kind;
            out.lon0 = r.lon0;
            out.lat0 = r.lat0;
            out.lat1 = r.lat1;
            out.lat2 = r.lat2;
            out.k0 = r.k0;
            out.fe = r.fe;
            out.fn = r.fn;
            setDatum(out, r.datum);
            return true;
        }
    for (const Zones& z : kZones)
        if (epsg >= z.from && epsg <= z.to) {
            const int zone = epsg - z.from + z.zone;
            out = Crs{};
            out.epsg = epsg;
            out.name = z.name + std::to_string(zone) + (z.datum == 'g' && z.south ? "" : z.south ? "S" : "N");
            out.kind = K::TransverseMercator;
            out.lon0 = zone * 6 - 183;
            out.k0 = 0.9996;
            out.fe = 500000;
            out.fn = z.south ? 10000000 : 0;
            setDatum(out, z.datum);
            return true;
        }
    return false;
}

std::vector<std::pair<int, std::string>> knownCrs() {
    std::vector<std::pair<int, std::string>> out;
    for (const Row& r : kRows) out.emplace_back(r.epsg, r.name);
    for (const Zones& z : kZones)
        for (int e = z.from; e <= z.to; ++e) {
            Crs c;
            crsOf(e, c);
            out.emplace_back(e, c.name);
        }
    return out;
}

// ---- WKT -------------------------------------------------------------------------

namespace {

struct Node {
    std::string name;
    std::vector<std::string> values;  // texts and numbers
    std::vector<Node> in;

    const Node* child(std::string_view n) const {
        for (const Node& c : in)
            if (c.name == n) return &c;
        return nullptr;
    }
    double number(size_t i) const { return i < values.size() ? std::strtod(values[i].c_str(), nullptr) : 0; }
};

std::string plain(std::string_view s) {  // letters and digits, small
    std::string out;
    for (const char c : s)
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += c;
        else if (c >= 'A' && c <= 'Z') out += static_cast<char>(c + 32);
    return out;
}

bool readNode(std::string_view s, size_t& at, Node& out, int depth) {
    const auto space = [&] { while (at < s.size() && static_cast<unsigned char>(s[at]) <= ' ') ++at; };
    space();
    const size_t from = at;
    while (at < s.size() && (std::isalnum(static_cast<unsigned char>(s[at])) || s[at] == '_')) ++at;
    out.name = std::string(s.substr(from, at - from));
    for (char& c : out.name) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    space();
    if (out.name.empty() || at >= s.size() || (s[at] != '[' && s[at] != '(') || depth > 16) return false;
    ++at;
    while (true) {
        space();
        if (at >= s.size()) return false;
        const char c = s[at];
        if (c == '"') {
            const size_t end = s.find('"', at + 1);
            if (end == std::string_view::npos) return false;
            out.values.emplace_back(s.substr(at + 1, end - at - 1));
            at = end + 1;
        } else if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.') {
            const size_t end = s.find_first_of(",])", at);
            if (end == std::string_view::npos) return false;
            out.values.emplace_back(s.substr(at, end - at));
            at = end;
        } else if (c != ']' && c != ')' && c != ',') {
            const size_t word = at;
            Node n;
            if (readNode(s, at, n, depth + 1)) out.in.push_back(std::move(n));
            else if (at > word && at < s.size() && (s[at] == ',' || s[at] == ']' || s[at] == ')')) out.values.push_back(n.name);  // EAST
            else return false;
        }
        space();
        if (at >= s.size()) return false;
        if (s[at] == ',') ++at;
        else if (s[at] == ']' || s[at] == ')') return ++at, true;
        else return false;
    }
}

}  // namespace

bool crsOfWkt(std::string_view wkt, Crs& out) {
    Node root;
    size_t at = 0;
    if (!readNode(wkt, at, root, 0)) return false;
    if (root.name == "COMPD_CS" && root.child("PROJCS")) root = Node(*root.child("PROJCS"));
    if (const Node* a = root.child("AUTHORITY"); a && a->values.size() > 1 && a->values[0] == "EPSG" &&
                                                 crsOf(static_cast<int>(a->number(1)), out))
        return true;
    const Node* geog = root.name == "GEOGCS" ? &root : root.child("GEOGCS");
    if (!geog) return false;
    Crs c;
    c.name = root.values.empty() ? "" : root.values[0];
    std::string datum;
    if (const Node* d = geog->child("DATUM")) {
        datum = plain(d->values.empty() ? "" : d->values[0]);
        if (const Node* s = d->child("SPHEROID")) {
            c.a = s->number(1);
            c.f = s->number(2) > 0 ? 1 / s->number(2) : 0;
        }
        if (const Node* t = d->child("TOWGS84"))
            for (size_t i = 0; i < 7; ++i) c.shift[i] = t->number(i);
        else if (datum.find("osgb") != std::string::npos) c.shift = kOsgb;
    }
    if (!(c.a > 0)) return false;
    if (&root == geog) {
        c.epsg = datum.find("osgb") != std::string::npos ? 4277
                 : datum.find("northamerican1983") != std::string::npos ? 4269
                 : datum.find("etrs") != std::string::npos ? 4258
                 : datum.find("wgs1984") != std::string::npos || datum.find("wgs84") != std::string::npos ? 4326 : 0;
        out = c;
        return true;
    }
    if (const Node* u = root.child("UNIT")) c.unit = u->number(1) > 0 ? u->number(1) : 1;
    bool one = false, polar = false;
    for (const Node& p : root.in) {
        if (p.name != "PARAMETER" || p.values.size() < 2) continue;
        const std::string n = plain(p.values[0]);
        const double v = p.number(1);
        if (n == "falseeasting") c.fe = v * c.unit;
        else if (n == "falsenorthing") c.fn = v * c.unit;
        else if (n == "scalefactor") c.k0 = v;
        else if (n == "centralmeridian" || n == "longitudeofcenter" || n == "longitudeoforigin") c.lon0 = v;
        else if (n == "latitudeoforigin" || n == "latitudeofcenter") c.lat0 = v;
        else if (n == "standardparallel1") c.lat1 = v, one = true;
        else if (n == "standardparallel2") c.lat2 = v, one = false;
    }
    const Node* proj = root.child("PROJECTION");
    const std::string kind = proj && !proj->values.empty() ? plain(proj->values[0]) : "";
    const auto is = [&](const char* s) { return kind.find(s) != std::string::npos; };
    if (is("auxiliarysphere") || plain(c.name).find("pseudomercator") != std::string::npos) return crsOf(3857, out);
    if (is("transversemercator") || is("gausskruger")) c.kind = K::TransverseMercator;
    else if (is("lambertconformalconic")) {
        c.kind = K::LambertConic;
        if (one || c.lat1 == 0) c.lat1 = c.lat2 = c.lat1 != 0 ? c.lat1 : c.lat0;
    } else if (is("albers")) c.kind = K::Albers;
    else if (is("lambertazimuthal")) c.kind = K::LambertAzimuthal;
    else if (is("equalearth")) c.kind = K::EqualEarth;
    else if (is("stereographic")) {
        // Ours has the pole as lat0 and the true parallel as lat1.
        polar = is("polar") || is("pole") || std::fabs(c.lat0) == 90;
        if (!polar) return false;
        if (std::fabs(c.lat0) != 90) c.lat1 = c.lat1 != 0 ? c.lat1 : c.lat0;
        c.lat0 = (c.lat1 != 0 ? c.lat1 : c.lat0) < 0 || is("south") ? -90 : 90;
        c.kind = K::PolarStereographic;
    } else if (is("mercator") && !is("oblique")) {
        c.kind = K::Mercator;
        if (c.lat1 != 0) {
            const double s = std::sin(c.lat1 * kRad), e2 = c.f * (2 - c.f);
            c.k0 = std::cos(c.lat1 * kRad) / std::sqrt(1 - e2 * s * s);
        }
    } else return false;
    out = c;
    return true;
}

std::string wktOf(const Crs& c) {
    const bool wgs = c.a == 6378137.0 && c.f == kWgsF, osgb = c.a == kAiryA;
    std::string out;
    const auto num = [](double v) { std::string s; putNumber(s, v, -1); return s; };
    const std::string geog = std::string("GEOGCS[\"") + (wgs ? "GCS_WGS_1984" : osgb ? "GCS_OSGB_1936" : "GCS_GRS_1980") +
        "\",DATUM[\"" + (wgs ? "D_WGS_1984" : osgb ? "D_OSGB_1936" : c.epsg == 4269 ? "D_North_American_1983" : "D_ETRS_1989") +
        "\",SPHEROID[\"" + (wgs ? "WGS_1984" : osgb ? "Airy_1830" : "GRS_1980") + "\"," + num(c.a) + "," + num(c.f > 0 ? 1 / c.f : 0) +
        "]],PRIMEM[\"Greenwich\",0.0],UNIT[\"Degree\",0.0174532925199433]]";
    if (c.kind == K::LonLat) return geog;
    static constexpr const char* kNames[] = {"", "Mercator_Auxiliary_Sphere", "Mercator", "Transverse_Mercator", "Lambert_Conformal_Conic",
                                             "Albers", "Lambert_Azimuthal_Equal_Area", "Polar_Stereographic", "Equal_Earth"};
    out = "PROJCS[\"" + c.name + "\"," + geog + ",PROJECTION[\"" + kNames[static_cast<size_t>(c.kind)] + "\"]";
    const auto put = [&](const char* n, double v) { out += std::string(",PARAMETER[\"") + n + "\"," + num(v) + "]"; };
    put("False_Easting", c.fe / c.unit);
    put("False_Northing", c.fn / c.unit);
    put("Central_Meridian", c.lon0);
    if (c.kind == K::LambertConic || c.kind == K::Albers) {
        put("Standard_Parallel_1", c.lat1);
        put("Standard_Parallel_2", c.lat2);
    }
    if (c.kind == K::TransverseMercator || c.kind == K::Mercator || c.kind == K::LambertConic) put("Scale_Factor", c.k0);
    if (c.kind != K::Mercator && c.kind != K::WebMercator)
        put("Latitude_Of_Origin", c.kind == K::PolarStereographic && c.lat1 != 0 ? c.lat1 : c.lat0);
    out += ",UNIT[\"" + std::string(c.unit == 1 ? "Meter" : c.unit == kUsFoot ? "Foot_US" : "Unit") + "\"," + num(c.unit) + "]";
    if (c.epsg) out += ",AUTHORITY[\"EPSG\",\"" + std::to_string(c.epsg) + "\"]";
    return out + "]";
}

// ---- the projections on the ellipsoid (Snyder; Krueger's series for the
// transverse Mercator) -----------------------------------------------------------------

double CrsPath::Side::psi(double phi) const { return std::asinh(taup(std::tan(phi), e)); }
double CrsPath::Side::phiOfPsi(double v) const { return std::atan(tauOf(std::sinh(v), e)); }
double CrsPath::Side::m(double phi) const {
    const double s = std::sin(phi);
    return std::cos(phi) / std::sqrt(1 - e2 * s * s);
}
double CrsPath::Side::q(double phi) const {
    const double s = std::sin(phi);
    if (e < 1e-10) return 2 * s;
    return (1 - e2) * (s / (1 - e2 * s * s) + std::atanh(e * s) / e);
}
double CrsPath::Side::phiOfQ(double v) const {
    if (std::fabs(v) >= qp) return v < 0 ? -kPi / 2 : kPi / 2;
    double phi = std::asin(v / qp);
    if (e < 1e-10) return phi;
    for (int i = 0; i < 12; ++i) {
        const double s = std::sin(phi), k = 1 - e2 * s * s, c = std::cos(phi);
        if (c < 1e-12) break;
        const double d = k * k / (2 * c) * (v - q(phi)) / (1 - e2);
        phi += d;
        if (std::fabs(d) < 1e-14) break;
    }
    return phi;
}

CrsPath::Side::Side(const Crs& crs) : c(crs) {
    e2 = c.f * (2 - c.f);
    e = std::sqrt(e2);
    const double p0 = c.lat0 * kRad, p1 = c.lat1 * kRad, p2 = c.lat2 * kRad;
    qp = q(kPi / 2);
    Rq = c.a * std::sqrt(qp / 2);
    switch (c.kind) {
        case K::TransverseMercator: {
            const double t = c.f / (2 - c.f), t2 = t * t, t3 = t2 * t, t4 = t2 * t2;
            A = c.a / (1 + t) * (1 + t2 / 4 + t4 / 64);
            al[0] = t / 2 - 2 * t2 / 3 + 5 * t3 / 16 + 41 * t4 / 180;
            al[1] = 13 * t2 / 48 - 3 * t3 / 5 + 557 * t4 / 1440;
            al[2] = 61 * t3 / 240 - 103 * t4 / 140;
            al[3] = 49561 * t4 / 161280;
            be[0] = t / 2 - 2 * t2 / 3 + 37 * t3 / 96 - t4 / 360;
            be[1] = t2 / 48 + t3 / 15 - 437 * t4 / 1440;
            be[2] = 17 * t3 / 480 - 37 * t4 / 840;
            be[3] = 4397 * t4 / 161280;
            const double xi = std::atan(taup(std::tan(p0), e));
            y0 = xi;
            for (int j = 0; j < 4; ++j) y0 += al[j] * std::sin(2 * (j + 1) * xi);
            break;
        }
        case K::LambertConic:
            n = std::fabs(p1 - p2) < 1e-10 ? std::sin(p1) : (std::log(m(p1)) - std::log(m(p2))) / (psi(p2) - psi(p1));
            F = c.a * c.k0 * m(p1) / n * std::exp(n * psi(p1));
            rho0 = std::fabs(c.lat0) == 90 ? 0 : F * std::exp(-n * psi(p0));
            break;
        case K::Albers:
            n = std::fabs(p1 - p2) < 1e-10 ? std::sin(p1) : (m(p1) * m(p1) - m(p2) * m(p2)) / (q(p2) - q(p1));
            C = m(p1) * m(p1) + n * q(p1);
            rho0 = c.a * std::sqrt(std::max(0.0, C - n * q(p0))) / n;
            break;
        case K::LambertAzimuthal:
            sb = std::clamp(q(p0) / qp, -1.0, 1.0);
            cb = std::sqrt(1 - sb * sb);
            D = std::fabs(c.lat0) == 90 ? 1 : c.a * m(p0) / (Rq * cb);
            break;
        case K::PolarStereographic: {
            const double tc = std::fabs(p1);
            F = c.lat1 != 0 && std::fabs(c.lat1) < 90
                    ? c.a * m(tc) * std::exp(psi(tc))
                    : 2 * c.a * c.k0 / std::sqrt(std::pow(1 + e, 1 + e) * std::pow(1 - e, 1 - e));
            break;
        }
        default: break;
    }
}

Pt CrsPath::Side::fromLonLat(Pt p) const {
    if (c.kind == K::LonLat) return p;
    const double lam = (c.kind == K::WebMercator || c.kind == K::Mercator ? p.x - c.lon0 : turnTo180(p.x - c.lon0)) * kRad;
    const double phi = p.y * kRad;
    double x = 0, y = 0;
    switch (c.kind) {
        case K::WebMercator:
            x = c.a * lam;
            y = c.a * std::asinh(std::tan(phi));
            break;
        case K::Mercator:
            x = c.a * c.k0 * lam;
            y = c.a * c.k0 * psi(phi);
            break;
        case K::TransverseMercator: {
            const double tp = taup(std::tan(phi), e), cl = std::cos(lam);
            const double xi = std::atan2(tp, cl), eta = std::asinh(std::sin(lam) / std::hypot(tp, cl));
            double u = xi, v = eta;
            for (int j = 0; j < 4; ++j) {
                const double k = 2 * (j + 1);
                u += al[j] * std::sin(k * xi) * std::cosh(k * eta);
                v += al[j] * std::cos(k * xi) * std::sinh(k * eta);
            }
            x = c.k0 * A * v;
            y = c.k0 * A * (u - y0);
            break;
        }
        case K::LambertConic: {
            const double r = F * std::exp(-n * psi(phi));
            x = r * std::sin(n * lam);
            y = rho0 - r * std::cos(n * lam);
            break;
        }
        case K::Albers: {
            const double r = c.a * std::sqrt(std::max(0.0, C - n * q(phi))) / n;
            x = r * std::sin(n * lam);
            y = rho0 - r * std::cos(n * lam);
            break;
        }
        case K::LambertAzimuthal: {
            if (std::fabs(c.lat0) == 90) {
                const double s = c.lat0 > 0 ? 1 : -1, r = c.a * std::sqrt(std::max(0.0, qp - s * q(phi)));
                x = r * std::sin(lam);
                y = -s * r * std::cos(lam);
                break;
            }
            const double sq = std::clamp(q(phi) / qp, -1.0, 1.0), cq = std::sqrt(1 - sq * sq);
            const double k = 1 + sb * sq + cb * cq * std::cos(lam);
            if (k < 1e-12) return {kNaN, kNaN};
            const double B = Rq * std::sqrt(2 / k);
            x = B * D * cq * std::sin(lam);
            y = B / D * (cb * sq - sb * cq * std::cos(lam));
            break;
        }
        case K::PolarStereographic: {
            const double s = c.lat0 > 0 ? 1 : -1, r = F * std::exp(-psi(s * phi));
            x = r * std::sin(lam);
            y = -s * r * std::cos(lam);
            break;
        }
        case K::EqualEarth: {
            const Pt q1 = equalEarth(lam, std::asin(std::clamp(q(phi) / qp, -1.0, 1.0)));
            x = Rq * q1.x;
            y = Rq * q1.y;
            break;
        }
        default: break;
    }
    return {(x + c.fe) / c.unit, (y + c.fn) / c.unit};
}

Pt CrsPath::Side::toLonLat(Pt p) const {
    if (c.kind == K::LonLat) return p;
    const double x = p.x * c.unit - c.fe, y = p.y * c.unit - c.fn;
    double lam = 0, phi = 0;
    switch (c.kind) {
        case K::WebMercator:
            lam = x / c.a;
            phi = std::atan(std::sinh(y / c.a));
            break;
        case K::Mercator:
            lam = x / (c.a * c.k0);
            phi = phiOfPsi(y / (c.a * c.k0));
            break;
        case K::TransverseMercator: {
            const double u = y / (c.k0 * A) + y0, v = x / (c.k0 * A);
            double xi = u, eta = v;
            for (int j = 0; j < 4; ++j) {
                const double k = 2 * (j + 1);
                xi -= be[j] * std::sin(k * u) * std::cosh(k * v);
                eta -= be[j] * std::cos(k * u) * std::sinh(k * v);
            }
            lam = std::atan2(std::sinh(eta), std::cos(xi));
            phi = std::atan(tauOf(std::sin(xi) / std::hypot(std::sinh(eta), std::cos(xi)), e));
            break;
        }
        case K::LambertConic:
        case K::Albers: {
            const double s = n < 0 ? -1 : 1, r = s * std::hypot(x, rho0 - y);
            lam = std::atan2(s * x, s * (rho0 - y)) / n;
            if (c.kind == K::Albers) phi = phiOfQ((C - (r * n / c.a) * (r * n / c.a)) / n);
            else phi = r == 0 ? s * kPi / 2 : phiOfPsi(std::log(F / r) / n);
            break;
        }
        case K::LambertAzimuthal: {
            if (std::fabs(c.lat0) == 90) {
                const double s = c.lat0 > 0 ? 1 : -1, r = std::hypot(x, y) / c.a;
                lam = std::atan2(x, -s * y);
                phi = phiOfQ(s * (qp - r * r));
                break;
            }
            const double r = std::hypot(x / D, D * y);
            if (r < 1e-9) {
                phi = c.lat0 * kRad;
                break;
            }
            if (r > 2 * Rq) return {kNaN, kNaN};
            const double ce = 2 * std::asin(r / (2 * Rq)), sc = std::sin(ce), cc = std::cos(ce);
            lam = std::atan2(x * sc, D * r * cb * cc - D * D * y * sb * sc);
            phi = phiOfQ(qp * (cc * sb + D * y * sc * cb / r));
            break;
        }
        case K::PolarStereographic: {
            const double s = c.lat0 > 0 ? 1 : -1, r = std::hypot(x, y);
            lam = std::atan2(x, -s * y);
            phi = r == 0 ? s * kPi / 2 : s * phiOfPsi(std::log(F / r));
            break;
        }
        case K::EqualEarth: {
            double beta = 0;
            equalEarthBack(x / Rq, y / Rq, lam, beta);
            phi = phiOfQ(qp * std::sin(beta));
            break;
        }
        default: break;
    }
    const double lon = lam * kDeg + c.lon0;
    return {std::fabs(lon) > 180 && c.kind != K::WebMercator && c.kind != K::Mercator ? turnTo180(lon) : lon, phi * kDeg};
}

namespace {

// Longitude and latitude between a datum and WGS84.
Pt overDatum(Pt p, const Crs& c, bool toWgs) {
    const double a1 = toWgs ? c.a : 6378137.0, f1 = toWgs ? c.f : kWgsF;
    const double a2 = toWgs ? 6378137.0 : c.a, f2 = toWgs ? kWgsF : c.f;
    const double e1 = f1 * (2 - f1), sy = std::sin(p.y * kRad), cy = std::cos(p.y * kRad);
    const double v = a1 / std::sqrt(1 - e1 * sy * sy);
    double x = v * cy * std::cos(p.x * kRad), y = v * cy * std::sin(p.x * kRad), z = v * (1 - e1) * sy;
    const double sec = kRad / 3600, rx = c.shift[3] * sec, ry = c.shift[4] * sec, rz = c.shift[5] * sec, s = 1 + c.shift[6] * 1e-6;
    if (toWgs) {
        const double nx = c.shift[0] + s * (x - rz * y + ry * z), ny = c.shift[1] + s * (rz * x + y - rx * z),
                     nz = c.shift[2] + s * (-ry * x + rx * y + z);
        x = nx, y = ny, z = nz;
    } else {
        x = (x - c.shift[0]) / s, y = (y - c.shift[1]) / s, z = (z - c.shift[2]) / s;
        const double nx = x + rz * y - ry * z, ny = -rz * x + y + rx * z, nz = ry * x - rx * y + z;
        x = nx, y = ny, z = nz;
    }
    const double e2 = f2 * (2 - f2), r = std::hypot(x, y);
    double phi = std::atan2(z, r * (1 - e2));
    for (int i = 0; i < 6; ++i) {
        const double sp = std::sin(phi);
        phi = std::atan2(z + e2 * a2 / std::sqrt(1 - e2 * sp * sp) * sp, r);
    }
    return {std::atan2(y, x) * kDeg, phi * kDeg};
}

}  // namespace

CrsPath::CrsPath(const Crs& from, const Crs& to) : from_(from), to_(to) {
    same_ = from.epsg && from.epsg == to.epsg;
    shift_ = from.shift != to.shift;
}

Pt CrsPath::operator()(Pt p) const {
    if (same_) return p;
    p = from_.toLonLat(p);
    if (shift_) {
        if (from_.c.shifted()) p = overDatum(p, from_.c, true);
        if (to_.c.shifted()) p = overDatum(p, to_.c, false);
    }
    return to_.fromLonLat(p);
}

void reproject(Layer& l, const Crs& from, const Crs& to) {
    const CrsPath path(from, to);
    if (!path.same())
        for (Pt& p : l.pts) p = path(p);
    l.epsg = to.epsg;
}

Layer reproject(const Layer& l, int to) {
    Crs a, b;
    if (!crsOf(l.epsg, a)) fail(l.epsg ? "EPSG:" + std::to_string(l.epsg) + " is not a known coordinate system"
                                       : std::string("the layer has no coordinate system: set its crs first"));
    if (!crsOf(to, b)) fail("EPSG:" + std::to_string(to) + " is not a known coordinate system");
    Layer out = l;
    reproject(out, a, b);
    return out;
}

// ---- Equal Earth -------------------------------------------------------------------

namespace {
constexpr double kA1 = 1.340264, kA2 = -0.081106, kA3 = 0.000893, kA4 = 0.003796, kM = 0.86602540378443864676;
}

Pt equalEarth(double lambda, double beta) {
    const double t = std::asin(kM * std::sin(beta)), t2 = t * t, t6 = t2 * t2 * t2;
    return {lambda * std::cos(t) / (kM * (kA1 + 3 * kA2 * t2 + t6 * (7 * kA3 + 9 * kA4 * t2))),
            t * (kA1 + kA2 * t2 + t6 * (kA3 + kA4 * t2))};
}

void equalEarthBack(double x, double y, double& lambda, double& beta) {
    double t = y;
    for (int i = 0; i < 12; ++i) {
        const double t2 = t * t, t6 = t2 * t2 * t2;
        const double d = (t * (kA1 + kA2 * t2 + t6 * (kA3 + kA4 * t2)) - y) / (kA1 + 3 * kA2 * t2 + t6 * (7 * kA3 + 9 * kA4 * t2));
        t -= d;
        if (std::fabs(d) < 1e-13) break;
    }
    const double t2 = t * t, t6 = t2 * t2 * t2;
    lambda = kM * x * (kA1 + 3 * kA2 * t2 + t6 * (7 * kA3 + 9 * kA4 * t2)) / std::cos(t);
    beta = std::asin(std::clamp(std::sin(t) / kM, -1.0, 1.0));
}

}  // namespace bro::geo
