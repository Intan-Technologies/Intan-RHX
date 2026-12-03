//------------------------------------------------------------------------------
//
//  Intan Technologies RHX Data Acquisition Software
//  Version 3.5.2
//
//  Copyright (c) 2020-2026 Intan Technologies
//
//  This file is part of the Intan Technologies RHX Data Acquisition Software.
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published
//  by the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <https://www.gnu.org/licenses/>.
//
//  This software is provided 'as-is', without any express or implied warranty.
//  In no event will the authors be held liable for any damages arising from
//  the use of this software.
//
//  See <https://www.intantech.com> for documentation and product information.
//
//------------------------------------------------------------------------------

#include <algorithm>
#include <cmath>
#include <limits>
#include "spikeclustermath.h"

namespace SpikeClusterMath {

// Features are in noise sigmas, so noise alone gives a variance near 1 along every principal axis. This small
// amount is added to the diagonal of every cluster covariance so that none can collapse onto a few points.
static const double CovarianceFloor = 0.1;

// A cluster is treated as background ("hash": spikes barely over threshold) if its mean peak is within
// HashMarginSigma of the detection threshold, but only when the threshold itself is close enough to the noise
// (within HashMaxThresholdSigma) for such a background to exist. On real recordings with a 4-sigma threshold,
// most channels consist of nothing else, and are then reported as having no units.
static const double HashMarginSigma = 1.5;
static const double HashMaxThresholdSigma = 5.5;

static const int MaxPcaIterations = 300;
static const int MaxEmIterations = 100;
static const int MaxKMeansIterations = 20;
static const int ValleySteps = 32;
static const double UnitMatchSimilarity = 0.8;
static const double Log2Pi = 1.8378770664093453;

struct Rng  // xorshift32: small, deterministic, and good enough for seeding clusters.
{
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed ? seed : 1u) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    double uniform() { return (double) (next() >> 8) * (1.0 / 16777216.0); }  // [0, 1)
};

struct Gaussian
{
    double weight;
    double mean[NumScores];
    double cov[9];   // Symmetric 3 x 3, row-major.
    double inv[9];
    double logDet;
};

static bool aborted(const std::atomic<bool>* abort)
{
    return abort && abort->load(std::memory_order_relaxed);
}

// Eigen-decomposition of the symmetric n x n matrix a (row-major; overwritten) by cyclic Jacobi rotations.
// On return, w holds the eigenvalues and the columns of v the matching eigenvectors. Used for n = 3 only.
static void jacobiEigen(int n, double* a, double* v, double* w)
{
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) v[i * n + j] = (i == j) ? 1.0 : 0.0;
    }
    for (int sweep = 0; sweep < 60; ++sweep) {
        double off = 0.0;
        double diag = 0.0;
        for (int p = 0; p < n; ++p) {
            diag += a[p * n + p] * a[p * n + p];
            for (int q = p + 1; q < n; ++q) off += a[p * n + q] * a[p * n + q];
        }
        if (off <= 1.0e-26 * diag || off < 1.0e-300) break;
        for (int p = 0; p < n - 1; ++p) {
            for (int q = p + 1; q < n; ++q) {
                const double apq = a[p * n + q];
                if (std::fabs(apq) < 1.0e-300) continue;
                const double theta = (a[q * n + q] - a[p * n + p]) / (2.0 * apq);
                const double t = ((theta >= 0.0) ? 1.0 : -1.0) / (std::fabs(theta) + std::sqrt(theta * theta + 1.0));
                const double c = 1.0 / std::sqrt(t * t + 1.0);
                const double s = t * c;
                for (int k = 0; k < n; ++k) {
                    const double akp = a[k * n + p];
                    const double akq = a[k * n + q];
                    a[k * n + p] = c * akp - s * akq;
                    a[k * n + q] = s * akp + c * akq;
                }
                for (int k = 0; k < n; ++k) {
                    const double apk = a[p * n + k];
                    const double aqk = a[q * n + k];
                    a[p * n + k] = c * apk - s * aqk;
                    a[q * n + k] = s * apk + c * aqk;
                }
                for (int k = 0; k < n; ++k) {
                    const double vkp = v[k * n + p];
                    const double vkq = v[k * n + q];
                    v[k * n + p] = c * vkp - s * vkq;
                    v[k * n + q] = s * vkp + c * vkq;
                }
            }
        }
    }
    for (int i = 0; i < n; ++i) w[i] = a[i * n + i];
}

static double dot(const double* a, const double* b, int d)
{
    double sum = 0.0;
    for (int j = 0; j < d; ++j) sum += a[j] * b[j];
    return sum;
}

// Makes the NumScores rows of q (each of length d) orthonormal by modified Gram-Schmidt. A row that is (nearly)
// in the span of the rows before it is replaced by a coordinate axis, so the result is always a full basis.
static void orthonormalizeRows(std::vector<double>& q, int d)
{
    for (int k = 0; k < NumScores; ++k) {
        double* qk = &q[(size_t) k * d];
        const double normBefore = std::sqrt(dot(qk, qk, d));
        for (int j = 0; j < k; ++j) {
            const double* qj = &q[(size_t) j * d];
            const double projection = dot(qk, qj, d);
            for (int i = 0; i < d; ++i) qk[i] -= projection * qj[i];
        }
        double norm = std::sqrt(dot(qk, qk, d));
        if (!(norm > 1.0e-10 * normBefore) || !(norm > 1.0e-150)) {
            for (int axis = 0; axis < d; ++axis) {
                for (int i = 0; i < d; ++i) qk[i] = (i == axis) ? 1.0 : 0.0;
                for (int j = 0; j < k; ++j) {
                    const double* qj = &q[(size_t) j * d];
                    const double projection = dot(qk, qj, d);
                    for (int i = 0; i < d; ++i) qk[i] -= projection * qj[i];
                }
                norm = std::sqrt(dot(qk, qk, d));
                if (norm > 1.0e-3) break;
            }
        }
        for (int i = 0; i < d; ++i) qk[i] /= norm;
    }
}

// Computes the mean and the top NumScores principal axes of the training features (orthogonal iteration on the
// covariance matrix, then a Rayleigh-Ritz step to separate the axes), and each spike's scores and its squared
// distance from the principal subspace. Returns false only if aborted.
static bool principalComponents(const TrainingSet& data, Model& model, std::vector<double>& scores,
                                std::vector<double>& residuals, const std::atomic<bool>* abort)
{
    const int n = data.numSpikes;
    const int d = data.dim;
    const float* x = data.features.data();

    std::vector<double> mean(d, 0.0);
    for (int i = 0; i < n; ++i) {
        const float* xi = x + (size_t) i * d;
        for (int j = 0; j < d; ++j) mean[j] += xi[j];
    }
    for (int j = 0; j < d; ++j) mean[j] /= (double) n;

    // Covariance: upper triangle accumulated, then mirrored.
    std::vector<double> cov((size_t) d * d, 0.0);
    std::vector<double> row(d);
    for (int i = 0; i < n; ++i) {
        if ((i & 255) == 0 && aborted(abort)) return false;
        const float* xi = x + (size_t) i * d;
        for (int j = 0; j < d; ++j) row[j] = xi[j] - mean[j];
        for (int a = 0; a < d; ++a) {
            const double ra = row[a];
            double* c = &cov[(size_t) a * d];
            for (int b = a; b < d; ++b) c[b] += ra * row[b];
        }
    }
    const double scale = 1.0 / (double) std::max(n - 1, 1);
    for (int a = 0; a < d; ++a) {
        for (int b = a; b < d; ++b) {
            cov[(size_t) a * d + b] *= scale;
            cov[(size_t) b * d + a] = cov[(size_t) a * d + b];
        }
    }

    // Orthogonal iteration from a fixed pseudo-random start, so the result is the same every time.
    std::vector<double> q((size_t) NumScores * d);
    std::vector<double> z((size_t) NumScores * d);
    Rng rng(12345u);
    for (double& value : q) value = rng.uniform() - 0.5;
    orthonormalizeRows(q, d);
    double previousTrace = -1.0;
    for (int iteration = 0; iteration < MaxPcaIterations; ++iteration) {
        if (aborted(abort)) return false;
        double trace = 0.0;
        for (int k = 0; k < NumScores; ++k) {
            const double* qk = &q[(size_t) k * d];
            double* zk = &z[(size_t) k * d];
            for (int j = 0; j < d; ++j) zk[j] = dot(qk, &cov[(size_t) j * d], d);  // cov is symmetric.
            trace += dot(zk, qk, d);
        }
        q.swap(z);
        orthonormalizeRows(q, d);
        // The captured variance (trace) does not depend on how the axes are rotated within the subspace.
        if (iteration >= 8 && std::fabs(trace - previousTrace) <= 1.0e-10 * std::fabs(trace)) break;
        previousTrace = trace;
    }

    // Rayleigh-Ritz: diagonalize the covariance within the subspace, and order axes by decreasing variance.
    double small[NumScores * NumScores];
    for (int k = 0; k < NumScores; ++k) {
        double* zk = &z[(size_t) k * d];
        const double* qk = &q[(size_t) k * d];
        for (int j = 0; j < d; ++j) zk[j] = dot(qk, &cov[(size_t) j * d], d);
    }
    for (int k = 0; k < NumScores; ++k) {
        for (int m = 0; m < NumScores; ++m) small[k * NumScores + m] = dot(&z[(size_t) k * d], &q[(size_t) m * d], d);
    }
    double vectors[NumScores * NumScores];
    double values[NumScores];
    jacobiEigen(NumScores, small, vectors, values);
    int order[NumScores] = {0, 1, 2};
    std::sort(order, order + NumScores, [&values](int a, int b) { return values[a] > values[b]; });

    model.mean.assign(d, 0.0F);
    for (int j = 0; j < d; ++j) model.mean[j] = (float) mean[j];
    model.basis.assign((size_t) NumScores * d, 0.0F);
    for (int k = 0; k < NumScores; ++k) {
        const int column = order[k];
        std::vector<double> axis(d, 0.0);
        for (int m = 0; m < NumScores; ++m) {
            const double coefficient = vectors[m * NumScores + column];
            const double* qm = &q[(size_t) m * d];
            for (int j = 0; j < d; ++j) axis[j] += coefficient * qm[j];
        }
        // Fix the sign (largest loading positive) so repeated fits of similar data give similar pictures.
        int largest = 0;
        for (int j = 1; j < d; ++j) {
            if (std::fabs(axis[j]) > std::fabs(axis[largest])) largest = j;
        }
        const double sign = (axis[largest] < 0.0) ? -1.0 : 1.0;
        for (int j = 0; j < d; ++j) model.basis[(size_t) k * d + j] = (float) (sign * axis[j]);
    }

    // Scores and residuals, computed exactly as classify() does (float mean and basis).
    scores.assign((size_t) n * NumScores, 0.0);
    residuals.assign(n, 0.0);
    for (int i = 0; i < n; ++i) {
        const float* xi = x + (size_t) i * d;
        double s[NumScores] = {0.0, 0.0, 0.0};
        double energy = 0.0;
        for (int j = 0; j < d; ++j) {
            const double centered = (double) xi[j] - (double) model.mean[j];
            for (int k = 0; k < NumScores; ++k) s[k] += centered * (double) model.basis[(size_t) k * d + j];
            energy += centered * centered;
        }
        double inSubspace = 0.0;
        for (int k = 0; k < NumScores; ++k) {
            scores[(size_t) i * NumScores + k] = s[k];
            inSubspace += s[k] * s[k];
        }
        residuals[i] = std::max(energy - inSubspace, 0.0);
    }
    return true;
}

// Adds the covariance floor to g.cov, then computes its inverse and log determinant.
static void finishGaussian(Gaussian& g)
{
    g.cov[0] += CovarianceFloor;
    g.cov[4] += CovarianceFloor;
    g.cov[8] += CovarianceFloor;
    const double a = g.cov[0], b = g.cov[1], c = g.cov[2], d = g.cov[4], e = g.cov[5], f = g.cov[8];
    const double c00 = d * f - e * e;
    const double c01 = c * e - b * f;
    const double c02 = b * e - c * d;
    double det = a * c00 + b * c01 + c * c02;
    if (!(det > 1.0e-12) || !std::isfinite(det)) {
        // Numerically degenerate (should not happen with the floor): fall back to the diagonal.
        for (int i = 0; i < 9; ++i) g.inv[i] = 0.0;
        det = 1.0;
        for (int i = 0; i < NumScores; ++i) {
            const double variance = (std::isfinite(g.cov[i * 4]) && g.cov[i * 4] > CovarianceFloor) ? g.cov[i * 4] : CovarianceFloor;
            g.inv[i * 4] = 1.0 / variance;
            det *= variance;
        }
        g.logDet = std::log(det);
        return;
    }
    g.inv[0] = c00 / det;
    g.inv[1] = g.inv[3] = c01 / det;
    g.inv[2] = g.inv[6] = c02 / det;
    g.inv[4] = (a * f - c * c) / det;
    g.inv[5] = g.inv[7] = (b * c - a * e) / det;
    g.inv[8] = (a * d - b * b) / det;
    g.logDet = std::log(det);
}

static double mahalanobis(const Gaussian& g, const double* x)
{
    const double dx = x[0] - g.mean[0];
    const double dy = x[1] - g.mean[1];
    const double dz = x[2] - g.mean[2];
    return dx * (g.inv[0] * dx + 2.0 * g.inv[1] * dy + 2.0 * g.inv[2] * dz) +
           dy * (g.inv[4] * dy + 2.0 * g.inv[5] * dz) + dz * g.inv[8] * dz;
}

static double squaredDistance(const double* a, const double* b)
{
    return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
}

// k-means++ seeding followed by a few Lloyd iterations; assignment[i] receives the cluster (0 ... k - 1) of
// point i. Every cluster ends up with at least one point (if there are at least k points).
static void kMeansAssign(const std::vector<double>& s, int n, int k, Rng& rng, std::vector<int>& assignment)
{
    assignment.assign(n, 0);
    if (k <= 1) return;

    std::vector<double> centers((size_t) k * NumScores, 0.0);
    std::vector<double> nearest(n, std::numeric_limits<double>::max());
    int chosen = (int) (rng.next() % (uint32_t) n);
    for (int c = 0; c < k; ++c) {
        for (int m = 0; m < NumScores; ++m) centers[(size_t) c * NumScores + m] = s[(size_t) chosen * NumScores + m];
        if (c == k - 1) break;
        double total = 0.0;
        for (int i = 0; i < n; ++i) {
            nearest[i] = std::min(nearest[i], squaredDistance(&s[(size_t) i * NumScores], &centers[(size_t) c * NumScores]));
            total += nearest[i];
        }
        chosen = (int) (rng.next() % (uint32_t) n);  // Used if all points coincide with the centers so far.
        if (total > 0.0) {
            double target = rng.uniform() * total;
            for (int i = 0; i < n; ++i) {
                target -= nearest[i];
                if (target <= 0.0) {
                    chosen = i;
                    break;
                }
            }
        }
    }

    std::vector<double> sums((size_t) k * NumScores);
    std::vector<int> counts(k);
    for (int iteration = 0; iteration < MaxKMeansIterations; ++iteration) {
        bool changed = false;
        for (int i = 0; i < n; ++i) {
            int best = 0;
            double bestDistance = std::numeric_limits<double>::max();
            for (int c = 0; c < k; ++c) {
                const double distance = squaredDistance(&s[(size_t) i * NumScores], &centers[(size_t) c * NumScores]);
                if (distance < bestDistance) {
                    bestDistance = distance;
                    best = c;
                }
            }
            if (best != assignment[i]) {
                assignment[i] = best;
                changed = true;
            }
        }
        std::fill(sums.begin(), sums.end(), 0.0);
        std::fill(counts.begin(), counts.end(), 0);
        for (int i = 0; i < n; ++i) {
            ++counts[assignment[i]];
            for (int m = 0; m < NumScores; ++m) sums[(size_t) assignment[i] * NumScores + m] += s[(size_t) i * NumScores + m];
        }
        for (int c = 0; c < k; ++c) {
            if (counts[c] > 0) {
                for (int m = 0; m < NumScores; ++m) centers[(size_t) c * NumScores + m] = sums[(size_t) c * NumScores + m] / counts[c];
                continue;
            }
            // Empty cluster: give it the point farthest from its own center (taken from a cluster that can spare it).
            int farthest = -1;
            double farthestDistance = -1.0;
            for (int i = 0; i < n; ++i) {
                if (counts[assignment[i]] < 2) continue;
                const double distance = squaredDistance(&s[(size_t) i * NumScores], &centers[(size_t) assignment[i] * NumScores]);
                if (distance > farthestDistance) {
                    farthestDistance = distance;
                    farthest = i;
                }
            }
            if (farthest < 0) continue;
            --counts[assignment[farthest]];
            assignment[farthest] = c;
            counts[c] = 1;
            for (int m = 0; m < NumScores; ++m) centers[(size_t) c * NumScores + m] = s[(size_t) farthest * NumScores + m];
            changed = true;
        }
        if (!changed) break;
    }
}

// Sets the mixture's parameters from weighted sums over the points (sumW: k; sumX: k x 3; sumXX: k x 6, upper
// triangle). A component with (almost) no weight keeps its previous shape and gets a negligible mixing weight.
static void maximize(std::vector<Gaussian>& mix, int n, const std::vector<double>& sumW, const std::vector<double>& sumX,
                     const std::vector<double>& sumXX)
{
    for (int c = 0; c < (int) mix.size(); ++c) {
        Gaussian& g = mix[c];
        const double w = sumW[c];
        if (!(w > 1.0e-6)) {
            g.weight = 1.0e-12;
            continue;
        }
        g.weight = std::max(w / (double) n, 1.0e-12);
        for (int m = 0; m < NumScores; ++m) g.mean[m] = sumX[(size_t) c * NumScores + m] / w;
        const double* xx = &sumXX[(size_t) c * 6];
        g.cov[0] = xx[0] / w - g.mean[0] * g.mean[0];
        g.cov[1] = g.cov[3] = xx[1] / w - g.mean[0] * g.mean[1];
        g.cov[2] = g.cov[6] = xx[2] / w - g.mean[0] * g.mean[2];
        g.cov[4] = xx[3] / w - g.mean[1] * g.mean[1];
        g.cov[5] = g.cov[7] = xx[4] / w - g.mean[1] * g.mean[2];
        g.cov[8] = xx[5] / w - g.mean[2] * g.mean[2];
        finishGaussian(g);
    }
}

static void accumulate(double weight, const double* x, int c, std::vector<double>& sumW, std::vector<double>& sumX,
                       std::vector<double>& sumXX)
{
    sumW[c] += weight;
    double* sx = &sumX[(size_t) c * NumScores];
    sx[0] += weight * x[0];
    sx[1] += weight * x[1];
    sx[2] += weight * x[2];
    double* xx = &sumXX[(size_t) c * 6];
    xx[0] += weight * x[0] * x[0];
    xx[1] += weight * x[0] * x[1];
    xx[2] += weight * x[0] * x[2];
    xx[3] += weight * x[1] * x[1];
    xx[4] += weight * x[1] * x[2];
    xx[5] += weight * x[2] * x[2];
}

// Fits a k-component Gaussian mixture to the scores by expectation-maximization, starting from a hard
// assignment. Returns the log likelihood, or false through 'ok' if aborted.
static double fitMixture(const std::vector<double>& s, int n, int k, const std::vector<int>& assignment,
                         std::vector<Gaussian>& mix, const std::atomic<bool>* abort, bool& ok)
{
    ok = true;
    mix.assign(k, Gaussian());
    for (Gaussian& g : mix) {
        g.weight = 1.0e-12;
        for (int m = 0; m < NumScores; ++m) g.mean[m] = 0.0;
        for (int i = 0; i < 9; ++i) g.cov[i] = 0.0;
        finishGaussian(g);
    }

    std::vector<double> sumW(k), sumX((size_t) k * NumScores), sumXX((size_t) k * 6);
    std::fill(sumW.begin(), sumW.end(), 0.0);
    std::fill(sumX.begin(), sumX.end(), 0.0);
    std::fill(sumXX.begin(), sumXX.end(), 0.0);
    for (int i = 0; i < n; ++i) accumulate(1.0, &s[(size_t) i * NumScores], assignment[i], sumW, sumX, sumXX);
    maximize(mix, n, sumW, sumX, sumXX);

    double logLikelihood = -std::numeric_limits<double>::max();
    double logWeight[MaxComponents];
    double logP[MaxComponents];
    for (int iteration = 0; iteration < MaxEmIterations; ++iteration) {
        if (aborted(abort)) {
            ok = false;
            return logLikelihood;
        }
        std::fill(sumW.begin(), sumW.end(), 0.0);
        std::fill(sumX.begin(), sumX.end(), 0.0);
        std::fill(sumXX.begin(), sumXX.end(), 0.0);
        for (int c = 0; c < k; ++c) logWeight[c] = std::log(mix[c].weight) - 0.5 * mix[c].logDet;
        double newLogLikelihood = 0.0;
        for (int i = 0; i < n; ++i) {
            const double* x = &s[(size_t) i * NumScores];
            double largest = -std::numeric_limits<double>::max();
            for (int c = 0; c < k; ++c) {
                logP[c] = logWeight[c] - 0.5 * mahalanobis(mix[c], x);
                if (logP[c] > largest) largest = logP[c];
            }
            double sum = 0.0;
            for (int c = 0; c < k; ++c) {
                logP[c] = std::exp(logP[c] - largest);
                sum += logP[c];
            }
            newLogLikelihood += largest + std::log(sum) - 1.5 * Log2Pi;
            for (int c = 0; c < k; ++c) {
                const double responsibility = logP[c] / sum;
                if (responsibility > 1.0e-9) accumulate(responsibility, x, c, sumW, sumX, sumXX);
            }
        }
        maximize(mix, n, sumW, sumX, sumXX);
        const bool converged = iteration > 0 &&
                newLogLikelihood - logLikelihood <= 1.0e-7 * std::fabs(newLogLikelihood);
        logLikelihood = newLogLikelihood;
        if (converged) break;
    }
    return logLikelihood;
}

// True if two Gaussians of the mixture should be reported as one unit: the mixture density along the line joining
// their means has no valley deeper than valleyRatio times the lower of the densities at the two means.
static bool sameUnit(const Gaussian& a, const Gaussian& b, double valleyRatio)
{
    double valley = std::numeric_limits<double>::max();
    double ends[2] = {0.0, 0.0};
    for (int step = 0; step <= ValleySteps; ++step) {
        const double t = (double) step / (double) ValleySteps;
        double x[NumScores];
        for (int m = 0; m < NumScores; ++m) x[m] = a.mean[m] + t * (b.mean[m] - a.mean[m]);
        const double density = a.weight * std::exp(-0.5 * (a.logDet + mahalanobis(a, x))) +
                               b.weight * std::exp(-0.5 * (b.logDet + mahalanobis(b, x)));
        if (density < valley) valley = density;
        if (step == 0) ends[0] = density;
        if (step == ValleySteps) ends[1] = density;
    }
    return valley >= valleyRatio * std::min(ends[0], ends[1]);
}

// Index of the component nearest the scores (smallest squared Mahalanobis distance plus log determinant; mixing
// weights are not used, so the result does not depend on how often each unit fired during training).
static int nearestComponent(const Model& model, const float* scores, float& distance)
{
    int best = -1;
    float bestCost = std::numeric_limits<float>::max();
    distance = std::numeric_limits<float>::max();
    for (int c = 0; c < (int) model.components.size(); ++c) {
        const Component& component = model.components[c];
        const float dx = scores[0] - component.mean[0];
        const float dy = scores[1] - component.mean[1];
        const float dz = scores[2] - component.mean[2];
        const float* inv = component.invCov;
        const float d2 = dx * (inv[0] * dx + 2.0F * inv[1] * dy + 2.0F * inv[2] * dz) +
                         dy * (inv[3] * dy + 2.0F * inv[4] * dz) + dz * inv[5] * dz;
        const float cost = d2 + component.logDet;
        if (cost < bestCost) {
            bestCost = cost;
            best = c;
            distance = d2;
        }
    }
    return best;
}

// Principal component scores of a feature, and its squared distance from the principal subspace.
static float project(const Model& model, const float* feature, float scores[NumScores])
{
    const int d = model.dim;
    const float* mean = model.mean.data();
    const float* b0 = model.basis.data();
    const float* b1 = b0 + d;
    const float* b2 = b1 + d;
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, energy = 0.0;
    for (int j = 0; j < d; ++j) {
        const double centered = (double) feature[j] - (double) mean[j];
        s0 += centered * b0[j];
        s1 += centered * b1[j];
        s2 += centered * b2[j];
        energy += centered * centered;
    }
    scores[0] = (float) s0;
    scores[1] = (float) s1;
    scores[2] = (float) s2;
    return (float) std::max(energy - (s0 * s0 + s1 * s1 + s2 * s2), 0.0);
}

int classify(const Model& model, const float* feature, float scores[NumScores])
{
    const float residual = project(model, feature, scores);
    if (model.components.empty() || residual > model.residualGate) return 0;
    float distance;
    const int nearest = nearestComponent(model, scores, distance);
    if (nearest < 0 || distance > model.gateChi2) return 0;
    return model.components[nearest].unit;
}

bool fit(const TrainingSet& data, const FitOptions& options, Model& model,
         std::vector<float>& scores, std::vector<uint8_t>& units, std::string& error,
         const std::atomic<bool>* abort)
{
    error.clear();
    scores.clear();
    units.clear();
    model = Model();

    const int n = data.numSpikes;
    const int d = data.dim;
    if (d < NumScores || n < 1 || data.features.size() < (size_t) n * (size_t) d) {
        error = "Invalid training data";
        return false;
    }
    if (n < std::max(options.minSpikes, 8)) {
        error = "Not enough spikes";
        return false;
    }
    for (size_t i = 0; i < (size_t) n * (size_t) d; ++i) {
        if (!std::isfinite(data.features[i])) {
            error = "Invalid training data";
            return false;
        }
    }

    model.dim = d;
    model.peakIndex = std::min(std::max(data.peakIndex, 0), d - 1);
    model.gateChi2 = (float) options.gateChi2;

    std::vector<double> s;
    std::vector<double> residuals;
    if (!principalComponents(data, model, s, residuals, abort)) {
        error = "Cancelled";
        return false;
    }

    // Accept spikes about as far from the principal subspace as nearly all training spikes were.
    {
        std::vector<double> sorted(residuals);
        const size_t index = std::min((size_t) n - 1, (size_t) (0.99 * (double) n));
        std::nth_element(sorted.begin(), sorted.begin() + index, sorted.end());
        model.residualGate = (float) (1.5 * sorted[index] + 1.0);
    }

    // Mixture: either exactly the requested number of Gaussians, or the number that minimizes the Bayesian
    // information criterion (each Gaussian has 9 free parameters, plus k - 1 mixing weights).
    const bool automatic = options.fixedUnits <= 0;
    const int kMin = automatic ? 1 : std::min(options.fixedUnits, MaxUnits);
    const int kMax = automatic ? std::min(MaxComponents, std::max(1, n / 50)) : kMin;
    Rng rng(options.seed);
    std::vector<Gaussian> mix;
    double bestBic = std::numeric_limits<double>::max();
    std::vector<int> assignment;
    std::vector<Gaussian> candidate;
    for (int k = kMin; k <= kMax; ++k) {
        const int restarts = (k == 1) ? 1 : (automatic ? 2 : 3);
        double bestLogLikelihood = -std::numeric_limits<double>::max();
        std::vector<Gaussian> bestForK;
        for (int restart = 0; restart < restarts; ++restart) {
            kMeansAssign(s, n, k, rng, assignment);
            bool ok;
            const double logLikelihood = fitMixture(s, n, k, assignment, candidate, abort, ok);
            if (!ok) {
                error = "Cancelled";
                return false;
            }
            if (bestForK.empty() || logLikelihood > bestLogLikelihood) {
                bestLogLikelihood = logLikelihood;
                bestForK = candidate;
            }
        }
        const double bic = -2.0 * bestLogLikelihood + (10.0 * k - 1.0) * std::log((double) n);
        if (mix.empty() || bic < bestBic) {
            bestBic = bic;
            mix = bestForK;
        }
    }
    const int k = (int) mix.size();

    model.components.resize(k);
    for (int c = 0; c < k; ++c) {
        Component& component = model.components[c];
        for (int m = 0; m < NumScores; ++m) component.mean[m] = (float) mix[c].mean[m];
        component.invCov[0] = (float) mix[c].inv[0];
        component.invCov[1] = (float) mix[c].inv[1];
        component.invCov[2] = (float) mix[c].inv[2];
        component.invCov[3] = (float) mix[c].inv[4];
        component.invCov[4] = (float) mix[c].inv[5];
        component.invCov[5] = (float) mix[c].inv[8];
        component.logDet = (float) mix[c].logDet;
        component.unit = 0;
    }

    // Nearest component of each training spike, by the rule classify() uses (without its gates).
    scores.resize((size_t) n * NumScores);
    for (size_t i = 0; i < scores.size(); ++i) scores[i] = (float) s[i];
    std::vector<int> nearest(n);
    int componentCount[MaxComponents] = {};
    double componentPeak[MaxComponents] = {};
    for (int i = 0; i < n; ++i) {
        float distance;
        nearest[i] = nearestComponent(model, &scores[(size_t) i * NumScores], distance);
        ++componentCount[nearest[i]];
        componentPeak[nearest[i]] += data.features[(size_t) i * d + model.peakIndex];
    }

    // Group Gaussians into clusters. In automatic mode, Gaussians with no density valley between them are one
    // cluster (a bursting unit forms a streak that takes several Gaussians to describe).
    int group[MaxComponents];
    for (int c = 0; c < k; ++c) group[c] = c;
    if (automatic) {
        for (int a = 0; a < k; ++a) {
            for (int b = a + 1; b < k; ++b) {
                if (componentCount[a] == 0 || componentCount[b] == 0) continue;
                if (group[a] == group[b]) continue;
                if (!sameUnit(mix[a], mix[b], options.mergeValleyRatio)) continue;
                const int from = group[b];
                const int to = group[a];
                for (int c = 0; c < k; ++c) {
                    if (group[c] == from) group[c] = to;
                }
            }
        }
    }
    int groupCount[MaxComponents] = {};
    double groupPeak[MaxComponents] = {};
    for (int c = 0; c < k; ++c) {
        groupCount[group[c]] += componentCount[c];
        groupPeak[group[c]] += componentPeak[c];
    }
    for (int g = 0; g < k; ++g) {
        if (groupCount[g] > 0) groupPeak[g] /= groupCount[g];
    }

    // Decide which clusters are units.
    bool isUnit[MaxComponents] = {};
    for (int g = 0; g < k; ++g) {
        isUnit[g] = groupCount[g] >= (automatic ? std::max(options.minUnitSpikes, 1) : 1);
    }
    const double threshold = std::fabs((double) data.thresholdInSigma);
    if (automatic && options.hashToUnsorted && threshold > 0.0 && threshold < HashMaxThresholdSigma) {
        // Every cluster that hugs the threshold is background. (The background of small spikes often splits
        // into two or three clusters; calling only one of them background would report the others as units.)
        for (int g = 0; g < k; ++g) {
            if (isUnit[g] && std::fabs(groupPeak[g]) - threshold < HashMarginSigma) isUnit[g] = false;
        }
    }

    // Keep at most MaxUnits (those with the most spikes), numbered by decreasing peak amplitude.
    std::vector<int> unitGroups;
    for (int g = 0; g < k; ++g) {
        if (isUnit[g]) unitGroups.push_back(g);
    }
    std::sort(unitGroups.begin(), unitGroups.end(), [&groupCount](int a, int b) {
        return (groupCount[a] != groupCount[b]) ? groupCount[a] > groupCount[b] : a < b;
    });
    if ((int) unitGroups.size() > MaxUnits) unitGroups.resize(MaxUnits);
    std::sort(unitGroups.begin(), unitGroups.end(), [&groupPeak](int a, int b) {
        const double peakA = std::fabs(groupPeak[a]);
        const double peakB = std::fabs(groupPeak[b]);
        return (peakA != peakB) ? peakA > peakB : a < b;
    });
    int unitOfGroup[MaxComponents] = {};
    for (int u = 0; u < (int) unitGroups.size(); ++u) unitOfGroup[unitGroups[u]] = u + 1;
    for (int c = 0; c < k; ++c) model.components[c].unit = unitOfGroup[group[c]];
    model.numUnits = (int) unitGroups.size();

    // Final labels of the training spikes, and each unit's statistics from the spikes it actually receives.
    units.assign(n, 0);
    model.unitTemplates.assign((size_t) MaxUnits * d, 0.0F);
    std::vector<double> templateSums((size_t) MaxUnits * d, 0.0);
    double peakSums[MaxUnits] = {};
    int numUnsorted = 0;
    float unused[NumScores];
    for (int i = 0; i < n; ++i) {
        const float* feature = &data.features[(size_t) i * d];
        const int unit = classify(model, feature, unused);
        units[i] = (uint8_t) unit;
        if (unit == 0) {
            ++numUnsorted;
            continue;
        }
        ++model.unitCount[unit - 1];
        peakSums[unit - 1] += feature[model.peakIndex];
        double* sums = &templateSums[(size_t) (unit - 1) * d];
        for (int j = 0; j < d; ++j) sums[j] += feature[j];
    }
    for (int u = 0; u < MaxUnits; ++u) {
        model.unitUsed[u] = u < model.numUnits;
        if (model.unitCount[u] == 0) continue;
        model.unitPeak[u] = (float) (peakSums[u] / model.unitCount[u]);
        for (int j = 0; j < d; ++j) {
            model.unitTemplates[(size_t) u * d + j] = (float) (templateSums[(size_t) u * d + j] / model.unitCount[u]);
        }
    }
    model.trainingUnsortedFraction = (float) numUnsorted / (float) n;
    return true;
}

void matchUnitNumbers(Model& model, const Model& previous, std::vector<uint8_t>* units)
{
    if (model.dim != previous.dim || model.dim <= 0) return;
    if (model.unitTemplates.size() != (size_t) MaxUnits * model.dim) return;
    if (previous.unitTemplates.size() != (size_t) MaxUnits * model.dim) return;
    const int d = model.dim;

    // Similarity of two templates: 1 if identical, lower if they differ in shape or in amplitude.
    struct Pair { double similarity; int newUnit; int oldUnit; };
    std::vector<Pair> pairs;
    for (int u = 0; u < MaxUnits; ++u) {
        if (!model.unitUsed[u] || model.unitCount[u] == 0) continue;
        for (int v = 0; v < MaxUnits; ++v) {
            if (!previous.unitUsed[v] || previous.unitCount[v] == 0) continue;
            const float* a = &model.unitTemplates[(size_t) u * d];
            const float* b = &previous.unitTemplates[(size_t) v * d];
            double ab = 0.0, aa = 0.0, bb = 0.0;
            for (int j = 0; j < d; ++j) {
                ab += (double) a[j] * b[j];
                aa += (double) a[j] * a[j];
                bb += (double) b[j] * b[j];
            }
            if (aa + bb <= 0.0) continue;
            const double similarity = 2.0 * ab / (aa + bb);
            if (similarity >= UnitMatchSimilarity) pairs.push_back(Pair{similarity, u, v});
        }
    }
    std::sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) {
        if (a.similarity != b.similarity) return a.similarity > b.similarity;
        return (a.newUnit != b.newUnit) ? a.newUnit < b.newUnit : a.oldUnit < b.oldUnit;
    });

    int newNumber[MaxUnits];
    bool numberTaken[MaxUnits] = {};
    for (int u = 0; u < MaxUnits; ++u) newNumber[u] = -1;
    for (const Pair& pair : pairs) {
        if (newNumber[pair.newUnit] >= 0 || numberTaken[pair.oldUnit]) continue;
        newNumber[pair.newUnit] = pair.oldUnit;
        numberTaken[pair.oldUnit] = true;
    }
    // Units with no counterpart take the free numbers, lowest first, in their existing (amplitude) order.
    for (int u = 0; u < MaxUnits; ++u) {
        if (!model.unitUsed[u] || newNumber[u] >= 0) continue;
        for (int v = 0; v < MaxUnits; ++v) {
            if (numberTaken[v]) continue;
            newNumber[u] = v;
            numberTaken[v] = true;
            break;
        }
    }

    bool changed = false;
    for (int u = 0; u < MaxUnits; ++u) {
        if (model.unitUsed[u] && newNumber[u] != u) changed = true;
    }
    if (!changed) return;

    const Model old = model;
    for (int u = 0; u < MaxUnits; ++u) {
        model.unitUsed[u] = false;
        model.unitCount[u] = 0;
        model.unitPeak[u] = 0.0F;
    }
    std::fill(model.unitTemplates.begin(), model.unitTemplates.end(), 0.0F);
    for (int u = 0; u < MaxUnits; ++u) {
        if (!old.unitUsed[u]) continue;
        const int v = newNumber[u];
        model.unitUsed[v] = true;
        model.unitCount[v] = old.unitCount[u];
        model.unitPeak[v] = old.unitPeak[u];
        std::copy(old.unitTemplates.begin() + (size_t) u * d, old.unitTemplates.begin() + (size_t) (u + 1) * d,
                  model.unitTemplates.begin() + (size_t) v * d);
    }
    for (Component& component : model.components) {
        if (component.unit >= 1 && component.unit <= MaxUnits) component.unit = newNumber[component.unit - 1] + 1;
    }
    if (units) {
        for (uint8_t& unit : *units) {
            if (unit >= 1 && unit <= MaxUnits) unit = (uint8_t) (newNumber[unit - 1] + 1);
        }
    }
}

double typicalPeakAmplitude(const std::vector<float>& features, int numSpikes, int rowLength, int windowStart,
                            int windowLength, int peakIndex, double trimFraction)
{
    if (numSpikes <= 0 || windowLength <= 0 || rowLength <= 0 || windowStart < 0 || windowStart + windowLength > rowLength ||
            features.size() < (size_t) numSpikes * (size_t) rowLength) return 0.0;
    const int peak = std::min(std::max(peakIndex, 0), windowLength - 1);
    const int first = std::max(0, peak - 1);
    const int last = std::min(windowLength - 1, peak + 1);
    std::vector<float> amplitudes(numSpikes);
    for (int i = 0; i < numSpikes; ++i) {
        const float* window = features.data() + (size_t) i * rowLength + windowStart;
        float sum = 0.0F;
        for (int j = first; j <= last; ++j) sum += window[j];
        amplitudes[i] = sum / (float) (last - first + 1);
    }
    std::sort(amplitudes.begin(), amplitudes.end());
    const double fraction = std::min(std::max(trimFraction, 0.0), 0.45);
    const int trim = (int) (fraction * numSpikes);
    double total = 0.0;
    for (int i = trim; i < numSpikes - trim; ++i) total += amplitudes[i];
    return total / (double) (numSpikes - 2 * trim);
}

bool keepChannels(std::vector<float>& features, int numSpikes, int numChannels, int windowLength,
                  const std::vector<int>& kept)
{
    if (numSpikes < 0 || numChannels <= 0 || windowLength <= 0) return false;
    const size_t rowLength = (size_t) numChannels * (size_t) windowLength;
    if (features.size() < (size_t) numSpikes * rowLength) return false;
    for (size_t k = 0; k < kept.size(); ++k) {
        if (kept[k] < 0 || kept[k] >= numChannels) return false;
        if (k > 0 && kept[k] <= kept[k - 1]) return false;
    }

    // Every window moves towards the start of the buffer (or stays where it is), and windows are moved in
    // order, so nothing that is still needed gets overwritten.
    const size_t newRowLength = kept.size() * (size_t) windowLength;
    float* data = features.data();
    for (int i = 0; i < numSpikes; ++i) {
        const float* source = data + (size_t) i * rowLength;
        float* destination = data + (size_t) i * newRowLength;
        for (size_t k = 0; k < kept.size(); ++k) {
            const float* window = source + (size_t) kept[k] * windowLength;
            std::copy(window, window + windowLength, destination + k * (size_t) windowLength);
        }
    }
    features.resize((size_t) numSpikes * newRowLength);
    return true;
}

}
