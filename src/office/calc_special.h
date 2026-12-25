#pragma once

// The special functions of probability (calc_distributions.cpp), as the
// functions of statistics use them too.

namespace bro::office {

double logGamma(double x);
double gammaP(double a, double x);  // the regularised incomplete gamma, below x
double gammaQ(double a, double x);  // and above it
double betaI(double a, double b, double x);  // the regularised incomplete beta
double logChoose(double n, double k);
double normalCdf(double z);
double normalInverse(double p);
double studentCdf(double t, double df);
double studentTail(double t, double df);          // of both tails
double studentInverseTail(double p, double df);   // the t both tails beyond which are p
double fisherTail(double f, double a, double b);  // above f

}  // namespace bro::office
