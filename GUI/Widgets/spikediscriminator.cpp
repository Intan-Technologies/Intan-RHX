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
#include <QtGlobal>
#include <QComboBox>
#include <QIcon>
#include <QPixmap>
#include "waveformfifo.h"
#include "spikeclusterstore.h"
#include "spikediscriminator.h"

// True if the snippet, with consecutive samples joined by straight lines, has at least one point inside the box.
static bool snippetEntersBox(const std::vector<float>& snippet, double t0Msec, double tStepMsec,
                             const DiscriminatorBox& box)
{
    const int n = (int) snippet.size();
    if (n == 0 || tStepMsec <= 0.0) return false;
    if (n == 1) {
        return t0Msec >= box.tMin && t0Msec <= box.tMax && snippet[0] >= box.vMin && snippet[0] <= box.vMax;
    }

    // Segment k joins samples k and k + 1. Only segments overlapping [tMin, tMax] in time can enter the box.
    const double lastSegment = (double) (n - 2);
    const int kFirst = (int) qBound(0.0, std::floor((box.tMin - t0Msec) / tStepMsec), lastSegment);
    const int kLast = (int) qBound(0.0, std::floor((box.tMax - t0Msec) / tStepMsec), lastSegment);
    for (int k = kFirst; k <= kLast; ++k) {
        const double tk = t0Msec + k * tStepMsec;
        // Part of segment k inside [tMin, tMax], as fractions sA ... sB of the segment.
        const double sA = std::max(0.0, (box.tMin - tk) / tStepMsec);
        const double sB = std::min(1.0, (box.tMax - tk) / tStepMsec);
        if (sA > sB) continue;
        const double v0 = snippet[k];
        const double v1 = snippet[k + 1];
        const double vA = v0 + (v1 - v0) * sA;
        const double vB = v0 + (v1 - v0) * sB;
        // Voltage is linear along the segment, so that part covers exactly [min(vA, vB), max(vA, vB)].
        if (std::max(vA, vB) >= box.vMin && std::min(vA, vB) <= box.vMax) return true;
    }
    return false;
}

bool SpikeDiscriminator::isActive() const
{
    for (int u = 0; u < NumUnits; ++u) {
        if (!boxes[u].empty()) return true;
    }
    return false;
}

int SpikeDiscriminator::classify(const std::vector<float>& snippet, double t0Msec, double tStepMsec) const
{
    for (int u = 0; u < NumUnits; ++u) {
        if (boxes[u].empty()) continue;
        bool entersAll = true;
        for (const DiscriminatorBox& box : boxes[u]) {
            if (!snippetEntersBox(snippet, t0Msec, tStepMsec, box)) {
                entersAll = false;
                break;
            }
        }
        if (entersAll) return u + 1;
    }
    return 0;
}

QColor SpikeDiscriminator::unitColor(int unit)
{
    switch (unit) {
    case 1: return QColor(255, 255, 0);    // Yellow
    case 2: return QColor(0, 255, 0);      // Green
    case 3: return QColor(0, 255, 255);    // Cyan
    case 4: return QColor(255, 0, 255);    // Magenta
    default: return QColor(128, 128, 128);
    }
}

QColor SpikeDiscriminator::categoryColor(int category)
{
    if (category >= 1 && category <= NumUnits) return unitColor(category);
    return QColor(255, 255, 255);
}

QIcon SpikeDiscriminator::swatchIcon(const QColor& color)
{
    QPixmap pixmap(12, 12);
    pixmap.fill(color);
    return QIcon(pixmap);
}

void SpikeDiscriminator::setupCategoryComboBox(QComboBox* comboBox)
{
    comboBox->clear();
    for (int category = 0; category < NumCategories; ++category) {
        if (category >= 1 && category <= NumUnits) {
            comboBox->addItem(swatchIcon(unitColor(category)), categoryName(category));
        } else {
            comboBox->addItem(categoryName(category));
        }
    }
    comboBox->setCurrentIndex(AllSpikesCategory);
}

QString SpikeDiscriminator::categoryName(int category)
{
    if (category == AllSpikesCategory) return QObject::tr("All Spikes");
    if (category == UnsortedCategory) return QObject::tr("Unsorted");
    return QObject::tr("Unit ") + QString::number(category);
}

SpikeDiscriminatorStore::SpikeDiscriminatorStore(SystemState* state, QObject *parent) :
    QObject(parent),
    clusterStore(nullptr)
{
    clusterStore = new SpikeClusterStore(state, this);
    connect(clusterStore, SIGNAL(unitsChanged(QString)), this, SIGNAL(unitsChanged(QString)));
}

SpikeCategoryClassifier::SpikeCategoryClassifier() :
    blockStart(0),
    nextSample(0),
    started(false)
{
}

void SpikeCategoryClassifier::reset()
{
    started = false;
}

bool SpikeCategoryClassifier::classifyNextWindow(WaveformFifo* waveformFifo, const std::string& channelName,
                                                 SpikeDiscriminatorStore* store, double tStepMsec,
                                                 int numSamples, int& tBegin, int& tEnd,
                                                 std::vector<uint8_t>& categories)
{
    const SpikeDiscriminator& discriminator = store->discriminator(channelName);
    const int64_t thisBlockStart = blockStart;
    blockStart += numSamples;
    if (!started) {
        nextSample = thisBlockStart;
        started = true;
    }
    const int numWordsInMemory = waveformFifo->numWordsInMemory(WaveformFifo::ReaderDisplay);

    // Continue where the previous window ended (limited to data still in memory), up to the last sample that has
    // SamplesPostDetect samples after it in this block.
    tBegin = (int) std::max<int64_t>(nextSample - thisBlockStart, -numWordsInMemory);
    tEnd = std::max(tBegin, numSamples - SpikeDiscriminator::SamplesPostDetect);
    nextSample = thisBlockStart + tEnd;
    categories.assign(tEnd - tBegin, 0);

    if (!waveformFifo->gpuWaveformPresent(channelName + "|SPK")) return false;
    uint16_t* spikeRaster = waveformFifo->getDigitalWaveformPointer(channelName + "|SPK");
    if (!spikeRaster) return false;

    // An automatic model, if the channel has one, is used instead of its boxes.
    SpikeClusterStore* clusterStore = store->clusters();
    SpikeClusterStore::ChannelReader clusterReader;
    const bool useModel = clusterStore->beginRead(channelName, waveformFifo, clusterReader);

    bool useBoxes = !useModel && discriminator.isActive() && waveformFifo->gpuWaveformPresent(channelName + "|HIGH");
    GpuWaveformAddress waveformAddress{};
    if (useBoxes) {
        waveformAddress = waveformFifo->getGpuWaveformAddress(channelName + "|HIGH");
        if (waveformAddress.waveformIndex < 0) useBoxes = false;
    }

    for (int t = tBegin; t < tEnd; ++t) {
        uint16_t spikeId = waveformFifo->getDigitalData(WaveformFifo::ReaderDisplay, spikeRaster, t);
        if (spikeId == SpikeIdNoSpike || (spikeId & SpikeIdLikelyArtifact)) continue;
        int category = SpikeDiscriminator::UnsortedCategory;
        if (useModel) {
            // The window ends SamplesPostDetect before the end of the block, which is more than the model needs.
            float scores[SpikeClusterMath::NumScores];
            const int unit = clusterStore->classifyAt(clusterReader, waveformFifo, t, numSamples, scores);
            if (unit > 0) category = unit;
        } else if (useBoxes) {
            // Same snippet as the Spike Scope. Only shortly after memory starts filling is its beginning unavailable;
            // then the snippet starts later, and boxes over the missing part cannot be entered.
            const int first = std::max(t - SpikeDiscriminator::SamplesPreDetect, -numWordsInMemory);
            const int end = t + SpikeDiscriminator::SamplesPostDetect;  // <= numSamples, since t < tEnd.
            snippet.resize(end - first);
            for (int i = first; i < end; ++i) {
                snippet[i - first] = waveformFifo->getGpuAmplifierData(WaveformFifo::ReaderDisplay, waveformAddress, i);
            }
            const int unit = discriminator.classify(snippet, (first - t) * tStepMsec, tStepMsec);
            if (unit > 0) category = unit;
        }
        categories[t - tBegin] = (uint8_t) category;
    }
    return true;
}
