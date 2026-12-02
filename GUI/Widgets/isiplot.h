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

#ifndef ISIPLOT_H
#define ISIPLOT_H

#define ISIPLOT_X_SIZE 600
#define ISIPLOT_Y_SIZE 450

#include <QtWidgets>
#include <vector>
#include "systemstate.h"
#include "plotutilities.h"
#include "waveformfifo.h"
#include "rhxglobals.h"
#include "spikediscriminator.h"

class ISIPlot : public QWidget
{
    Q_OBJECT
public:
    ISIPlot(SystemState* state_, SpikeDiscriminatorStore* discriminatorStore_, QWidget *parent = nullptr);

    void setWaveform(const std::string& waveName_);
    QString getWaveform() const { return QString::fromStdString(waveName); }
    bool updateWaveforms(WaveformFifo* waveformFifo, int numSamples);
    void resetISI();

    // Spike category shown and saved: SpikeDiscriminator::AllSpikesCategory, a unit, or UnsortedCategory.
    void setCategory(int category_);

    bool saveMatFile(const QString& fileName) const;
    bool saveCsvFile(QString fileName) const;
    bool savePngFile(const QString& fileName) const;

    QSize minimumSizeHint() const override { return QSize(ISIPLOT_X_SIZE, ISIPLOT_Y_SIZE); }
    QSize sizeHint() const override { return QSize(ISIPLOT_X_SIZE, ISIPLOT_Y_SIZE); }

public slots:
    void updateFromState();
    void discriminatorBoxesChanged(const QString& channelName);

protected:
    void mouseMoveEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    SystemState* state;
    SpikeDiscriminatorStore* discriminatorStore;
    std::string waveName;

    // ISI counts for every spike category (all non-artifact spikes, each unit, unsorted), accumulated together so
    // the displayed category can be switched without losing data. ISIs are between consecutive spikes of a category.
    struct ISIAccumulator
    {
        std::vector<int> isiCount;
        int largestISIrecorded;
        int numISIsRecorded;
        bool haveLastSpike;
        uint32_t lastTimeStamp;
    };
    std::vector<ISIAccumulator> accumulators;
    int category;
    SpikeCategoryClassifier classifier;
    std::vector<uint8_t> spikeCategories;

    std::vector<float> timeScaleISI;

    std::vector<float> histogram;
    std::vector<float> histogramTScale;
    QImage histogramImage;

    double isiMean;
    double isiStdDev;

    int timeSpan;
    int binSize;
    double maxValueHistogram;
    double minNonZeroValueHistogram;

    bool lastMouseWasInFrame;
    QRect histogramFrame;

    QImage image;

    int numBins() const { return timeSpan / binSize; }
    int numTStepsPerBin() const { return qRound(binSize * state->sampleRate->getNumericValue() / 1000.0); }
    void calculateHistogram();
    void calculateISIStatistics();
    void addSpike(ISIAccumulator& accumulator, uint32_t timeStamp) const;
};

#endif // ISIPLOT_H
