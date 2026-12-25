#pragma once

// Map projections for drawing: the globe turned, laid flat, scaled and moved,
// and back. Spherical, as screens are; crs.h has the exact systems of surveys.

#include "geo/features.h"

namespace bro::geo {

class Projection {
public:
    enum class Kind : uint8_t {
        Plane, Mercator, TransverseMercator, Equirectangular, Albers, LambertConformal, EqualEarth, NaturalEarth, Robinson,
        Orthographic, AzimuthalEqualArea, AzimuthalEquidistant, Stereographic, Gnomonic
    };

    Kind kind = Kind::EqualEarth;
    double rotate[3] = {0, 0, 0};     // degrees: longitude, latitude, about the centre
    double parallels[2] = {30, 60};   // of the conic ones
    Pt centre;                        // the turned globe's place that is at `at`
    double scale = 150;               // pixels to the globe's radius
    Pt at;
    double horizon = 0;               // degrees from the centre; 0: cut along a meridian

    /// Works out what the fields above imply; after changing one, before the rest.
    void ready();

    /// Longitude and latitude to pixels; NaN beyond the horizon.
    Pt forward(Pt lonLat) const;
    /// NaN off the map.
    Pt back(Pt pixel) const;

    /// The steps of `forward`, in radians, for the path drawer.
    Pt turn(Pt lonLat) const;
    Pt turnBack(Pt turned) const;
    Pt screen(double lambda, double phi) const;
    bool sees(Pt turned) const { return horizon <= 0 || std::cos(turned.x) * std::cos(turned.y) > cosHorizon_; }

    static bool kindOf(std::string_view name, Kind& out);
    static std::string names();

private:
    Pt raw(double l, double p) const;
    bool rawBack(Pt q, double& l, double& p) const;

    double cosHorizon_ = -1, n_ = 1, c_ = 0, r0_ = 0;
    double cp_ = 1, sp_ = 0, cg_ = 1, sg_ = 0;
    Pt off_;
};

}  // namespace bro::geo
