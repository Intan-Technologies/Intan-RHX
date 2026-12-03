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

#include <QPainter>
#include <algorithm>
#include <cmath>
#include "waveformdisplaymanager.h"
#include "channel.h"
#include "spikediscriminator.h"
#include "spikeclusterstore.h"

// Time that sorting the spikes of raster ticks into units may take per display refresh: a fraction of the duration
// of the data in one refresh while running (so that the display loop cannot fall behind because of it), more when
// stopped. Spikes beyond this budget are drawn in the plain channel color.
static const double RasterUnitBudgetFraction = 0.02;
static const double RasterUnitMinBudgetMsec = 0.1;
static const double RasterUnitMaxBudgetMsec = 1.0;
static const double RasterUnitStoppedBudgetMsec = 20.0;

static_assert(SpikeDiscriminator::NumUnits == 4 && SpikeClusterMath::MaxUnits == SpikeDiscriminator::NumUnits,
              "The raster unit flags (WaveformDisplayManager::RasterUnit...) assume four units");

WaveformDisplayManager::WaveformDisplayManager(SystemState* state_, int maxWidthInPixels_, int numRefreshZones_) :
    needsFullRedraw(true),
    needsFullReset(true),
    numColumns(0),
    state(state_),
    finishedRedraws(0),
    finishedResets(0),
    maxWidthInPixels(maxWidthInPixels_),
    numRefreshZones(numRefreshZones_),
    clusterStore(nullptr),
    rasterUnitValidEnd(0),
    rasterUnitBudgetNsec(0),
    rasterUnitUsedNsec(0),
    rasterUnitCounter(0),
    rasterUnitBudgetExhausted(false),
    rasterDrawnCountdown(0)
{
    sampleRate = state->sampleRate->getNumericValue();
    tScaleInMsec = (int) state->tScale->getNumericValue();

    oldDataPresent = false;
    sweepFirstTime = true;
    validDataIndex = 0;

    calculateParameters();
}

WaveformDisplayManager::~WaveformDisplayManager()
{
    if (!data.empty()) {
        std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.begin();
        while (it != data.end()) {
            delete it->second;
            ++it;
        }
    }
}

void WaveformDisplayManager::calculateParameters()
{
    zoneWidthInPixels = floor((double)maxWidthInPixels / (double)numRefreshZones);
    widthInPixels = numRefreshZones * zoneWidthInPixels;
    samplesPerZone = round(sampleRate * ((double)tScaleInMsec / 1000.0) / (double)numRefreshZones);
    pixelsPerSample = (float)zoneWidthInPixels / (float)samplesPerZone;
    useVerticalLines = pixelsPerSample < 1.0F;
    length = useVerticalLines ? widthInPixels : (samplesPerZone * numRefreshZones);
    zoneLength = length / numRefreshZones;
    resetAll();

//    cout << EndOfLine;
//    cout << "WaveformDisplayManager::calculateParameters:" << EndOfLine;
//    cout << "   zone width in pixels = " << zoneWidthInPixels << EndOfLine;
//    cout << "   width in pixels = " << widthInPixels << EndOfLine;
//    cout << "   samples per zone = " << samplesPerZone << EndOfLine;
//    cout << "   pixels per sample = " << pixelsPerSample << EndOfLine;
//    cout << "   use vertical lines = " << useVerticalLines << EndOfLine;
//    cout << "   length = " << length << EndOfLine;
//    cout << EndOfLine;
}

bool WaveformDisplayManager::addWaveform(const QString& waveName, bool isStim, bool isRaster)
{
    std::string name = waveName.toStdString();
    if (data.find(name) != data.end()) return false;  // No repeats!  Do not read from the Waveform FIFO twice!

    WaveformDisplayDataStore* ds = new WaveformDisplayDataStore;
    ds->isRaster = isRaster;
    if (isRaster) ds->channelName = waveName.section('|', 0, 0).toStdString();
    ds->hasStimFlags = (isStim && !isRaster) && !state->testMode->getValue();
    QString filterText = waveName.section('|', 1, 1);
    if (filterText == "WIDE") ds->yScaleType = WidebandYScale;
    else if (filterText == "LOW") ds->yScaleType = LowpassYScale;
    else if (filterText == "HIGH") ds->yScaleType = HighpassYScale;
    else if (filterText == "SPK") ds->yScaleType = RasterYScale;
    else if (filterText == "DC") ds->yScaleType = DCYScale;
    else if (waveName.mid(1,4) == "-AUX") ds->yScaleType = AuxInputYScale;
    else if (waveName.mid(1,4) == "-VDD") ds->yScaleType = SupplyVoltageYScale;
    else if (waveName.left(7) == "ANALOG-") ds->yScaleType = AnalogIOYScale;
    else if (waveName.left(8) == "DIGITAL-") {
        ds->yScaleType = DigitalIOYScale;
        ds->isDigital = !isRaster;
    } else {
        ds->yScaleType = UnknownYScale;
        std::cout << "Warning: Unknown Y Scale for waveform " << name << '\n';
    }

    data[name] = ds;
    reset(ds);
    return true;
}

bool WaveformDisplayManager::removeWaveform(const QString& waveName)
{
    std::string name = waveName.toStdString();
    if (data.find(name) == data.end()) return false;
    delete data.at(name);
    data.erase(name);
    return true;
}

// Call this method before prepForLoadingNewData() or prepForLoadingOldData() to have spike raster ticks colored by
// automatic unit in the load that follows. See the header for the parameters.
void WaveformDisplayManager::beginRasterUnitLoad(SpikeClusterStore* store, int validEnd)
{
    clusterStore = nullptr;
    rasterUnitValidEnd = 0;
    if (rasterDrawnCountdown > 0) --rasterDrawnCountdown;
    // Sort spikes only if there is something to sort them with, and a raster on screen to show the result.
    if (!store || !store->anyModels() || !store->colorRasters() || rasterDrawnCountdown <= 0) return;

    clusterStore = store;
    rasterUnitValidEnd = std::max(validEnd, 0);
    double budgetMsec = RasterUnitStoppedBudgetMsec;
    if (validEnd > 0) {
        budgetMsec = RasterUnitBudgetFraction * 1000.0 * (double) samplesPerZone / sampleRate;
        budgetMsec = std::min(std::max(budgetMsec, RasterUnitMinBudgetMsec), RasterUnitMaxBudgetMsec);
    }
    rasterUnitBudgetNsec = (qint64) (budgetMsec * 1.0e6);
    rasterUnitUsedNsec = 0;
    rasterUnitCounter = 0;
    rasterUnitBudgetExhausted = false;
}

// The automatic units of a channel were created, replaced, or removed (or, with an empty name, the unit colors of
// all rasters are to be redone). Call this from outside the load functions.
void WaveformDisplayManager::rasterUnitsChanged(const QString& channelName)
{
    // While running normally, a raster that is out of date is loaded again, from the waveform FIFO's memory, at
    // the next refresh. Otherwise (stopped, or waiting for a display trigger) nothing would load it soon, so
    // its ticks just go back to the channel color until the display is next loaded.
    const bool reload = state->running && !state->sweeping && !state->triggerModeDisplay->getValue();

    if (!channelName.isEmpty()) {
        std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.find(channelName.toStdString() + "|SPK");
        if (it == data.end() || !it->second || !it->second->isRaster) return;
        clearRasterUnits(it->second);
        if (reload) it->second->isOutOfDate = true;
        return;
    }
    for (std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.begin(); it != data.end(); ++it) {
        WaveformDisplayDataStore* ds = it->second;
        if (!ds || !ds->isRaster) continue;
        clearRasterUnits(ds);
        if (reload) ds->isOutOfDate = true;
    }
}

void WaveformDisplayManager::clearRasterUnits(WaveformDisplayDataStore* ds) const
{
    if (ds->unitMaskActive) std::fill(ds->unitMask.begin(), ds->unitMask.end(), (uint8_t) 0);
    ds->unitMaskActive = false;
    ds->unitTailPending = false;
}

// Call this method before calling loadNewData() on waveforms.
void WaveformDisplayManager::prepForLoadingNewData()
{
    if (state->rollMode->getValue()) {  // Roll mode
        validDataIndex -= zoneLength;
        if (validDataIndex < 0) validDataIndex = 0;
    } else {  // Sweep mode
        validDataIndex += zoneLength;
        if (validDataIndex > length) {
            validDataIndex = zoneLength;
            sweepFirstTime = false;
        }
    }

    // Mark all WaveformDisplayDataStore objects with hasAlreadyLoaded = false.
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.begin();
    while (it != data.end()) {
        it->second->hasAlreadyLoaded = false;
        ++it;
    }
}

// Call this method before calling loadOldData() on waveforms.
void WaveformDisplayManager::prepForLoadingOldData(int startTime)
{
    sweepFirstTime = true;
    if (-startTime > samplesPerZone * numRefreshZones) {
        validDataIndex = length;
    } else {
        validDataIndex = zoneLength * floor(-startTime / samplesPerZone);
    }

    // Mark all WaveformDisplayDataStore objects with hasAlreadyLoaded = false.
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.begin();
    while (it != data.end()) {
        it->second->hasAlreadyLoaded = false;
        ++it;
    }
}

void WaveformDisplayManager::prepForLoadingDataDirect()
{
    validDataIndex = 0;
    sweepFirstTime = false;

    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.begin();
    while (it != data.end()) {
        it->second->hasAlreadyLoaded = false;
        ++it;
    }
}

// Call this method after calling loadNewData() on waveforms, and before calling draw().
YScaleUsed WaveformDisplayManager::finishLoading()
{
    clusterStore = nullptr;  // Used only between beginRasterUnitLoad() and here.
    oldDataPresent = true;
    YScaleUsed yScaleUsed;

    // If WaveformDisplayDataStore object has not loaded new data, mark it as out of date
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.begin();
    while (it != data.end()) {
        if (!(it->second->hasAlreadyLoaded)) {
            it->second->isOutOfDate = true;
        } else {
            YScaleType yScaleType = it->second->yScaleType;
            if (yScaleType == WidebandYScale) yScaleUsed.widepassYScaleUsed = true;
            else if (yScaleType == LowpassYScale) yScaleUsed.lowpassYScaleUsed = true;
            else if (yScaleType == HighpassYScale) yScaleUsed.highpassYScaleUsed = true;
            else if (yScaleType == AuxInputYScale) yScaleUsed.auxInputYScaleUsed = true;
            else if (yScaleType == AnalogIOYScale) yScaleUsed.analogIOYScaleUsed = true;
            else if (yScaleType == DCYScale) yScaleUsed.dcYScaleUsed = true;
        }
        ++it;
    }
    return yScaleUsed;
}

void WaveformDisplayManager::loadNewData(const WaveformFifo* waveformFifo, const QString& waveName) const
{
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.find(waveName.toStdString());
    if (it == data.end()) {
        std::cout << "WaveformDisplayManager::loadNewData: Could not find waveName " << waveName.toStdString() << '\n';
        return;
    }
    WaveformDisplayDataStore* ds = it->second;
    if (!ds) return;

    if (ds->hasAlreadyLoaded) return;   // Don't load the same data twice.

    if (ds->isOutOfDate) {  // If display data is out of date, load old data from waveform FIFO to catch up.
        int displayStartPos, displayEndPos, startTime;
        if (state->rollMode->getValue()) {  // Roll mode
            displayStartPos = std::max(zoneLength, validDataIndex + zoneLength);  // No need to load first display zone; we just shift it away.
            displayStartPos = std::min(displayStartPos, length);
            displayEndPos = length;
            if (useVerticalLines) {
                startTime = -(displayEndPos - displayStartPos) * samplesPerZone / zoneWidthInPixels;
            } else {
                startTime = -(displayEndPos - displayStartPos);
            }
            loadDataSegment(waveformFifo, waveName, ds, displayStartPos, displayEndPos, startTime);
        } else {  // Sweep mode
            displayStartPos = 0;
            displayEndPos = std::max(0, validDataIndex - zoneLength);
            startTime = -displayEndPos * samplesPerZone / zoneWidthInPixels;
            loadDataSegment(waveformFifo, waveName, ds, displayStartPos, displayEndPos, startTime);
            if (!sweepFirstTime) {
                displayStartPos = displayEndPos;
                displayEndPos = length;
                if (useVerticalLines) {
                    startTime -= (displayEndPos - displayStartPos) * samplesPerZone / zoneWidthInPixels;
                } else {
                    startTime -= (displayEndPos - displayStartPos);
                }
                loadDataSegment(waveformFifo, waveName, ds, displayStartPos, displayEndPos, startTime);
            }
        }
        ds->isOutOfDate = false;
        ds->unitTailPending = false;  // The spikes of the reloaded part have all been sorted (see loadRasterUnitSegment()).
    }

    if (state->rollMode->getValue()) {  // Roll mode
        // Shift old data to the left.
        if (numRefreshZones > 1) {
            if (ds->isRaster) {
                for (int i = validDataIndex; i < length - zoneLength; ++i) {
                    ds->rasterData[i] = ds->rasterData[i + zoneLength];
                }
                if (ds->unitMaskActive) {
                    for (int i = validDataIndex; i < length - zoneLength; ++i) {
                        ds->unitMask[i] = ds->unitMask[i + zoneLength];
                    }
                }
            } else {
                if (useVerticalLines) {
                    // TODO: Using .data() to get pointer may speed things up a little bit.  Try again, and in more places?
                    // MinMax<float>* directData = ds->yMinMaxData.data();
                    for (int x = validDataIndex; x < length - zoneLength; ++x) {
                        // directData[x] = directData[x + zoneLength];
                        ds->yMinMaxData[x] = ds->yMinMaxData[x + zoneLength];
                    }
                } else {
                    for (int i = validDataIndex; i < length - zoneLength; ++i) {
                        ds->yData[i] = ds->yData[i + zoneLength];
                    }
                }
                if (ds->hasStimFlags) {
                    for (int i = validDataIndex; i < length - zoneLength; ++i) {
                        ds->stimFlags[i] = ds->stimFlags[i + zoneLength];
                    }
                }
                if (ds->isDigital) {
                    for (int i = validDataIndex; i < length - zoneLength; ++i) {
                        ds->edgeFlags[i] = ds->edgeFlags[i + zoneLength];
                    }
                }
            }
        }

        if (ds->unitTailPending) resolveRasterUnitTail(waveformFifo, ds);

        // Now, load new data.
        loadDataSegment(waveformFifo, waveName, ds, length - zoneLength, length, 0, true);
    } else {  // Sweep mode
        if (ds->unitTailPending) resolveRasterUnitTail(waveformFifo, ds);

        // Load new data.
        loadDataSegment(waveformFifo, waveName, ds, validDataIndex - zoneLength, validDataIndex, 0, true);
    }
    ds->hasAlreadyLoaded = true;
}

void WaveformDisplayManager::loadOldData(const WaveformFifo* waveformFifo, const QString& waveName, int startTime) const
{
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.find(waveName.toStdString());
    if (it == data.end()) {
        std::cout << "WaveformDisplayManager::loadOldData: Could not find waveName " << waveName.toStdString() << '\n';
        return;
    }
    WaveformDisplayDataStore* ds = it->second;
    if (!ds) return;

    if (ds->hasAlreadyLoaded) return;   // Don't load the same data twice.


    loadDataSegment(waveformFifo, waveName, ds, 0, validDataIndex, startTime);
    ds->isOutOfDate = false;
    ds->unitTailPending = false;  // This is not the newest zone of a running display: nothing is sorted later.
    ds->hasAlreadyLoaded = true;
}

void WaveformDisplayManager::loadDataDirect(QVector<double> &ampData, const QString& waveName)
{
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.find(waveName.toStdString());
    if (it == data.end()) {
        std::cout << "WaveformDisplayManager::loadDataDirect: Could not find waveName " << waveName.toStdString() << '\n';
    }
    WaveformDisplayDataStore* ds = it->second;
    if (!ds) return;

    loadDataSegmentDirect(ampData, ds); // data, datastore
    ds->hasAlreadyLoaded = true;
}

void WaveformDisplayManager::loadDataSegmentDirect(QVector<double> &ampData, WaveformDisplayDataStore* ds)
{
    int displaySpan = widthInPixels;
    int startTime = 0;
    int displayStartPos = 0;
    int displayEndPos = displaySpan;

    if (useVerticalLines) { // Samples per pixel > 1
        int sampleSpan = (displaySpan / zoneWidthInPixels) * samplesPerZone;
        int pixelsToGo = displaySpan;
        int samplesToGo = sampleSpan;
        int timeIndex = startTime;

        MinMax<float> y;
        // Always assume old data not present
        y.swap();

        for (int x = displayStartPos; x < displayEndPos; ++x) {
            y.swap();
            int samples = round((double)samplesToGo / (double)pixelsToGo);
            getMinMaxData(y, ampData, timeIndex, samples);
            ds->yMinMaxData[x] = y;
            timeIndex += samples;
            samplesToGo -= samples;
            --pixelsToGo;
        }
    }

    else { // Samples per pixel <= 1
        // NOTE: This shouldn't happen for a decently high sample rate and reasonably sized screen. However,
        // if there is a need to implement this, mimic 'waveformFifo->copyAnalogData(WaveformFifo::ReaderDisplay, &ds->yData[displayStartPos], waveform, startTime, displaySpan);'
        QMessageBox::critical(nullptr, "Plotting Test Waveforms Error", "Software unable to plot for the sample rate " +
                              state->sampleRate->getValue() + " with a pixels per sample of: " + QString::number(pixelsPerSample) + ". " +
                              "This should be avoidable by resizing the ControlWindow to be less wide.");
        //copyToDsDirect(ampData, &ds->yData[displayStartPos], startTime, displaySpan);
    }
}

void WaveformDisplayManager::getMinMaxData(MinMax<float> &init, QVector<double> &ampData, int timeIndex, int samples) const
{
    for (int i = timeIndex; i < timeIndex + samples; ++i) {
        init.update(ampData[i]);
    }
}

void WaveformDisplayManager::loadDataSegment(const WaveformFifo* waveformFifo, const QString& waveName,
                                             WaveformDisplayDataStore* ds, int displayStartPos, int displayEndPos,
                                             int startTime, bool newestZone) const
{
    int displaySpan = displayEndPos - displayStartPos;
    // Note: displaySpan should be an integer multiple of zoneWidthInPixels if useVerticalLines is true.
    //       displaySpan should be an integer multiple of zoneLength if useVerticalLines is false.

    if (displaySpan == 0) return;

    bool gpuMode = false;
    GpuWaveformAddress gpuWaveformAddress;
    float* waveform = nullptr;
    uint16_t* rasterData = nullptr;
    uint16_t* stimFlags = nullptr;

    if (ds->isRaster) {
        rasterData = waveformFifo->getDigitalWaveformPointer(waveName.toStdString());
    } else {
        gpuWaveformAddress = waveformFifo->getGpuWaveformAddress(waveName.toStdString());
        if (gpuWaveformAddress.waveformIndex >= 0) {
            gpuMode = true;
        } else {
            waveform = waveformFifo->getAnalogWaveformPointer(waveName.toStdString());
        }
        if (ds->hasStimFlags) {
            stimFlags = waveformFifo->getDigitalWaveformPointer(waveName.section('|', 0, 0).toStdString() + "|STIM");
        }
    }

    if (useVerticalLines) {  // Samples per pixel > 1
        int sampleSpan = (displaySpan / zoneWidthInPixels) * samplesPerZone;
        int pixelsToGo = displaySpan;
        int samplesToGo = sampleSpan;
        int timeIndex = startTime;

        if (ds->isRaster) {
            for (int x = displayStartPos; x < displayEndPos; ++x) {
                int samples = round((double)samplesToGo / (double)pixelsToGo);
                ds->rasterData[x] = waveformFifo->getRasterData(WaveformFifo::ReaderDisplay, rasterData, timeIndex, samples);
                timeIndex += samples;
                samplesToGo -= samples;
                --pixelsToGo;
            }
        } else {
            MinMax<float> y;
            if (oldDataPresent && startTime == 0) {
                int lastIndex = displayStartPos - 1;
                if (lastIndex < 0) lastIndex = length - 1;
                y = ds->yMinMaxData[lastIndex];
            } else {
                y.swap();
            }

            for (int x = displayStartPos; x < displayEndPos; ++x) {
                y.swap();
                int samples = round((double)samplesToGo / (double)pixelsToGo);
                if (gpuMode) {
                    waveformFifo->getMinMaxGpuAmplifierData(y, WaveformFifo::ReaderDisplay, gpuWaveformAddress, timeIndex, samples);
                } else {
                    waveformFifo->getMinMaxData(y, WaveformFifo::ReaderDisplay, waveform, timeIndex, samples);
                }
                ds->yMinMaxData[x] = y;
                if (ds->hasStimFlags) {
                    ds->stimFlags[x] = waveformFifo->getStimData(WaveformFifo::ReaderDisplay, stimFlags, timeIndex, samples);
                }
                timeIndex += samples;
                samplesToGo -= samples;
                --pixelsToGo;
            }
        }
    } else {  // Samples per pixel <= 1
        if (ds->isRaster) {
            waveformFifo->copyDigitalData(WaveformFifo::ReaderDisplay, &ds->rasterData[displayStartPos], rasterData,
                                          startTime, displaySpan);
        } else {
            if (gpuMode) {
                waveformFifo->copyGpuAmplifierData(WaveformFifo::ReaderDisplay, &ds->yData[displayStartPos], gpuWaveformAddress,
                                                   startTime, displaySpan);
            } else {
                waveformFifo->copyAnalogData(WaveformFifo::ReaderDisplay, &ds->yData[displayStartPos], waveform,
                                             startTime, displaySpan);
            }
            if (ds->hasStimFlags) {
                waveformFifo->copyDigitalData(WaveformFifo::ReaderDisplay, &ds->stimFlags[displayStartPos], stimFlags,
                                              startTime, displaySpan);
            }
        }
    }

    if (ds->isDigital && waveform) {
        loadDigitalEdgeSegment(waveformFifo, waveform, ds, displayStartPos, displayEndPos, startTime);
    }

    if (ds->isRaster && rasterData) {
        if (clusterStore) {
            loadRasterUnitSegment(waveformFifo, ds, displayStartPos, displayEndPos, startTime, newestZone, false);
        } else if (ds->unitMaskActive) {
            clearRasterUnits(ds);  // Unit colors are off: back to plain ticks.
        }
    }
}

// Display-only: for a spike raster whose channel has an automatic unit model (see SpikeClusterStore), note which
// units the spikes at each display index belong to, so that draw() can color the ticks. Covers the same samples
// (same display index to sample partition) as loadDataSegment(), reads them through the display reader, and
// writes only to ds->unitMask. Sorting needs data up to SpikeClusterStore::lookAheadSamples() after a spike:
// the newest spikes of the newest zone are marked as pending, and are sorted at the next refresh by
// resolveRasterUnitTail(). With pendingOnly, only display indices that hold pending spikes are redone.
void WaveformDisplayManager::loadRasterUnitSegment(const WaveformFifo* waveformFifo, WaveformDisplayDataStore* ds,
                                                   int displayStartPos, int displayEndPos, int startTime,
                                                   bool newestZone, bool pendingOnly) const
{
    const int displaySpan = displayEndPos - displayStartPos;
    if (displaySpan <= 0 || !clusterStore) return;
    if (displayStartPos < 0 || displayEndPos > (int) ds->unitMask.size() || displayEndPos > (int) ds->rasterData.size()) return;

    // Most refreshes of most channels bring no spikes: finish those without looking the channel up.
    bool anySpikes = false;
    for (int x = displayStartPos; x < displayEndPos; ++x) {
        if (ds->rasterData[x] != 0 && (!pendingOnly || (ds->unitMask[x] & RasterUnitPending))) {
            anySpikes = true;
            break;
        }
    }
    SpikeClusterStore::ChannelReader reader;
    const bool haveModel = anySpikes && clusterStore->beginRead(ds->channelName, waveformFifo, reader);
    if (!haveModel) {
        if (!anySpikes && ds->unitMaskActive) {
            if (!pendingOnly) std::fill(ds->unitMask.begin() + displayStartPos, ds->unitMask.begin() + displayEndPos, (uint8_t) 0);
        } else if (anySpikes && ds->unitMaskActive) {
            clearRasterUnits(ds);  // The channel no longer has a model.
        }
        return;
    }

    QElapsedTimer timer;
    timer.start();

    const WaveformFifo::Reader fifoReader = WaveformFifo::ReaderDisplay;
    const int validEnd = rasterUnitValidEnd;
    const int validBegin = -reader.numWordsInMemory;
    const int lookAhead = clusterStore->lookAheadSamples();
    const bool paused = clusterStore->paused();
    bool anyPending = false;

    int timeIndex = startTime;
    int pixelsToGo = displaySpan;
    int samplesToGo = useVerticalLines ? (displaySpan / zoneWidthInPixels) * samplesPerZone : displaySpan;
    for (int x = displayStartPos; x < displayEndPos; ++x) {
        const int samples = useVerticalLines ? (int) round((double)samplesToGo / (double)pixelsToGo) : 1;
        const bool redo = ds->rasterData[x] != 0 && (!pendingOnly || (ds->unitMask[x] & RasterUnitPending));
        if (redo) {
            uint8_t mask = 0;
            const int tBegin = std::max(timeIndex, validBegin);
            const int tEnd = std::min(timeIndex + samples, validEnd);
            for (int t = tBegin; t < tEnd; ++t) {
                const uint16_t spikeId = waveformFifo->getDigitalData(fifoReader, reader.raster, t);
                if (spikeId == SpikeIdNoSpike) continue;
                if (spikeId & SpikeIdLikelyArtifact) {
                    mask |= RasterUnitNeutral;
                } else if (t + lookAhead >= validEnd) {
                    mask |= RasterUnitPending;  // The samples after this spike have not arrived yet.
                } else if (paused || rasterUnitBudgetExhausted) {
                    mask |= RasterUnitNeutral;
                } else {
                    float scores[SpikeClusterMath::NumScores];
                    const int unit = clusterStore->classifyAt(reader, waveformFifo, t, validEnd, scores);
                    if (unit >= 1 && unit <= SpikeDiscriminator::NumUnits) {
                        mask |= (uint8_t) (1u << (unit - 1));
                    } else {
                        mask |= RasterUnitUnsorted;
                    }
                    // Check the time now and then (reading the clock for every spike would cost more than sorting it).
                    if ((++rasterUnitCounter & 15u) == 0 && rasterUnitUsedNsec + timer.nsecsElapsed() > rasterUnitBudgetNsec) {
                        rasterUnitBudgetExhausted = true;
                    }
                }
            }
            // A raster value with no spike found in range (which should not happen) is drawn as a plain tick.
            if (mask == 0) mask = RasterUnitNeutral;
            if (mask & RasterUnitPending) anyPending = true;
            ds->unitMask[x] = mask;
        } else if (!pendingOnly) {
            ds->unitMask[x] = 0;
        }
        timeIndex += samples;
        samplesToGo -= samples;
        --pixelsToGo;
    }

    ds->unitMaskActive = true;
    if (newestZone) ds->unitTailPending = anyPending;
    rasterUnitUsedNsec += timer.nsecsElapsed();
}

// Sorts the spikes that were too new to be sorted when the previous zone was loaded. Call this from loadNewData()
// just before the newest zone is loaded (and, in roll mode, after old data has been shifted): the previous zone is
// then the samplesPerZone samples before time index zero.
void WaveformDisplayManager::resolveRasterUnitTail(const WaveformFifo* waveformFifo, WaveformDisplayDataStore* ds) const
{
    ds->unitTailPending = false;
    if (!clusterStore || !ds->isRaster || !ds->unitMaskActive) return;
    if (numRefreshZones < 2) return;  // The whole display is replaced at every refresh: there is no previous zone.

    int prevEnd;
    if (state->rollMode->getValue()) {
        prevEnd = length - zoneLength;
    } else {
        prevEnd = validDataIndex - zoneLength;
        if (prevEnd <= 0) {
            if (sweepFirstTime) return;
            prevEnd = length;  // The sweep has wrapped around: the previous zone is the last one.
        }
    }
    const int prevStart = prevEnd - zoneLength;
    if (prevStart < 0 || prevEnd > length) return;
    loadRasterUnitSegment(waveformFifo, ds, prevStart, prevEnd, -samplesPerZone, false, true);
}

// Display-only: mark the display index of each sample-level transition of a digital waveform. Reads the same samples
// (same display index to sample partition) as loadDataSegment(), through the display reader, and writes only to ds->edgeFlags.
void WaveformDisplayManager::loadDigitalEdgeSegment(const WaveformFifo* waveformFifo, const float* waveform,
                                                    WaveformDisplayDataStore* ds, int displayStartPos, int displayEndPos,
                                                    int startTime) const
{
    const float Threshold = 0.5F;
    const WaveformFifo::Reader reader = WaveformFifo::ReaderDisplay;
    int displaySpan = displayEndPos - displayStartPos;
    if (displaySpan <= 0) return;

    // Level of the sample immediately preceding this segment, if it is still in memory.
    int prevLevel = -1;  // -1 = unknown (no edge can be reported at the first sample)
    if (startTime - 1 >= -waveformFifo->numWordsInMemory(reader)) {
        prevLevel = waveformFifo->getAnalogData(reader, waveform, startTime - 1) >= Threshold ? 1 : 0;
    }

    int timeIndex = startTime;
    int pixelsToGo = displaySpan;
    int samplesToGo = useVerticalLines ? (displaySpan / zoneWidthInPixels) * samplesPerZone : displaySpan;
    for (int x = displayStartPos; x < displayEndPos; ++x) {
        int samples = useVerticalLines ? (int) round((double)samplesToGo / (double)pixelsToGo) : 1;
        uint8_t flags = 0;
        for (int t = timeIndex; t < timeIndex + samples; ++t) {
            int level = waveformFifo->getAnalogData(reader, waveform, t) >= Threshold ? 1 : 0;
            if (prevLevel == 0 && level == 1) flags |= DigitalEdgeRising;
            else if (prevLevel == 1 && level == 0) flags |= DigitalEdgeFalling;
            prevLevel = level;
        }
        ds->edgeFlags[x] = flags;
        timeIndex += samples;
        samplesToGo -= samples;
        --pixelsToGo;
    }
}

float WaveformDisplayManager::getYScaleFactor(const QString& waveName) const
{
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.find(waveName.toStdString());
    if (it == data.end()) return 0.0F;
    WaveformDisplayDataStore* ds = it->second;
    if (!ds) return 0.0F;
    return getYScaleFactor(ds->yScaleType);
}

float WaveformDisplayManager::getYScaleFactor(YScaleType yScaleType) const
{
    float yScale;
    switch (yScaleType) {
    case WidebandYScale:
        yScale = (float) state->yScaleWide->getNumericValue();
        break;
    case LowpassYScale:
        yScale = (float) state->yScaleLow->getNumericValue();
        break;
    case HighpassYScale:
        yScale = (float) state->yScaleHigh->getNumericValue();
        break;
    case DCYScale:
        yScale = (float) state->yScaleDC->getNumericValue();
        break;
    case AuxInputYScale:
        yScale = (float) state->yScaleAux->getNumericValue();
        break;
    case SupplyVoltageYScale:
        yScale = 0.5F;
        break;
    case AnalogIOYScale:
        yScale = (float) state->yScaleAnalog->getNumericValue();
        break;
    default:
        yScale = 1.0F;
    }
    return ScaleFactorY / yScale;
}

// Fill the active (soon to be plotted over) section of the pixmap with a rectangle of the color of the background.
// This effectively clears any previous waveforms that were present, providing a clean slate for subsequent plotting.
void WaveformDisplayManager::clearActiveSectionOfRect(QPainter &painter, QRect fullRect)
{
    if (useVerticalLines) {
        int validDataStart = validDataIndex - zoneLength;
        int numLines = zoneLength;
        if (validDataStart < 0) {
            validDataStart = 0;
            numLines = validDataIndex - validDataStart;
        }
        QRect backRect(validDataStart + fullRect.left(), fullRect.top(), numLines, fullRect.height());
        painter.fillRect(backRect, QColor(state->backgroundColor->getValueString()));
    } else {
        QRect backRect(fullRect.left(), fullRect.top(), fullRect.width(), fullRect.height());
        painter.fillRect(backRect, QColor(state->backgroundColor->getValueString()));
    }
}

void WaveformDisplayManager::draw(QPainter &painter, const QString& waveName, QPoint position, QColor color,
                                  const Channel* channel)
{
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.find(waveName.toStdString());
    if (it == data.end()) return;
    WaveformDisplayDataStore* ds = it->second;
    if (!ds) return;
    if (ds->isRaster) rasterDrawnCountdown = RasterDrawnRefreshes;  // A raster is on screen (see beginRasterUnitLoad()).
    if (ds->isOutOfDate) return;

    painter.setPen(color);
    const QColor BackgroundColor = QColor(state->backgroundColor->getValueString());
    const uint16_t StimPolFlagOnly = 0x0100u;

    const int RasterHeight = 6;
    const int YRasterTop = position.y() - RasterHeight;
    const int YRasterBot = position.y() + RasterHeight;

    const int StimMarkerHeight = 6;
    const int YStimMarkerTop = position.y() - StimMarkerHeight;
    const int YStimMarkerBot = position.y() + StimMarkerHeight;

    float yScaleFactor = -getYScaleFactor(ds->yScaleType);

    bool supplyVoltageMode = false;
    MinMax<float> yMinMax;

    float yOffset = (float) position.y();
    if (waveName.mid(1,4) == "-AUX") {
        yOffset -= yScaleFactor * 1.7F;  // Center auxiliary input waveforms on nominal zero-gee bias level of accelerometers.
    } else if (waveName.mid(1,4) == "-VDD") {
        yOffset -= yScaleFactor * 3.3F;  // Center supply voltage waveforms on nominal 3.3V chip power supply level.
        supplyVoltageMode = true;
    } else if (waveName.left(8) == "DIGITAL-") {
        yOffset -= yScaleFactor * 0.5F;
    }

    if (ds->isDigital && channel && channel->isDigitalBlockStyle()) {
        drawDigitalBlocks(painter, ds, position, yScaleFactor, yOffset, color, channel->isDigitalInverted());
        return;
    }

    const float EpsilonX = 0.49F;    // Help to resolve plotting issue where short line segments were invisible.

    if (!state->rollMode->getValue() || state->sweeping) {  // Sweep mode (or rewinding/fast forwarding)
        float x = (float)position.x();
        if (useVerticalLines) {
            if (ds->isRaster && ds->unitMaskActive) {
                drawRasterUnits(painter, ds, 0, sweepFirstTime ? std::min(length, validDataIndex + 1) : length, x, 1.0F,
                                YRasterTop, YRasterBot, color);
            } else if (ds->isRaster) {
                for (int i = 0; i < length; ++i) {  // Draw rasters.
                    if (ds->rasterData[i] != 0) {
                        if (i <= validDataIndex || !sweepFirstTime) {
                            painter.drawLine(QPointF(x, YRasterTop), QPointF(x, YRasterBot));
                        }
                    }
                    ++x;
                }
            } else {
                for (int i = 0; i < length; ++i) {
                    if (ds->hasStimFlags) {
                        if (ds->stimFlags[i] != 0 && ds->stimFlags[i] != StimPolFlagOnly) {  // Draw stim flags.
                            if (i <= validDataIndex || !sweepFirstTime) {
                                painter.setPen(stimFlagsColor(ds->stimFlags[i], BackgroundColor));
                                painter.drawLine(QPointF(x, YStimMarkerTop), QPointF(x, YStimMarkerBot));
                            }
                        }
                    }
                    ds->verticalLines[i] = QLineF(x, yScaleFactor * ds->yMinMaxData[i].minVal + yOffset,
                                                  x + EpsilonX, yScaleFactor * ds->yMinMaxData[i].maxVal + yOffset);
                    if (supplyVoltageMode && i < validDataIndex) {
                        yMinMax.update(ds->yMinMaxData[i].minVal);
                        yMinMax.update(ds->yMinMaxData[i].maxVal);
                    }
                    ++x;
                }
                // Draw main waveform.
                painter.setPen(supplyVoltageMode ? supplyVoltageColor(yMinMax) : color);

                if (state->plottingMode->getValue() == "Original") {
                    // ORIGINAL
                    // Draw new waveform left-to-right up to validDataIndex.
                    painter.drawLines(&ds->verticalLines[0], validDataIndex);
                    if (!sweepFirstTime && (validDataIndex < length)) {
                        // Draw old waveform left-to-right from validDataIndex.
                        painter.drawLines(&ds->verticalLines[validDataIndex], length - validDataIndex);
                    }
                } else {
                    // EXPERIMENTAL
                    if (needsFullRedraw) {
                        // Draw new waveform left-to-right up to validDataIndex.
                        painter.drawLines(&ds->verticalLines[0], validDataIndex);
                        if (!sweepFirstTime && (validDataIndex < length)) {
                            // Draw old waveform left-to-right from validDataIndex.
                            painter.drawLines(&ds->verticalLines[validDataIndex], length - validDataIndex);
                        }
                    } else {
                        // Only draw part of waveform from validDataStart to validDataIndex,
                        // which should not be longer in pixel count than zoneLength.
                        int validDataStart = validDataIndex - zoneLength;
                        int numLines = zoneLength;
                        if (validDataStart < 0) {
                            validDataStart = 0;
                            numLines = validDataIndex - validDataStart;
                        }
                        painter.drawLines(&ds->verticalLines[validDataStart], numLines);
                    }
                }
            }
        } else {
            if (ds->isRaster && ds->unitMaskActive) {
                drawRasterUnits(painter, ds, 0, sweepFirstTime ? std::min(length, validDataIndex + 1) : length, x,
                                pixelsPerSample, YRasterTop, YRasterBot, color);
            } else if (ds->isRaster) {
                for (int i = 0; i < length; ++i) {  // Draw rasters.
                    if (ds->rasterData[i] != 0) {
                        if (i <= validDataIndex || !sweepFirstTime) {
                            painter.drawLine(QPointF(x, YRasterTop), QPointF(x, YRasterBot));
                        }
                    }
                    x += pixelsPerSample;
                }
            } else {
                for (int i = 0; i < length; ++i) {
                    if (ds->hasStimFlags) {
                        if (ds->stimFlags[i] != 0 && ds->stimFlags[i] != StimPolFlagOnly) {  // Draw stim flags.
                            if (i <= validDataIndex || !sweepFirstTime) {
                                painter.setPen(stimFlagsColor(ds->stimFlags[i], BackgroundColor));
                                for (int w = 0; w < pixelsPerSample; ++w) {
                                    painter.drawLine(QPointF(x + (float) w, YStimMarkerTop), QPointF(x + (float) w, YStimMarkerBot));
                                }
                            }
                        }
                    }
                    ds->points[i] = QPointF(x, yScaleFactor * ds->yData[i] + yOffset);
                    if (supplyVoltageMode && i < validDataIndex) {
                        yMinMax.update(ds->yData[i]);
                    }
                    x += pixelsPerSample;
                }
                // Draw main waveform.
                painter.setPen(supplyVoltageMode ? supplyVoltageColor(yMinMax) : color);
                painter.drawPolyline(&ds->points[0], validDataIndex);
                if (!sweepFirstTime && (validDataIndex < length)) {
                    painter.drawPolyline(&ds->points[validDataIndex], length - validDataIndex);
                }
            }
        }
    } else {  // Roll mode
        if (validDataIndex >= length) return;
        float x = (float)(validDataIndex + position.x());
        if (useVerticalLines) {
            if (ds->isRaster && ds->unitMaskActive) {
                drawRasterUnits(painter, ds, validDataIndex, length, x, 1.0F, YRasterTop, YRasterBot, color);
            } else if (ds->isRaster) {
                for (int i = validDataIndex; i < length; ++i) {  // Draw rasters.
                    if (ds->rasterData[i] != 0) {
                        painter.drawLine(QPointF(x, YRasterTop), QPointF(x, YRasterBot));
                    }
                    ++x;
                }
            } else {
                for (int i = validDataIndex; i < length; ++i) {
                    if (ds->hasStimFlags) {
                        if (ds->stimFlags[i] != 0 && ds->stimFlags[i] != StimPolFlagOnly) {  // Draw stim flags.
                            painter.setPen(stimFlagsColor(ds->stimFlags[i], BackgroundColor));
                            painter.drawLine(QPointF(x, YStimMarkerTop), QPointF(x, YStimMarkerBot));
                        }
                    }
                    ds->verticalLines[i] = QLineF(x, yScaleFactor * ds->yMinMaxData[i].minVal + yOffset,
                                                  x + EpsilonX, yScaleFactor * ds->yMinMaxData[i].maxVal + yOffset);
                    if (supplyVoltageMode) {
                        yMinMax.update(ds->yMinMaxData[i].minVal);
                        yMinMax.update(ds->yMinMaxData[i].maxVal);
                    }
                    ++x;
                }
                // Draw main waveform.
                painter.setPen(supplyVoltageMode ? supplyVoltageColor(yMinMax) : color);
                painter.drawLines(&ds->verticalLines[validDataIndex], length - validDataIndex);
            }
        } else {
            if (ds->isRaster && ds->unitMaskActive) {
                drawRasterUnits(painter, ds, validDataIndex, length, x, pixelsPerSample, YRasterTop, YRasterBot, color);
            } else if (ds->isRaster) {
                for (int i = validDataIndex; i < length; ++i) {  // Draw rasters.
                    if (ds->rasterData[i] != 0) {
                        painter.drawLine(QPointF(x, YRasterTop), QPointF(x, YRasterBot));
                    }
                    x += pixelsPerSample;
                }
            } else {
                for (int i = validDataIndex; i < length; ++i) {
                    if (ds->hasStimFlags) {
                        if (ds->stimFlags[i] != 0 && ds->stimFlags[i] != StimPolFlagOnly) {  // Draw stim flags.
                            painter.setPen(stimFlagsColor(ds->stimFlags[i], BackgroundColor));
                            for (int w = 0; w < pixelsPerSample; ++w) {
                                painter.drawLine(QPointF(x + (float) w, YStimMarkerTop), QPointF(x + (float) w, YStimMarkerBot));
                            }
                        }
                    }
                    ds->points[i] = QPointF(x, yScaleFactor * ds->yData[i] + yOffset);
                    if (supplyVoltageMode) {
                        yMinMax.update(ds->yData[i]);
                    }
                    x += pixelsPerSample;
                }
                // Draw main waveform.
                painter.setPen(supplyVoltageMode ? supplyVoltageColor(yMinMax) : color);
                painter.drawPolyline(&ds->points[validDataIndex], length - validDataIndex);
            }
        }
    }
}

// Draws the raster ticks of display indices [first, last) colored by automatic unit, where index first is at x and
// consecutive indices are xStep apart. Ticks with spikes of several units are split into one segment per unit, so
// that a unit is not hidden by another at long time scales. Ticks without unit spikes are gray if their spikes
// belong to no unit, and in the channel color if their spikes were not sorted (see loadRasterUnitSegment()).
// Every tick covers the same pixels as the ticks draw() makes, whatever its colors.
void WaveformDisplayManager::drawRasterUnits(QPainter &painter, const WaveformDisplayDataStore* ds, int first, int last,
                                             float x, float xStep, int yTop, int yBottom, const QColor& color)
{
    const int UnsortedIndex = SpikeDiscriminator::NumUnits;
    const int ChannelColorIndex = SpikeDiscriminator::NumUnits + 1;
    for (int c = 0; c < NumRasterUnitColors; ++c) rasterUnitLines[c].clear();

    first = std::max(first, 0);
    last = std::min(last, (int) std::min(ds->rasterData.size(), ds->unitMask.size()));
    const float top = (float) yTop;
    const float bottom = (float) yBottom;
    for (int i = first; i < last; ++i) {
        if (ds->rasterData[i] != 0) {
            const uint8_t mask = ds->unitMask[i];
            const uint8_t units = mask & RasterUnitMask;
            if (units == 0) {
                const bool unsorted = (mask & RasterUnitUnsorted) && !(mask & (RasterUnitNeutral | RasterUnitPending));
                rasterUnitLines[unsorted ? UnsortedIndex : ChannelColorIndex].push_back(QLineF(x, top, x, bottom));
            } else {
                int numUnits = 0;
                for (int u = 0; u < SpikeDiscriminator::NumUnits; ++u) {
                    if (units & (1u << u)) ++numUnits;
                }
                int k = 0;
                for (int u = 0; u < SpikeDiscriminator::NumUnits; ++u) {
                    if (!(units & (1u << u))) continue;
                    // Whole pixels; neighboring segments share one, so that together they cover the whole tick.
                    const float y1 = (float) (yTop + ((yBottom - yTop) * k) / numUnits);
                    const float y2 = (float) (yTop + ((yBottom - yTop) * (k + 1)) / numUnits);
                    rasterUnitLines[u].push_back(QLineF(x, y1, x, y2));
                    ++k;
                }
            }
        }
        x += xStep;
    }

    // One pen change and one call per color, not per tick. Unit colors are drawn last, on top of the others.
    for (int c = NumRasterUnitColors - 1; c >= 0; --c) {
        if (rasterUnitLines[c].empty()) continue;
        if (c == ChannelColorIndex) painter.setPen(color);
        else if (c == UnsortedIndex) painter.setPen(SpikeDiscriminator::unitColor(0));
        else painter.setPen(SpikeDiscriminator::unitColor(c + 1));
        painter.drawLines(rasterUnitLines[c].data(), (int) rasterUnitLines[c].size());
    }
    painter.setPen(color);
}

void WaveformDisplayManager::drawDivider(QPainter &painter, int yPos, int xStart, int xEnd)
{
    painter.fillRect(QRect(xStart, yPos - 1, xEnd - xStart, 3), QBrush(Qt::darkGray));
}

// Return the display index ranges [rangeStart, rangeEnd) that hold valid data to draw now, using the same rules as draw().
int WaveformDisplayManager::getDrawRanges(int rangeStart[2], int rangeEnd[2]) const
{
    if (!state->rollMode->getValue() || state->sweeping) {  // Sweep mode (or rewinding/fast forwarding)
        if (useVerticalLines && state->plottingMode->getValue() != "Original" && !needsFullRedraw) {
            // High-efficiency plotting: only the active zone is redrawn.
            rangeStart[0] = std::max(0, validDataIndex - zoneLength);
            rangeEnd[0] = std::min(validDataIndex, length);
            return rangeEnd[0] > rangeStart[0] ? 1 : 0;
        }
        int numRanges = 0;
        if (validDataIndex > 0) {
            rangeStart[numRanges] = 0;
            rangeEnd[numRanges] = std::min(validDataIndex, length);
            ++numRanges;
        }
        if (!sweepFirstTime && validDataIndex < length) {
            rangeStart[numRanges] = validDataIndex;
            rangeEnd[numRanges] = length;
            ++numRanges;
        }
        return numRanges;
    } else {  // Roll mode
        if (validDataIndex >= length) return 0;
        rangeStart[0] = validDataIndex;
        rangeEnd[0] = length;
        return 1;
    }
}

// x coordinate of display index, matching the x coordinates used by draw().
float WaveformDisplayManager::xForIndex(int index, int x0) const
{
    float step = useVerticalLines ? 1.0F : pixelsPerSample;
    if (!state->rollMode->getValue() || state->sweeping) {
        return (float) x0 + step * (float) index;
    } else {
        return (float) (x0 + validDataIndex) + step * (float) (index - validDataIndex);
    }
}

// True if the digital waveform is in its active state anywhere within this display index
// (high, or low if inverted). Any active sample within a pixel makes that pixel active, so short pulses stay visible.
bool WaveformDisplayManager::digitalActiveAt(const WaveformDisplayDataStore* ds, int index, bool invert) const
{
    const float Threshold = 0.5F;
    if (useVerticalLines) {
        return invert ? (ds->yMinMaxData[index].minVal < Threshold) : (ds->yMinMaxData[index].maxVal >= Threshold);
    } else {
        return invert ? (ds->yData[index] < Threshold) : (ds->yData[index] >= Threshold);
    }
}

void WaveformDisplayManager::drawDigitalBlocks(QPainter &painter, const WaveformDisplayDataStore* ds, QPoint position,
                                               float yScaleFactor, float yOffset, QColor color, bool invert)
{
    const float yLevel0 = yOffset;
    const float yLevel1 = yScaleFactor + yOffset;
    const float yTop = std::min(yLevel0, yLevel1);
    const float blockHeight = std::fabs(yLevel1 - yLevel0);
    const float yMid = 0.5F * (yLevel0 + yLevel1);
    const float cellWidth = useVerticalLines ? 1.0F : pixelsPerSample;
    const int x0 = position.x();

    int rangeStart[2], rangeEnd[2];
    int numRanges = getDrawRanges(rangeStart, rangeEnd);

    // Filled blocks where the line is active.
    for (int r = 0; r < numRanges; ++r) {
        int runStart = -1;
        for (int i = rangeStart[r]; i <= rangeEnd[r]; ++i) {
            bool active = (i < rangeEnd[r]) && digitalActiveAt(ds, i, invert);
            if (active && runStart < 0) {
                runStart = i;
            } else if (!active && runStart >= 0) {
                float xStart = xForIndex(runStart, x0);
                float xEnd = xForIndex(i - 1, x0) + cellWidth;
                painter.fillRect(QRectF(xStart, yTop, xEnd - xStart, blockHeight), color);
                runStart = -1;
            }
        }
    }

    // Subtle midline across the full trace width, in a color halfway between the trace and the background
    // so it remains visible both inside and outside blocks.
    const QColor BackgroundColor = QColor(state->backgroundColor->getValueString());
    QColor midColor((color.red() + BackgroundColor.red()) / 2, (color.green() + BackgroundColor.green()) / 2,
                    (color.blue() + BackgroundColor.blue()) / 2);
    painter.setPen(midColor);
    bool partial = (!state->rollMode->getValue() || state->sweeping) && useVerticalLines &&
            state->plottingMode->getValue() != "Original" && !needsFullRedraw;
    if (partial) {
        for (int r = 0; r < numRanges; ++r) {
            painter.drawLine(QPointF(xForIndex(rangeStart[r], x0), yMid), QPointF(xForIndex(rangeEnd[r], x0), yMid));
        }
    } else {
        painter.drawLine(QPointF((float) x0, yMid), QPointF((float) (x0 + widthInPixels), yMid));
    }
}

// Draw onset/offset markers (shadeLayer == false) or active-state shading (shadeLayer == true) for one digital
// waveform across the full height of region.
void WaveformDisplayManager::drawDigitalOverlay(QPainter &painter, const QString& waveName, const QRect& region, QColor color,
                                                bool invert, bool showOnset, bool showOffset, bool showShade, bool shadeLayer)
{
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.find(waveName.toStdString());
    if (it == data.end()) return;
    const WaveformDisplayDataStore* ds = it->second;
    if (!ds || !ds->isDigital || ds->isOutOfDate) return;
    if (shadeLayer && !showShade) return;
    if (!shadeLayer && !showOnset && !showOffset) return;

    const int x0 = region.left();
    const float yTop = (float) region.top();
    const float yBottom = (float) (region.bottom() + 1);
    const float cellWidth = useVerticalLines ? 1.0F : pixelsPerSample;

    int rangeStart[2], rangeEnd[2];
    int numRanges = getDrawRanges(rangeStart, rangeEnd);

    if (shadeLayer) {
        QColor shadeColor = color;
        shadeColor.setAlpha(48);
        for (int r = 0; r < numRanges; ++r) {
            int runStart = -1;
            for (int i = rangeStart[r]; i <= rangeEnd[r]; ++i) {
                bool active = (i < rangeEnd[r]) && digitalActiveAt(ds, i, invert);
                if (active && runStart < 0) {
                    runStart = i;
                } else if (!active && runStart >= 0) {
                    float xStart = xForIndex(runStart, x0);
                    float xEnd = xForIndex(i - 1, x0) + cellWidth;
                    painter.fillRect(QRectF(xStart, yTop, xEnd - xStart, yBottom - yTop), shadeColor);
                    runStart = -1;
                }
            }
        }
    } else {
        // Onset = transition into the active state (rising edge, or falling edge if inverted).
        const uint8_t OnsetFlag = invert ? DigitalEdgeFalling : DigitalEdgeRising;
        const uint8_t OffsetFlag = invert ? DigitalEdgeRising : DigitalEdgeFalling;
        uint8_t mask = (showOnset ? OnsetFlag : 0) | (showOffset ? OffsetFlag : 0);
        std::vector<QLineF> lines;
        for (int r = 0; r < numRanges; ++r) {
            for (int i = rangeStart[r]; i < rangeEnd[r]; ++i) {
                if (ds->edgeFlags[i] & mask) {
                    float x = xForIndex(i, x0);
                    lines.push_back(QLineF(x, yTop, x, yBottom));
                }
            }
        }
        if (!lines.empty()) {
            QColor lineColor = color;
            lineColor.setAlpha(170);
            painter.setPen(lineColor);
            painter.drawLines(lines.data(), (int) lines.size());
        }
    }
}

QColor WaveformDisplayManager::stimFlagsColor(uint16_t stimFlags, QColor backgroundColor) const
{
    const uint16_t ComplianceFlag = 0x8000u;
    const uint16_t ChargeRecoveryFlag = 0x4000u;
    const uint16_t AmpSettleFlag = 0x2000u;
    const uint16_t StimPolFlag = 0x0100u;
    const uint16_t StimOnFlag = 0x0001u;

    if (stimFlags == 0 || stimFlags == StimPolFlag) return backgroundColor;
    if (stimFlags & ComplianceFlag) return ComplianceLimitColor;
    if (stimFlags & StimOnFlag) return StimColor;
    if (stimFlags & ChargeRecoveryFlag) return ChargeRecovColor;
    if (stimFlags & AmpSettleFlag) return AmpSettleColor;
    return backgroundColor;
}

QColor WaveformDisplayManager::supplyVoltageColor(MinMax<float> yMinMax) const
{
    if ((yMinMax.minVal < 2.9) || (yMinMax.maxVal > 3.6)) {
        if ((yMinMax.minVal < 0.0) || (yMinMax.maxVal > 5.0)) {   // Unrealistic values; impossible for on-chip ADC to generate these.
            return Qt::gray;
        } else {
            return Qt::red;
        }
    } else if (yMinMax.maxVal < 3.2) {
        return Qt::yellow;
    } else {
        return Qt::green;
    }
}

void WaveformDisplayManager::reset(WaveformDisplayDataStore* ds)
{
    if (!ds) return;

    ds->unitMaskActive = false;
    ds->unitTailPending = false;
    if (!ds->isRaster) {
        ds->unitMask.clear();
        ds->rasterData.clear();
        if (useVerticalLines) {
            ds->yMinMaxData.resize(length);
            ds->verticalLines.resize(length);
            ds->yData.clear();
            ds->points.clear();
        } else {
            ds->yData.resize(length);
            ds->points.resize(length);
            ds->yMinMaxData.clear();
            ds->verticalLines.clear();
        }
        if (ds->hasStimFlags) {
            ds->stimFlags.resize(length);
        } else {
            ds->stimFlags.clear();
        }
        if (ds->isDigital) {
            ds->edgeFlags.assign(length, 0);
        } else {
            ds->edgeFlags.clear();
        }
    } else {
        ds->rasterData.resize(length);
        ds->unitMask.assign(length, 0);
        ds->yMinMaxData.clear();
        ds->verticalLines.clear();
        ds->yData.clear();
        ds->points.clear();
        ds->stimFlags.clear();
        ds->edgeFlags.clear();
    }
    ds->isOutOfDate = false;
}

void WaveformDisplayManager::resetAll()
{
    oldDataPresent = false;
    sweepFirstTime = true;
    validDataIndex = state->rollMode->getValue() ? length : 0;

    if (data.empty()) return;
    std::map<std::string, WaveformDisplayDataStore*>::const_iterator it = data.begin();
    while (it != data.end()) {
        reset(it->second);
        ++it;
    }
}

int WaveformDisplayManager::getRefreshXPosition() const
{
    if (state->rollMode->getValue()) {  // Roll mode
        return widthInPixels;
    } else { // Sweep mode
        if (useVerticalLines) {
            return validDataIndex;
        } else {
            return zoneWidthInPixels * (validDataIndex / zoneLength);
        }
    }
}

int WaveformDisplayManager::getValidDataXPosition() const
{
    if (!state->rollMode->getValue() && !sweepFirstTime) {
        return widthInPixels;
    }
    if (useVerticalLines) {
        return validDataIndex;
    } else {
        return zoneWidthInPixels * (validDataIndex / zoneLength);
    }
}

// Notify manager that a single plot (single column's) redraw has finished.
// When all columns have confirmed their redraw finished, reset the counter
// and consider the redraw complete.
void WaveformDisplayManager::singlePlotFullRedrawFinished()
{
    if (!needsFullRedraw) return;

    if (++finishedRedraws >= numColumns) {
        finishedRedraws = 0;
        needsFullRedraw = false;
    }
}

// Notify manager that a single plot (single column's) reset has finished.
// When all columns have confirmed their reset finished, reset the counter
// and consider the reset complete.
void WaveformDisplayManager::singlePlotFullResetFinished()
{
    if (!needsFullReset) return;

    if (++finishedResets >= numColumns) {
        finishedResets = 0;
        needsFullReset = false;
    }
}
