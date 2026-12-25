#pragma once

// Distances, directions, lengths and areas: on the sphere (longitudes and
// latitudes in degrees, answers in metres), on the ellipsoid where asked, or on
// the plane.

#include "geo/features.h"

namespace bro::geo {

double distance(Pt a, Pt b);
/// Along the WGS84 ellipsoid, to a millimetre (Vincenty); falls back to the
/// sphere for points nearly opposite each other. The bearings are optional.
double geodesic(Pt a, Pt b, double* bearingA = nullptr, double* bearingB = nullptr);
/// Clockwise from north, 0 to 360.
double bearing(Pt a, Pt b);
Pt destination(Pt from, double bearingDeg, double metres);
/// The point `t` (0 to 1) of the way along the great circle.
Pt between(Pt a, Pt b, double t);
/// From a point to the great circle's piece from `a` to `b`; `at` is where.
double toSegment(Pt p, Pt a, Pt b, bool geographic, Pt* at = nullptr);
/// No thing within the box is nearer than this.
double toBox(Pt p, const Box& b, bool geographic);

double featureArea(const Layer& l, size_t f);
/// Of lines, or a polygon's outlines and holes.
double featureLength(const Layer& l, size_t f);
/// The middle of what weighs most: areas, else lines, else points.
Pt featureCentroid(const Layer& l, size_t f);
/// 0 within a polygon.
double featureDistance(const Layer& l, size_t f, Pt p, Pt* at = nullptr);
/// The point of a feature's largest polygon furthest from its border (`radius`
/// away, in degrees of latitude or the plane's units): where its label goes.
Pt labelPoint(const Layer& l, size_t f, double* radius = nullptr);

}  // namespace bro::geo
