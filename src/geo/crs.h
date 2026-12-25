#pragma once

// Coordinate systems by EPSG code or from the WKT of a .prj file, and the way
// between two of them: out of the projection to longitude and latitude on its
// ellipsoid, over to the other datum (seven parameters, through WGS84), and in.

#include "geo/features.h"

#include <array>

namespace bro::geo {

struct Crs {
    enum class Kind : uint8_t {
        LonLat, WebMercator, Mercator, TransverseMercator, LambertConic, Albers, LambertAzimuthal, PolarStereographic, EqualEarth
    };
    int epsg = 0;
    std::string name;
    Kind kind = Kind::LonLat;
    double a = 6378137.0, f = 1 / 298.257222101;
    double lon0 = 0, lat0 = 0, lat1 = 0, lat2 = 0;  // degrees
    double k0 = 1, fe = 0, fn = 0;                  // metres
    double unit = 1;                                // metres in one of its units
    /// To WGS84: metres, seconds of arc (position vector), parts per million.
    std::array<double, 7> shift{};

    bool shifted() const { return shift != std::array<double, 7>{}; }
};

/// False for a code that is not known.
bool crsOf(int epsg, Crs& out);
/// From WKT (OGC's or Esri's). False when its projection is not one of the above.
bool crsOfWkt(std::string_view wkt, Crs& out);
/// WKT 1 of a system, for a .prj.
std::string wktOf(const Crs& crs);
/// The codes there are, for a message or a list.
std::vector<std::pair<int, std::string>> knownCrs();

class CrsPath {
public:
    CrsPath(const Crs& from, const Crs& to);
    /// NaN where the systems have no such place.
    Pt operator()(Pt p) const;
    bool same() const { return same_; }

private:
    struct Side {
        explicit Side(const Crs& c);
        Pt toLonLat(Pt p) const;
        Pt fromLonLat(Pt p) const;
        double psi(double phi) const;       // the isometric latitude
        double phiOfPsi(double psi) const;
        double q(double phi) const;         // of the authalic latitude
        double phiOfQ(double q) const;
        double m(double phi) const;

        Crs c;
        double e = 0, e2 = 0, n = 0, C = 0, F = 0, rho0 = 0, qp = 0, Rq = 0, D = 0, sb = 0, cb = 0;
        double A = 0, y0 = 0, al[4] = {}, be[4] = {};
    };
    Side from_, to_;
    bool same_ = false, shift_ = false;
};

/// The layer in another system; `to` 4326 is longitudes and latitudes.
Layer reproject(const Layer& layer, int to);
void reproject(Layer& layer, const Crs& from, const Crs& to);

/// Equal Earth of the unit sphere, for both this and projection.h.
Pt equalEarth(double lambda, double beta);
void equalEarthBack(double x, double y, double& lambda, double& beta);

}  // namespace bro::geo
