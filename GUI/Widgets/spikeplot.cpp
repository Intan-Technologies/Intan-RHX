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

#include <cmath>
#include "abstractrhxcontroller.h"
#include "rhxglobals.h"
#include "spikeplot.h"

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

// Scale a color's brightness by value / 255 (spike traces fade with age).
static QColor fadedColor(const QColor& color, int value)
{
    return QColor(color.red() * value / 255, color.green() * value / 255, color.blue() * value / 255);
}

SpikePlot::SpikePlot(SystemState* state_, QWidget *parent) :
    QWidget(parent),
    state(state_),
    channel(nullptr),
    history(nullptr)
{
    connect(state, SIGNAL(stateChanged()), this, SLOT(updateFromState()));

    setBackgroundRole(QPalette::Window);
    setAutoFillBackground(true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);  // For box-editing cursor shapes in draw-boxes mode.

    drawBoxesMode = false;
    activeUnit = 1;
    showUnsorted = true;
    dragMode = DragNone;
    dragUnit = 1;
    dragBoxIndex = -1;
    dragEdges = 0;
    dragOriginalBox = DiscriminatorBox{0.0, 0.0, 0.0, 0.0};

    samplesPreDetect = 300;
    samplesPostDetect = 600;

    latestRmsCalculation = 0.0;
    latestSpikeRateCalculation = 0;

    autoThresholdActive = false;
    latestSigmaCalculation = -1.0;

    tStepMsec = 1000.0 / state->sampleRate->getNumericValue();

    image = QImage(size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::black);
}

SpikePlot::~SpikePlot()
{
    if (!spikeHistoryMap.empty()) {
        std::map<std::string, SpikePlotHistory*>::const_iterator it = spikeHistoryMap.begin();
        while (it != spikeHistoryMap.end()) {
            delete it->second;
            ++it;
        }
    }
}

void SpikePlot::setWaveform(const std::string& waveName)
{
    cancelDrag();  // A box being edited belongs to the previous channel.

    channel = state->signalSources->channelByName(waveName);
    if (channel) {
        state->spikeScopeChannel->setValue(QString::fromStdString(waveName));
    } else {
        state->spikeScopeChannel->setValue("N/A");
    }

    latestSigmaCalculation = -1.0;  // Sigma belongs to the previous channel; wait for a new measurement.

    std::map<std::string, SpikePlotHistory*>::const_iterator it = spikeHistoryMap.find(waveName);
    if (it == spikeHistoryMap.end()) {  // If data structure for this waveform does not already exist...
        spikeHistoryMap[waveName] = new SpikePlotHistory;  // ...add new spike history data structure.
        it = spikeHistoryMap.find(waveName);
    }
    history = it->second;
}

QString SpikePlot::getWaveform()
{
    if (channel) {
        return channel->getNativeName();
    } else {
        return "";
    }
}

QSize SpikePlot::minimumSizeHint() const
{
    return QSize(SPIKEPLOT_X_SIZE, SPIKEPLOT_Y_SIZE);
}

QSize SpikePlot::sizeHint() const
{
    return QSize(SPIKEPLOT_X_SIZE, SPIKEPLOT_Y_SIZE);
}

void SpikePlot::updateFromState()
{
    update();
}

void SpikePlot::paintEvent(QPaintEvent * /* event */)
{
    QPainter painter(&image);

    // Clear old display.
    QRect imageFrame(rect());
    painter.fillRect(imageFrame, QBrush(Qt::black));

    // Draw border around Widget display area.
    painter.setPen(Qt::darkGray);
    painter.drawRect(QRect(0, 0, width() - 1, height() - 1));

    const int TextBoxWidth = fontMetrics().horizontalAdvance("+5000 " + MicroVoltsSymbol);
    const int TextBoxHeight = fontMetrics().height();
    scopeFrame = imageFrame.adjusted(TextBoxWidth + 5, TextBoxHeight + 10, -8, -TextBoxHeight - 10);
    updateCoordinateTranslator();
    painter.drawRect(ct.borderRect());    // Draw borders of scope.
//    painter.setClipRect(ct.frame()); // Allow plotting on top of borders.
    painter.setClipRect(ct.clippingRect()); // Keep plotting just inside borders.

    PlotDecorator plotDecorator(painter);

    // Vector for waveform plot points
    int snippetLength = samplesPreDetect + samplesPostDetect;
    QPointF *polyline = new QPointF[snippetLength];

    double tScale = state->tScaleSpikeScope->getNumericValue();

    if (history) {
        bool showArtifacts = state->artifactsShown->getValue();

        // Draw snapshot waveforms, if any exist.
        painter.setPen(SnapshotColor);
        int length = (int) history->snapshotSnippets.size();
        for (int i = 0; i < length; ++i) {
            double time = -samplesPreDetect * tStepMsec;
            for (int t = 0; t < snippetLength; ++t) {
                polyline[t] = QPointF(ct.screenXFromRealX(time), ct.screenYFromRealY(history->snapshotSnippets[i][t]));
                time += tStepMsec;
            }
            if ((history->snapshotSpikeIds[i] != (int) SpikeIdLikelyArtifact) || showArtifacts) {
                painter.drawPolyline(polyline, snippetLength);
            }
        }

        // Draw current spike waveforms. With no discriminator boxes on this channel, colors are as before. With boxes,
        // non-artifact spikes are drawn in their unit's color, or dim gray if unsorted; artifacts stay blue.
        const bool discriminatorActive = history->discriminator.isActive();
        length = (int) history->snippets.size();
        for (int i = 0; i < length; ++i) {
            double time = -samplesPreDetect * tStepMsec;
            for (int t = 0; t < snippetLength; ++t) {
                polyline[t] = QPointF(ct.screenXFromRealX(time), ct.screenYFromRealY(history->snippets[i][t]));
                time += tStepMsec;
            }
            int value = 255 - (int)(200.0 * ((double)(length - i - 1)) / ((double)length));
            if (history->spikeIds[i] == (int) SpikeIdLikelyArtifact) {
                painter.setPen(QColor(0, 0, value));
                if (showArtifacts) {
                    painter.drawPolyline(polyline, snippetLength);
                }
            } else if (discriminatorActive) {
                int unit = (i < (int) history->unitIds.size()) ? history->unitIds[i] : 0;
                if (unit > 0) {
                    painter.setPen(fadedColor(unitColor(unit), value));
                    painter.drawPolyline(polyline, snippetLength);
                } else if (showUnsorted) {
                    int gray = 30 + (int)(0.35 * value);
                    painter.setPen(QColor(gray, gray, gray));
                    painter.drawPolyline(polyline, snippetLength);
                }
            } else if (history->spikeIds[i] == (int) SpikeIdUnclassifiedSpike) {
                painter.setPen(QColor(value, 0, 0));
                painter.drawPolyline(polyline, snippetLength);
            } else {
                painter.setPen(QColor(value, value, value));
                painter.drawPolyline(polyline, snippetLength);
            }
        }

        // Draw discriminator boxes. In draw-boxes mode, the active unit's boxes are drawn thicker.
        painter.setBrush(Qt::NoBrush);
        for (int unit = 1; unit <= SpikeDiscriminator::NumUnits; ++unit) {
            QPen pen(unitColor(unit));
            pen.setWidth((drawBoxesMode && unit == activeUnit) ? 2 : 1);
            painter.setPen(pen);
            for (const DiscriminatorBox& box : history->discriminator.boxes[unit - 1]) {
                painter.drawRect(boxScreenRect(box));
            }
        }
    }

    delete [] polyline;

    painter.setClipping(false);

    bool showArtifactThreshold = state->suppressionEnabled->getValue();
    if (showArtifactThreshold) {
        int artifactThreshold = state->suppressionThreshold->getValue();
        if (artifactThreshold <= ct.yMaxReal()) {
            painter.setPen(Qt::blue);
            plotDecorator.drawHorizontalAxisLine(ct, artifactThreshold);
            plotDecorator.drawHorizontalAxisLine(ct, -artifactThreshold);
            plotDecorator.drawLabeledTickMarkLeft(artifactThreshold, ct, artifactThreshold, 0);
            plotDecorator.drawLabeledTickMarkLeft(-artifactThreshold, ct, -artifactThreshold, 0);
        }
    }

    // Write waveform name.
    if (channel) {
        painter.setPen(Qt::white);
        plotDecorator.writeLabel(channel->getNativeAndCustomNames(), ct.xLeft() + 2, ct.yTop() - 1,
                                 Qt::AlignLeft | Qt::AlignBottom);
    }

    // Draw horizonal axis lines.
    painter.setPen(Qt::white);
    plotDecorator.drawHorizontalAxisLine(ct, 0.0);

    // Write voltage axis labels.
    painter.setPen(Qt::white);
    plotDecorator.drawLabeledTickMarkLeft(0, ct, 0.0, 0);
    plotDecorator.drawLabeledTickMarkLeft("+" + QString::number(ct.yMaxReal()) + " " + MicroVoltsSymbol, ct, ct.yMaxReal(), 0);
    plotDecorator.drawLabeledTickMarkLeft(QString::number(ct.yMinReal()) + " " + MicroVoltsSymbol, ct, ct.yMinReal(), 0);

    // Draw vertical axis lines.
    int tMax = qFloor(ct.xMaxReal());
    for (int t = qCeil(ct.xMinReal()); t <= tMax; ++t) {
        (t == 0) ? painter.setPen(Qt::white) : painter.setPen(Qt::darkGray);

        // For tScale of 2, 4, or 6 ms, draw a vertical line every 1 ms.
        // For tScale of 10 ms, draw a vertical line every 2 ms.
        // For tScale of 16 or 20 ms, draw a vertical line every 4 ms.
        int divisor = 1;
        switch ((int) tScale) {
        case 2:
        case 4:
        case 6:
            divisor = 1;
            break;

        case 10:
            divisor = 2;
            break;

        case 16:
        case 20:
            divisor = 4;
            break;
        }

        // Only draw a vertical line at the far-left border t, the far-right border t, or a t divisible by divisor.
        // For example, don't draw t = 3 ms with tScale of 20 ms (divisor = 4), but do draw t = 4 ms.
        if (t != ct.xMinReal() && t != ct.xMaxReal() && t % divisor != 0)
            continue;  // This t line is not important enough to draw, so move on to next iteration of for loop.

        plotDecorator.drawVerticalAxisLine(ct, t);

        // Write time axis labels.
        painter.setPen(Qt::white);
        plotDecorator.drawLabeledTickMarkBottom(QString::number(t) + ((t == tMax) ? " ms" : ""), ct, t, 0, t == tMax);
    }

    // Draw horizonal threshold line.
    double vThreshold = 0.0;
    if (channel) {
        vThreshold = channel->getSpikeThreshold();
    }
    painter.setPen(Qt::red);
    plotDecorator.drawHorizontalAxisLine(ct, vThreshold);
    plotDecorator.drawLabeledTickMarkLeft(vThreshold, ct, vThreshold, 0);

    // Write RMS value to display.
    const int textBoxWidth = 280;
    const int textBoxHeight = painter.fontMetrics().height();
    QString rmsText = "RMS: " + QString::number(latestRmsCalculation, 'f', (latestRmsCalculation < 9.95) ? 1 : 0) +
            " " + MicroVoltsSymbol;
    if (autoThresholdActive) {
        rmsText += "  " + QString(QChar(0x03C3)) + ": ";
        if (latestSigmaCalculation >= 0.0) {
            rmsText += QString::number(latestSigmaCalculation, 'f', (latestSigmaCalculation < 9.95) ? 1 : 0) +
                    " " + MicroVoltsSymbol;
        } else {
            rmsText += "--";
        }
    }
    if (latestSpikeRateCalculation > 0) {
        rmsText += "  " + QString::number(latestSpikeRateCalculation);
        if (latestSpikeRateCalculation == 1) {
            rmsText += " spike/s";
        } else {
            rmsText += " spikes/s";
        }
    }
    painter.setPen(Qt::darkGreen);
    painter.drawText(scopeFrame.left() + 6, scopeFrame.top() + 5, textBoxWidth, textBoxHeight,
                     Qt::AlignLeft | Qt::AlignTop, rmsText);

    // Write the number of non-artifact spikes now in the scope assigned to each unit that has boxes, and unsorted.
    if (history && history->discriminator.isActive()) {
        int counts[SpikeDiscriminator::NumUnits + 1] = {};
        for (int unitId : history->unitIds) {
            if (unitId >= 0 && unitId <= SpikeDiscriminator::NumUnits) ++counts[unitId];
        }
        int x = scopeFrame.left() + 6;
        const int y = scopeFrame.top() + 5 + textBoxHeight;
        const int spacing = painter.fontMetrics().horizontalAdvance("  ");
        for (int unit = 1; unit <= SpikeDiscriminator::NumUnits + 1; ++unit) {
            QString text;
            if (unit <= SpikeDiscriminator::NumUnits) {
                if (history->discriminator.boxes[unit - 1].empty()) continue;
                text = "U" + QString::number(unit) + ": " + QString::number(counts[unit]);
                painter.setPen(unitColor(unit));
            } else {
                text = tr("Unsorted: ") + QString::number(counts[0]);
                painter.setPen(Qt::gray);
            }
            const int width = painter.fontMetrics().horizontalAdvance(text);
            painter.drawText(x, y, width, textBoxHeight, Qt::AlignLeft | Qt::AlignTop, text);
            x += width + spacing;
        }
    }

    QStylePainter stylePainter(this);
    stylePainter.drawImage(0, 0, image);
}

void SpikePlot::closeEvent(QCloseEvent *event)
{
    event->accept();
}

void SpikePlot::mousePressEvent(QMouseEvent* event)
{
    if (drawBoxesMode && history) {
        updateCoordinateTranslator();
        const QPoint pos = event->position().toPoint();
        int unit, index, edges;
        if (event->button() == Qt::LeftButton && dragMode == DragNone) {
            if (hitTestBox(pos, unit, index, edges)) {
                // Edit an existing box: drag an edge or corner to resize it, or its inside to move it.
                dragUnit = unit;
                dragBoxIndex = index;
                dragEdges = edges;
                dragOriginalBox = history->discriminator.boxes[unit - 1][index];
                dragStartReal = realPointFromScreen(pos);
                dragMode = (edges != 0) ? DragResizeBox : DragMoveBox;
            } else if (scopeFrame.contains(pos)) {
                // Start a new box for the active unit.
                dragStartReal = realPointFromScreen(pos);
                DiscriminatorBox box{dragStartReal.x(), dragStartReal.x(), dragStartReal.y(), dragStartReal.y()};
                std::vector<DiscriminatorBox>& boxes = history->discriminator.boxes[activeUnit - 1];
                boxes.push_back(box);
                dragUnit = activeUnit;
                dragBoxIndex = (int) boxes.size() - 1;
                dragEdges = 0;
                dragOriginalBox = box;
                dragMode = DragNewBox;
                classifySnippets();
            }
        } else if (event->button() == Qt::RightButton) {
            if (dragMode != DragNone) {
                cancelDrag();  // Right-click during a drag cancels it.
            } else if (hitTestBox(pos, unit, index, edges)) {
                std::vector<DiscriminatorBox>& boxes = history->discriminator.boxes[unit - 1];
                boxes.erase(boxes.begin() + index);
                classifySnippets();
            }
            updateCursorShape(pos);
        }
        update();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        if (scopeFrame.contains(event->pos()) && !autoThresholdActive) {
            updateCoordinateTranslator();
            int newThreshold = qRound(ct.realYFromScreenY(event->pos().y()));
            if (channel) {
                emit manualThresholdRequested(newThreshold);
            }
            update();
        } else {
            QWidget::mousePressEvent(event);
        }
    } else {
        QWidget::mousePressEvent(event);
    }
}

void SpikePlot::mouseMoveEvent(QMouseEvent* event)
{
    if (!drawBoxesMode || !history) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    updateCoordinateTranslator();
    const QPoint pos = event->position().toPoint();
    if (dragMode == DragNone) {
        updateCursorShape(pos);
        return;
    }

    std::vector<DiscriminatorBox>& boxes = history->discriminator.boxes[dragUnit - 1];
    if (dragBoxIndex < 0 || dragBoxIndex >= (int) boxes.size()) {
        dragMode = DragNone;
        return;
    }
    DiscriminatorBox& box = boxes[dragBoxIndex];
    const QPointF p = realPointFromScreen(pos);
    double t1 = 0.0, t2 = 0.0, v1 = 0.0, v2 = 0.0;
    switch (dragMode) {
    case DragNewBox:
        t1 = dragStartReal.x();
        t2 = p.x();
        v1 = dragStartReal.y();
        v2 = p.y();
        break;
    case DragMoveBox:
        t1 = dragOriginalBox.tMin + (p.x() - dragStartReal.x());
        t2 = dragOriginalBox.tMax + (p.x() - dragStartReal.x());
        v1 = dragOriginalBox.vMin + (p.y() - dragStartReal.y());
        v2 = dragOriginalBox.vMax + (p.y() - dragStartReal.y());
        break;
    case DragResizeBox:
        t1 = (dragEdges & EdgeLeft) ? p.x() : dragOriginalBox.tMin;
        t2 = (dragEdges & EdgeRight) ? p.x() : dragOriginalBox.tMax;
        v1 = (dragEdges & EdgeBottom) ? p.y() : dragOriginalBox.vMin;
        v2 = (dragEdges & EdgeTop) ? p.y() : dragOriginalBox.vMax;
        break;
    case DragNone:
        return;
    }
    box = DiscriminatorBox{std::min(t1, t2), std::max(t1, t2), std::min(v1, v2), std::max(v1, v2)};
    classifySnippets();
    update();
}

void SpikePlot::mouseReleaseEvent(QMouseEvent* event)
{
    if (!drawBoxesMode || !history || event->button() != Qt::LeftButton || dragMode == DragNone) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    updateCoordinateTranslator();

    // Discard a new or resized box less than 3 pixels wide or high (e.g., a plain click).
    std::vector<DiscriminatorBox>& boxes = history->discriminator.boxes[dragUnit - 1];
    if ((dragMode == DragNewBox || dragMode == DragResizeBox) &&
            dragBoxIndex >= 0 && dragBoxIndex < (int) boxes.size()) {
        QRect r = boxScreenRect(boxes[dragBoxIndex]);
        if (r.width() < 3 || r.height() < 3) {
            boxes.erase(boxes.begin() + dragBoxIndex);
        }
    }
    dragMode = DragNone;
    classifySnippets();
    updateCursorShape(event->position().toPoint());
    update();
}

void SpikePlot::wheelEvent(QWheelEvent* event)
{
    bool shiftHeld = event->modifiers() & Qt::ShiftModifier;
    bool controlHeld = event->modifiers() & Qt::ControlModifier;
    int delta = event->angleDelta().y();

    if (!shiftHeld && !controlHeld) {
        if (delta > 0) {
            state->yScaleSpikeScope->decrementIndex();
        } else if (delta < 0) {
            state->yScaleSpikeScope->incrementIndex();
        }
    } else if (shiftHeld && !controlHeld) {
        if (delta > 0) {
            state->tScaleSpikeScope->decrementIndex();
        } else if (delta < 0) {
            state->tScaleSpikeScope->incrementIndex();
        }
    } else if (!shiftHeld && controlHeld && !autoThresholdActive) {
        if (channel && delta != 0) {
            emit manualThresholdRequested(channel->getSpikeThreshold() + (delta > 0 ? 5 : -5));
        }
    }
}

void SpikePlot::keyPressEvent(QKeyEvent* event)
{
    if (!(event->isAutoRepeat())) { // Ignore additional 'keypresses' from auto-repeat if key is held down.
        switch (event->key()) {

        case Qt::Key_Comma:
        case Qt::Key_Less:
            state->tScaleSpikeScope->decrementIndex();
            break;

        case Qt::Key_Period:
        case Qt::Key_Greater:
            state->tScaleSpikeScope->incrementIndex();
            break;

        case Qt::Key_Minus:
        case Qt::Key_Underscore:
            state->yScaleSpikeScope->incrementIndex();
            break;

        case Qt::Key_Plus:
        case Qt::Key_Equal:
            state->yScaleSpikeScope->decrementIndex();
            break;

        case Qt::Key_Delete:
            clearSpikes();
            break;

        case Qt::Key_Escape:
            cancelDrag();  // Cancel a box draw/move/resize in progress.
            break;
        }
    }
}

void SpikePlot::resizeEvent(QResizeEvent*) {
    image = QImage(size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::black);
    update();
}

bool SpikePlot::updateWaveforms(WaveformFifo* waveformFifo, int numSamples)
{
    if (!channel || !history)
        return false;

    if (!waveformFifo->gpuWaveformPresent(channel->getNativeNameString() + "|HIGH")) return false;

    uint16_t* spikeRaster = waveformFifo->getDigitalWaveformPointer(channel->getNativeNameString() + "|SPK");
    GpuWaveformAddress waveformAddress = waveformFifo->getGpuWaveformAddress(channel->getNativeNameString() + "|HIGH");

    if (!spikeRaster || waveformAddress.waveformIndex < 0) return false;

    int offset = samplesPostDetect - 1;
    int tStart = -offset;
    int numWordsInMemory = waveformFifo->numWordsInMemory(WaveformFifo::ReaderDisplay);
    if (offset > numWordsInMemory) {
        tStart = 0;
    }
    bool showArtifacts = state->artifactsShown->getValue();
    int numSpikesDisplayed = (int) state->numSpikesDisplayed->getNumericValue();
    int spikeId;
    for (int t = tStart; t < numSamples - offset; ++t) {
        spikeId = (int) waveformFifo->getDigitalData(WaveformFifo::ReaderDisplay, spikeRaster, t);
        if (spikeId != SpikeIdNoSpike && (t - samplesPreDetect >= -numWordsInMemory)) {
            if (showArtifacts || spikeId != SpikeIdLikelyArtifact) {
                std::vector<float> newSnippet(samplesPreDetect + samplesPostDetect);
                int index = 0;
                for (int i = t - samplesPreDetect; i < t + samplesPostDetect; ++i) {
                    newSnippet[index++] = waveformFifo->getGpuAmplifierData(WaveformFifo::ReaderDisplay, waveformAddress, i);
                }
                const int unitId = (spikeId == (int) SpikeIdLikelyArtifact) ? -1 :
                        history->discriminator.classify(newSnippet, -samplesPreDetect * tStepMsec, tStepMsec);
                history->snippets.push_back(newSnippet);
                history->spikeIds.push_back(spikeId);
                history->unitIds.push_back(unitId);
                while ((int) history->snippets.size() > numSpikesDisplayed) {
                    history->snippets.pop_front();
                    history->spikeIds.pop_front();
                    history->unitIds.pop_front();
                }
            }
        }
    }

    // Calculate RMS level from recent waveform data.
    latestRmsCalculation = 0.0;
    latestSpikeRateCalculation = 0;
    if (numWordsInMemory > 0) {
        int numWordsForRms = std::min(numWordsInMemory, (int)ceil(state->sampleRate->getNumericValue()));  // Last one second of data.
        int numSamples = 0;
        int numSpikes = 0;
        double sumOfSquares = 0.0;
        for (int t = -numWordsForRms; t < 0; ++t) {
            float sample = waveformFifo->getGpuAmplifierData(WaveformFifo::ReaderDisplay, waveformAddress, t);
            sumOfSquares += sample * sample;
            int spikeId = waveformFifo->getDigitalData(WaveformFifo::ReaderDisplay, spikeRaster, t);
            if (spikeId != SpikeIdNoSpike && spikeId != SpikeIdLikelyArtifact) {
                ++numSpikes;
            }
            ++numSamples;
        }
        latestRmsCalculation = sqrt(sumOfSquares / (double)numSamples);
        latestSpikeRateCalculation = numSpikes;
    }

    update();
    return true;
}

void SpikePlot::setAutoThresholdActive(bool active)
{
    autoThresholdActive = active;
    if (!active) latestSigmaCalculation = -1.0;
    update();
}

void SpikePlot::clearSpikes()
{
    if (!history) return;
    history->snippets.clear();
    history->spikeIds.clear();
    history->unitIds.clear();
    update();
}

void SpikePlot::takeSnapshot()
{
    if (!history) return;
    history->snapshotSnippets = history->snippets;
    history->snapshotSpikeIds = history->spikeIds;
    update();
}

void SpikePlot::clearSnapshot()
{
    if (!history) return;
    history->snapshotSnippets.clear();
    history->snapshotSpikeIds.clear();
    update();
}

void SpikePlot::updateCoordinateTranslator()
{
    double tMax = state->tScaleSpikeScope->getNumericValue();
    double tMin = -tMax / 2.0;
    double vScale = state->yScaleSpikeScope->getNumericValue();
    ct.set(scopeFrame, tMin, tMax, -vScale, vScale);
}

void SpikePlot::setDrawBoxesMode(bool enabled)
{
    if (!enabled) cancelDrag();
    drawBoxesMode = enabled;
    updateCursorShape(mapFromGlobal(QCursor::pos()));
    update();
}

void SpikePlot::setActiveUnit(int unit)
{
    activeUnit = qBound(1, unit, SpikeDiscriminator::NumUnits);
    update();
}

void SpikePlot::setShowUnsorted(bool show)
{
    showUnsorted = show;
    update();
}

void SpikePlot::clearUnitBoxes(int unit)
{
    if (!history || unit < 1 || unit > SpikeDiscriminator::NumUnits) return;
    cancelDrag();
    history->discriminator.boxes[unit - 1].clear();
    classifySnippets();
    update();
}

void SpikePlot::clearAllUnitBoxes()
{
    if (!history) return;
    cancelDrag();
    for (int u = 0; u < SpikeDiscriminator::NumUnits; ++u) {
        history->discriminator.boxes[u].clear();
    }
    classifySnippets();
    update();
}

QColor SpikePlot::unitColor(int unit)
{
    switch (unit) {
    case 1: return QColor(255, 255, 0);    // Yellow
    case 2: return QColor(0, 255, 0);      // Green
    case 3: return QColor(0, 255, 255);    // Cyan
    case 4: return QColor(255, 0, 255);    // Magenta
    default: return QColor(128, 128, 128);
    }
}

// Screen rectangle of a box, using the same coordinate mapping as the waveforms.
QRect SpikePlot::boxScreenRect(const DiscriminatorBox& box) const
{
    return QRect(QPoint(ct.screenXFromRealX(box.tMin), ct.screenYFromRealY(box.vMax)),
                 QPoint(ct.screenXFromRealX(box.tMax), ct.screenYFromRealY(box.vMin)));
}

// Find the box under screen position pos, checking the active unit's boxes first, then the other units'; within
// a unit, the most recently drawn box first. edges is set to the EdgeLeft/Right/Top/Bottom flags of the edges
// (or corner) within a few pixels of pos, or 0 if pos is inside the box away from its edges.
bool SpikePlot::hitTestBox(const QPoint& pos, int& unit, int& index, int& edges) const
{
    if (!history) return false;
    const int Tolerance = 4;  // pixels
    for (int n = 0; n < SpikeDiscriminator::NumUnits; ++n) {
        const int u = (n == 0) ? activeUnit : ((n < activeUnit) ? n : n + 1);
        const std::vector<DiscriminatorBox>& boxes = history->discriminator.boxes[u - 1];
        for (int i = (int) boxes.size() - 1; i >= 0; --i) {
            const QRect r = boxScreenRect(boxes[i]);
            if (!r.adjusted(-Tolerance, -Tolerance, Tolerance, Tolerance).contains(pos)) continue;
            int e = 0;
            if (qAbs(pos.x() - r.left()) <= Tolerance) e |= EdgeLeft;
            else if (qAbs(pos.x() - r.right()) <= Tolerance) e |= EdgeRight;
            if (qAbs(pos.y() - r.top()) <= Tolerance) e |= EdgeTop;
            else if (qAbs(pos.y() - r.bottom()) <= Tolerance) e |= EdgeBottom;
            unit = u;
            index = i;
            edges = e;
            return true;
        }
    }
    return false;
}

// Real (ms, uV) coordinates of a screen position, limited to the plotted range.
QPointF SpikePlot::realPointFromScreen(const QPoint& pos) const
{
    return QPointF(qBound(ct.xMinReal(), ct.realXFromScreenX(pos.x()), ct.xMaxReal()),
                   qBound(ct.yMinReal(), ct.realYFromScreenY(pos.y()), ct.yMaxReal()));
}

// Reclassify every snippet in the displayed channel's history (after its boxes change).
void SpikePlot::classifySnippets()
{
    if (!history) return;
    const double t0Msec = -samplesPreDetect * tStepMsec;
    history->unitIds.resize(history->snippets.size());
    for (int i = 0; i < (int) history->snippets.size(); ++i) {
        history->unitIds[i] = (history->spikeIds[i] == (int) SpikeIdLikelyArtifact) ? -1 :
                history->discriminator.classify(history->snippets[i], t0Msec, tStepMsec);
    }
}

// Abandon a box draw/move/resize in progress: a new box is removed, and an edited box gets its original extent.
void SpikePlot::cancelDrag()
{
    if (dragMode == DragNone) return;
    if (history) {
        std::vector<DiscriminatorBox>& boxes = history->discriminator.boxes[dragUnit - 1];
        if (dragBoxIndex >= 0 && dragBoxIndex < (int) boxes.size()) {
            if (dragMode == DragNewBox) boxes.erase(boxes.begin() + dragBoxIndex);
            else boxes[dragBoxIndex] = dragOriginalBox;
        }
    }
    dragMode = DragNone;
    classifySnippets();
    update();
}

void SpikePlot::updateCursorShape(const QPoint& pos)
{
    if (!drawBoxesMode || !history) {
        unsetCursor();
        return;
    }
    int unit, index, edges;
    if (hitTestBox(pos, unit, index, edges)) {
        const bool horizontal = edges & (EdgeLeft | EdgeRight);
        const bool vertical = edges & (EdgeTop | EdgeBottom);
        if (horizontal && vertical) {
            const bool mainDiagonal = ((edges & EdgeLeft) && (edges & EdgeTop)) || ((edges & EdgeRight) && (edges & EdgeBottom));
            setCursor(mainDiagonal ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
        } else if (horizontal) {
            setCursor(Qt::SizeHorCursor);
        } else if (vertical) {
            setCursor(Qt::SizeVerCursor);
        } else {
            setCursor(Qt::SizeAllCursor);
        }
    } else if (scopeFrame.contains(pos)) {
        setCursor(Qt::CrossCursor);
    } else {
        unsetCursor();
    }
}
