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

#ifndef SPIKECLUSTERMATH_H
#define SPIKECLUSTERMATH_H

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

// Numerical core of the automatic unit sorter (see SpikeClusterStore): principal component analysis of spike
// waveforms to three components, a Gaussian mixture fitted in that space, and per-spike classification.
// This file uses no Qt and touches no acquisition data structures, so it can be compiled and tested alone.
//
// A "feature" is one spike's waveform window (several channels' windows concatenated, if neighbors are used),
// with every channel already divided by its noise standard deviation, so distances are in noise units.

namespace SpikeClusterMath {

const int NumScores = 3;       // Principal components kept.
const int MaxUnits = 4;        // Same as SpikeDiscriminator::NumUnits.
const int MaxComponents = 6;   // Gaussians in the mixture; a unit can be made of several.

struct FitOptions
{
    int fixedUnits = 0;            // 0 = find the number of units automatically; 1 ... MaxUnits = exactly that many.
    int minSpikes = 150;           // fit() fails with fewer training spikes.
    int minUnitSpikes = 15;        // Automatic mode: a cluster with fewer training spikes is left unsorted.
    double gateChi2 = 18.0;        // A spike farther than this (squared Mahalanobis distance) from every cluster is unsorted.
    double mergeValleyRatio = 0.5; // Automatic mode: two Gaussians are one unit unless the density between them
                                   // drops below this fraction of the lower of their two peaks.
    bool hashToUnsorted = true;    // Automatic mode: leave clusters hugging the detection threshold unsorted.
    uint32_t seed = 1;             // Fits are deterministic for a given seed.
};

struct TrainingSet
{
    int numSpikes = 0;
    int dim = 0;                   // Feature length.
    int peakIndex = 0;             // Index, within a feature, of the primary channel's sample at the spike peak.
    float thresholdInSigma = 0.0F; // Primary channel's detection threshold divided by its noise sigma (0 = unknown).
    std::vector<float> features;   // numSpikes x dim, row-major.
};

struct Component
{
    float mean[NumScores];
    float invCov[6];               // Inverse covariance, upper triangle: xx, xy, xz, yy, yz, zz.
    float logDet;                  // Log of the covariance determinant.
    int unit;                      // 1 ... MaxUnits, or 0 if spikes nearest this Gaussian are left unsorted.
};

struct Model
{
    int dim = 0;
    int peakIndex = 0;
    std::vector<float> mean;       // dim: mean training feature.
    std::vector<float> basis;      // NumScores x dim, row-major, orthonormal rows.
    std::vector<Component> components;
    float gateChi2 = 0.0F;
    float residualGate = 0.0F;     // Largest accepted squared distance of a feature from the principal subspace.

    int numUnits = 0;
    bool unitUsed[MaxUnits] = {};
    int unitCount[MaxUnits] = {};        // Training spikes assigned to each unit.
    float unitPeak[MaxUnits] = {};       // Mean peak of each unit, in noise sigmas (signed).
    std::vector<float> unitTemplates;    // MaxUnits x dim: mean training feature of each unit (zero if unused).
    float trainingUnsortedFraction = 0.0F;
};

// Fits a model to the training set. On success, scores (numSpikes x NumScores) and units (numSpikes; 0 = unsorted)
// describe the training spikes as classify() labels them. Units are numbered by decreasing peak amplitude.
// Returns false with an error message if the fit is not possible, or if *abort becomes true.
bool fit(const TrainingSet& data, const FitOptions& options, Model& model,
         std::vector<float>& scores, std::vector<uint8_t>& units, std::string& error,
         const std::atomic<bool>* abort = nullptr);

// Returns the unit (1 ... MaxUnits) of one feature of length model.dim, or 0 if it is unsorted.
// scores always receives the feature's principal component scores.
int classify(const Model& model, const float* feature, float scores[NumScores]);

// Renumbers the units of a newly fitted model so that units resembling those of the previous model keep their
// numbers (and so their colors). units, if given, holds labels from fit() and is renumbered the same way.
void matchUnitNumbers(Model& model, const Model& previous, std::vector<uint8_t>* units);

// For choosing neighbor channels: the typical amplitude (signed, in the units of the features) of one channel at
// the time of the spike peak. features holds numSpikes rows of rowLength values; the channel's window of
// windowLength samples starts at windowStart in each row, and the spikes peak at peakIndex of a window. The
// value at the peak is averaged with the samples next to it (a spike may peak slightly earlier or later on
// another site), and then over the spikes, leaving out the fraction trimFraction of them at each extreme.
// On a channel that does not pick up the spikes the result is close to zero, because noise averages out; the
// trimming keeps occasional large events that all channels share (artifacts) from making every channel look
// like a neighbor.
double typicalPeakAmplitude(const std::vector<float>& features, int numSpikes, int rowLength, int windowStart,
                            int windowLength, int peakIndex, double trimFraction);

// Removes channels from a multi-channel feature set, in place. features holds numSpikes rows of numChannels
// windows of windowLength values each; afterwards every row holds only the windows of the channels listed in
// kept (channel indices in ascending order), and features has been shortened to match. Returns false, changing
// nothing, if the arguments do not fit together.
bool keepChannels(std::vector<float>& features, int numSpikes, int numChannels, int windowLength,
                  const std::vector<int>& kept);

}

#endif // SPIKECLUSTERMATH_H
