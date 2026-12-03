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

#ifndef WAVEFORMDISPLAYMANAGER_H
#define WAVEFORMDISPLAYMANAGER_H

#include <QElapsedTimer>
#include <map>
#include <string>
#include "minmax.h"
#include "waveformfifo.h"
#include "systemstate.h"

const float ScaleFactorY = 10.0F;

class Channel;
class SpikeClusterStore;

enum YScaleType {
    WidebandYScale,
    LowpassYScale,
    HighpassYScale,
    DCYScale,
    AuxInputYScale,
    SupplyVoltageYScale,
    AnalogIOYScale,
    DigitalIOYScale,
    RasterYScale,
    UnknownYScale
};

struct YScaleUsed
{
public:
    YScaleUsed() :
        widepassYScaleUsed(false),
        lowpassYScaleUsed(false),
        highpassYScaleUsed(false),
        auxInputYScaleUsed(false),
        dcYScaleUsed(false),
        analogIOYScaleUsed(false)
    {}

    bool widepassYScaleUsed;
    bool lowpassYScaleUsed;
    bool highpassYScaleUsed;
    bool auxInputYScaleUsed;
    bool dcYScaleUsed;
    bool analogIOYScaleUsed;
};

struct WaveformDisplayDataStore
{
public:
    WaveformDisplayDataStore() :
        hasStimFlags(false),
        isRaster(false),
        isDigital(false),
        yScaleType(UnknownYScale),
        unitMaskActive(false),
        unitTailPending(false)
    {}

    // Internal state
    bool hasStimFlags;
    bool isRaster;
    bool isDigital;  // Board digital input/output waveform (values 0 or 1)
    YScaleType yScaleType;
    bool hasAlreadyLoaded;
    bool isOutOfDate;
    bool unitMaskActive;   // Rasters only: unitMask may hold nonzero values (ticks are drawn in unit colors).
    bool unitTailPending;  // Rasters only: the newest zone has spikes that could not be sorted yet.
    std::string channelName;  // Rasters only: native name of the amplifier channel (the waveform name without "|SPK").

    // Data stores: raw y coordinates in sequence
    std::vector<MinMax<float> > yMinMaxData;
    std::vector<float> yData;
    std::vector<uint16_t> stimFlags;
    std::vector<uint16_t> rasterData;
    std::vector<uint8_t> edgeFlags;  // Digital waveforms only: DigitalEdgeRising/DigitalEdgeFalling per display index
    std::vector<uint8_t> unitMask;   // Rasters only: RasterUnit... flags of the spikes at each display index

    // Data stores: screen coordinates
    std::vector<QLineF> verticalLines;
    std::vector<QPointF> points;
};

class WaveformDisplayManager
{
public:
    WaveformDisplayManager(SystemState* state_, int maxWidthInPixels_, int numRefreshZones_);
    ~WaveformDisplayManager();

    bool addWaveform(const QString& waveName, bool isStim = false, bool isRaster = false);  // Return false if waveName is already in waveform list.
    bool removeWaveform(const QString& waveName);  // Returns false if waveName is not in waveform list.
    inline void removeAllWaveforms() { data.clear(); }

    inline void setMaxWidthInPixels(int maxWidthInPixels_) { maxWidthInPixels = maxWidthInPixels_; calculateParameters(); }
    inline void setTScaleInMsec(int tScaleInMsec_, int numRefreshZones_ = 1) { tScaleInMsec = tScaleInMsec_;
                                                                               numRefreshZones = numRefreshZones_;
                                                                               calculateParameters(); }
    void resetAll();

    // Automatic units in spike rasters (display only). To color raster ticks by unit, call beginRasterUnitLoad()
    // before prepForLoadingNewData() or prepForLoadingOldData(): store is the automatic unit sorter (nullptr = no
    // unit colors), and validEnd is the number of new samples that may be read from the waveform FIFO (the size of
    // the display reader's current read request, or zero if there is none). finishLoading() ends the use of store.
    void beginRasterUnitLoad(SpikeClusterStore* store, int validEnd);
    // The automatic units of a channel changed (channelName is its native name), or of all channels (empty name).
    void rasterUnitsChanged(const QString& channelName);

    void prepForLoadingNewData();
    void prepForLoadingOldData(int startTime);
    void prepForLoadingDataDirect();
    void loadNewData(const WaveformFifo* waveformFifo, const QString& waveName) const;
    void loadOldData(const WaveformFifo* waveformFifo, const QString& waveName, int startTime) const;
    void loadDataDirect(QVector<double> &ampData, const QString& waveName);
    YScaleUsed finishLoading();

    float getYScaleFactor(YScaleType yScaleType) const;
    float getYScaleFactor(const QString& waveName) const;

    void clearActiveSectionOfRect(QPainter &painter, QRect fullRect);

    void draw(QPainter &painter, const QString& waveName, QPoint position, QColor color, const Channel* channel = nullptr);
    void drawDigitalOverlay(QPainter &painter, const QString& waveName, const QRect& region, QColor color, bool invert,
                            bool showOnset, bool showOffset, bool showShade, bool shadeLayer);
    void drawDivider(QPainter &painter, int yPos, int xStart, int xEnd);

    inline int getWidthInPixels() const { return widthInPixels; }
    int getRefreshXPosition() const;
    int getValidDataXPosition() const;

    inline int getSamplesPerRefresh() const { return samplesPerZone; }
    inline int getSamplesPerRefresh(int tScaleInMsec_, int numRefreshZones_) const
        { return round(sampleRate * ((double)tScaleInMsec_ / 1000.0) / (double)numRefreshZones_); }

    inline int getSamplesPerFullRefresh() const { return samplesPerZone * numRefreshZones; }
//    inline int getSamplesPerFullRefresh(int tScaleInMsec_, int numRefreshZones_) const
//        { int samplesPerZone_ = round(sampleRate * ((double)tScaleInMsec_ / 1000.0) / (double)numRefreshZones_);
//          return samplesPerZone_* numRefreshZones_; }

    void singlePlotFullRedrawFinished();
    void singlePlotFullResetFinished();

    bool needsFullRedraw;
    bool needsFullReset;
    int numColumns;

private:
    SystemState *state;

    int finishedRedraws;
    int finishedResets;

    // Input parameters
    int maxWidthInPixels;
    int numRefreshZones;
    double sampleRate;
    int tScaleInMsec;

    // Calculated display data parameters
    int zoneWidthInPixels;
    int widthInPixels;
    int samplesPerZone;
    float pixelsPerSample;
    bool useVerticalLines;
    int length;
    int zoneLength;

    // State while running
    bool oldDataPresent;
    bool sweepFirstTime;
    int validDataIndex;

    // Waveform data mapped to waveform name
    std::map<std::string, WaveformDisplayDataStore*> data;

    static const uint8_t DigitalEdgeRising = 0x01u;
    static const uint8_t DigitalEdgeFalling = 0x02u;

    // Flags in WaveformDisplayDataStore::unitMask: what the spikes at one display index were sorted as.
    static const uint8_t RasterUnitMask = 0x0fu;      // Bit (u - 1) is set if a spike of unit u is present.
    static const uint8_t RasterUnitUnsorted = 0x10u;  // A spike that belongs to no unit.
    static const uint8_t RasterUnitNeutral = 0x20u;   // A spike that was not sorted (drawn in the channel color).
    static const uint8_t RasterUnitPending = 0x40u;   // A spike that cannot be sorted until more data has arrived.
    static const int NumRasterUnitColors = 6;         // Units 1 ... 4, unsorted, channel color.
    static const int RasterDrawnRefreshes = 30;       // Refreshes for which a raster counts as 'on screen' after it is drawn.

    // State of the automatic units in rasters. Valid from beginRasterUnitLoad() until finishLoading(), which are
    // called around the (const) load functions; hence mutable.
    mutable SpikeClusterStore* clusterStore;
    mutable int rasterUnitValidEnd;
    mutable qint64 rasterUnitBudgetNsec;
    mutable qint64 rasterUnitUsedNsec;
    mutable unsigned int rasterUnitCounter;
    mutable bool rasterUnitBudgetExhausted;
    int rasterDrawnCountdown;  // Greater than zero if a raster was drawn recently.
    std::vector<QLineF> rasterUnitLines[NumRasterUnitColors];  // Scratch space for drawRasterUnits().

    const QColor StimColor = QColor(255, 155, 155);
    const QColor ComplianceLimitColor = QColor(255, 0, 0);
    const QColor AmpSettleColor = QColor(255, 255, 215);
    const QColor ChargeRecovColor = QColor(215, 255, 215);
    QColor stimFlagsColor(uint16_t stimFlags, QColor backgroundColor) const;
    QColor supplyVoltageColor(MinMax<float> yMinMax) const;

    void calculateParameters();

    void getMinMaxData(MinMax<float> &init, QVector<double> &ampData, int timeIndex, int samples) const;

    void loadDataSegment(const WaveformFifo* waveformFifo, const QString& waveName,  WaveformDisplayDataStore* ds,
                         int displayStartPos, int displayEndPos, int startTime, bool newestZone = false) const;
    void loadRasterUnitSegment(const WaveformFifo* waveformFifo, WaveformDisplayDataStore* ds, int displayStartPos,
                               int displayEndPos, int startTime, bool newestZone, bool pendingOnly) const;
    void resolveRasterUnitTail(const WaveformFifo* waveformFifo, WaveformDisplayDataStore* ds) const;
    void clearRasterUnits(WaveformDisplayDataStore* ds) const;
    void drawRasterUnits(QPainter &painter, const WaveformDisplayDataStore* ds, int first, int last, float x, float xStep,
                         int yTop, int yBottom, const QColor& color);

    void loadDataSegmentDirect(QVector<double> &ampData, WaveformDisplayDataStore* ds);
    void loadDigitalEdgeSegment(const WaveformFifo* waveformFifo, const float* waveform, WaveformDisplayDataStore* ds,
                                int displayStartPos, int displayEndPos, int startTime) const;

    int getDrawRanges(int rangeStart[2], int rangeEnd[2]) const;
    float xForIndex(int index, int x0) const;
    bool digitalActiveAt(const WaveformDisplayDataStore* ds, int index, bool invert) const;
    void drawDigitalBlocks(QPainter &painter, const WaveformDisplayDataStore* ds, QPoint position, float yScaleFactor,
                           float yOffset, QColor color, bool invert);
    void reset(WaveformDisplayDataStore* ds);
};

#endif // WAVEFORMDISPLAYMANAGER_H
