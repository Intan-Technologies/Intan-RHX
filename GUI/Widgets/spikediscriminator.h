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

#ifndef SPIKEDISCRIMINATOR_H
#define SPIKEDISCRIMINATOR_H

#include <QObject>
#include <QColor>
#include <QString>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

class WaveformFifo;
class SystemState;
class SpikeClusterStore;
class QComboBox;
class QIcon;

// Voltage/time window ("box") unit discriminator. It is used only by the Spike Scope, ISI, and PSTH tools to sort
// detected spikes into units for display and analysis. It never changes detected spikes, the spike raster, audio,
// TCP output, or saved recordings. Box definitions are kept in memory only (per channel, for this session).
// The automatic unit sorter (SpikeClusterStore) is an alternative that produces the same unit numbers and colors.

struct DiscriminatorBox
{
    double tMin;  // Time (ms) relative to the threshold crossing; tMin <= tMax.
    double tMax;
    double vMin;  // Voltage (uV); vMin <= vMax.
    double vMax;
};

struct SpikeDiscriminator
{
    static constexpr int NumUnits = 4;

    // Spike categories used by ISI and PSTH: all non-artifact spikes, one of the units, or unsorted (no unit).
    static constexpr int AllSpikesCategory = 0;     // Categories 1 ... NumUnits are the units.
    static constexpr int UnsortedCategory = NumUnits + 1;
    static constexpr int NumCategories = NumUnits + 2;

    // Spikes are classified using this snippet of the highpass-filtered signal around the detection sample
    // (the same snippet the Spike Scope plots).
    static constexpr int SamplesPreDetect = 300;
    static constexpr int SamplesPostDetect = 600;

    std::vector<DiscriminatorBox> boxes[NumUnits];  // boxes[u - 1] defines unit u.

    bool isActive() const;  // True if any unit has at least one box.

    // Returns the lowest unit number u (1 ... NumUnits) whose boxes are all entered by the snippet, or 0 if
    // there is none. Sample i of the snippet is at time t0Msec + i * tStepMsec, and consecutive samples are
    // joined by straight lines, so a box narrower than the sample spacing can still be entered.
    int classify(const std::vector<float>& snippet, double t0Msec, double tStepMsec) const;

    static QColor unitColor(int unit);           // unit = 1 ... NumUnits
    static QColor categoryColor(int category);   // Unit color; white for unsorted and all spikes.
    static QString categoryName(int category);   // "All Spikes", "Unit 1" ... "Unit 4", "Unsorted"
    static QIcon swatchIcon(const QColor& color);
    static void setupCategoryComboBox(QComboBox* comboBox);  // Items in category order, with color swatches.
};

// Per-channel unit definitions shared by the Spike Scope (which edits them) and the ISI and PSTH tools: the box
// discriminators, and the automatic unit sorter (SpikeClusterStore). A channel that has an automatic model is
// sorted by that model; otherwise it is sorted by its boxes, if it has any. Both are display-only.
class SpikeDiscriminatorStore : public QObject
{
    Q_OBJECT
public:
    explicit SpikeDiscriminatorStore(SystemState* state, QObject *parent = nullptr);

    SpikeDiscriminator& discriminator(const std::string& channelName) { return discriminators[channelName]; }
    SpikeClusterStore* clusters() const { return clusterStore; }

    // Call when an edit of a channel's boxes is complete (not on every step of a mouse drag).
    void notifyBoxesChanged(const std::string& channelName) { emit unitsChanged(QString::fromStdString(channelName)); }

signals:
    // The way a channel's spikes are sorted into units changed: its boxes were edited, or its automatic model was
    // created, replaced, or removed. Statistics accumulated per unit for that channel are no longer comparable.
    void unitsChanged(const QString& channelName);

private:
    std::map<std::string, SpikeDiscriminator> discriminators;
    SpikeClusterStore* clusterStore;
};

// Assigns the detected spikes of one channel to categories, for ISI and PSTH. A spike can be classified only once
// SamplesPostDetect samples after it have been read, so results lag the newest data by that many samples.
// Call classifyNextWindow() once for every display-reader block (WaveformFifo::ReaderDisplay). It returns the
// range [tBegin, tEnd) of sample indices (relative to that block, as WaveformFifo uses them) whose spikes are now
// classified; successive ranges are contiguous. After reset(), the next range starts at the next block's first sample.
class SpikeCategoryClassifier
{
public:
    SpikeCategoryClassifier();
    void reset();

    // categories[t - tBegin], for t in [tBegin, tEnd): 0 = no spike or a likely artifact, 1 ... NumUnits = unit,
    // UnsortedCategory = spike assigned to no unit (always, if the channel has neither an automatic model nor
    // boxes). Returns false (with all categories 0) if the channel's spike raster is not available.
    bool classifyNextWindow(WaveformFifo* waveformFifo, const std::string& channelName,
                            SpikeDiscriminatorStore* store, double tStepMsec, int numSamples,
                            int& tBegin, int& tEnd, std::vector<uint8_t>& categories);

private:
    int64_t blockStart;   // Absolute index of the first sample of the next block.
    int64_t nextSample;   // Absolute index of the first sample not yet classified.
    bool started;         // False until the first block after reset().
    std::vector<float> snippet;
};

#endif // SPIKEDISCRIMINATOR_H
