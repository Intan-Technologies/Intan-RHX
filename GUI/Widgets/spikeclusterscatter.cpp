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

#include <QtWidgets>
#include <algorithm>
#include <cmath>
#include <vector>
#include "spikediscriminator.h"
#include "spikeclusterstore.h"
#include "spikeclusterscatter.h"

static const int ScatterSize = 360;
static const qint64 RefreshIntervalMsec = 100;
static const double DefaultYaw = -0.6;
static const double DefaultPitch = 0.35;
static const double RadiansPerPixel = 0.01;
static const double MaxPitch = 1.5607;  // Just under 90 degrees.

SpikeClusterScatter::SpikeClusterScatter(SpikeClusterStore* store_, QWidget *parent) :
    QWidget(parent),
    store(store_),
    yaw(DefaultYaw),
    pitch(DefaultPitch),
    zoom(1.0),
    drawnSerial(-1)
{
    setBackgroundRole(QPalette::Window);
    setAutoFillBackground(true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    setToolTip(tr("Spikes of this channel in principal component space, colored by automatic unit (gray: unsorted). ") +
               tr("Drag to rotate, turn the wheel to zoom, double-click to reset the view."));

    image = QImage(size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::black);
    refreshTimer.start();
}

void SpikeClusterScatter::setChannel(const std::string& channelName_)
{
    if (channelName == channelName_) return;
    channelName = channelName_;
    drawnSerial = -1;
    update();
}

void SpikeClusterScatter::refresh()
{
    if (!isVisible() || refreshTimer.elapsed() < RefreshIntervalMsec) return;
    int serial = -1;
    store->scatterPoints(channelName, serial);
    if (serial != drawnSerial) update();
}

QSize SpikeClusterScatter::minimumSizeHint() const
{
    return QSize(ScatterSize, ScatterSize);
}

QSize SpikeClusterScatter::sizeHint() const
{
    return QSize(ScatterSize, ScatterSize);
}

void SpikeClusterScatter::resetView()
{
    yaw = DefaultYaw;
    pitch = DefaultPitch;
    zoom = 1.0;
    update();
}

void SpikeClusterScatter::paintEvent(QPaintEvent* /* event */)
{
    QPainter painter(&image);
    painter.fillRect(rect(), QBrush(Qt::black));
    painter.setPen(Qt::darkGray);
    painter.drawRect(QRect(0, 0, width() - 1, height() - 1));

    int serial = -1;
    const std::vector<SpikeClusterPoint>* points = store->scatterPoints(channelName, serial);
    drawnSerial = serial;
    refreshTimer.restart();

    if (!points) {
        painter.setPen(Qt::gray);
        painter.drawText(rect(), Qt::AlignCenter, tr("No automatic units on this channel"));
    } else {
        const int numPoints = (int) points->size();

        // Common scale for the three axes, from the bulk of the points (a few outliers may fall outside).
        double extent = 1.0;
        if (numPoints > 0) {
            std::vector<float> reach(numPoints);
            for (int i = 0; i < numPoints; ++i) {
                const float* s = (*points)[i].scores;
                reach[i] = std::max(std::fabs(s[0]), std::max(std::fabs(s[1]), std::fabs(s[2])));
            }
            const int index = std::min(numPoints - 1, (int) (0.98 * numPoints));
            std::nth_element(reach.begin(), reach.begin() + index, reach.end());
            extent = std::max(1.2 * (double) reach[index], 1.0e-6);
        }

        const double cosYaw = std::cos(yaw);
        const double sinYaw = std::sin(yaw);
        const double cosPitch = std::cos(pitch);
        const double sinPitch = std::sin(pitch);
        const double centerX = 0.5 * width();
        const double centerY = 0.5 * height();
        const double pixelsPerUnit = zoom * 0.42 * std::min(width(), height()) / extent;
        // Orthographic projection after rotating about the vertical axis (yaw), then the horizontal axis (pitch).
        auto project = [&](double x, double y, double z) {
            const double xr = cosYaw * x + sinYaw * z;
            const double zr = -sinYaw * x + cosYaw * z;
            const double yr = cosPitch * y - sinPitch * zr;
            return QPointF(centerX + pixelsPerUnit * xr, centerY - pixelsPerUnit * yr);
        };

        // Axes of the three principal components.
        const QPointF origin = project(0.0, 0.0, 0.0);
        const char* axisNames[3] = {"PC1", "PC2", "PC3"};
        for (int axis = 0; axis < 3; ++axis) {
            const QPointF end = project((axis == 0) ? extent : 0.0, (axis == 1) ? extent : 0.0, (axis == 2) ? extent : 0.0);
            painter.setPen(QColor(90, 90, 90));
            painter.drawLine(origin, end);
            painter.setPen(QColor(150, 150, 150));
            painter.drawText(end + QPointF(3.0, -3.0), axisNames[axis]);
        }

        // Points, unsorted first so that units are drawn on top of them.
        QVector<QPointF> projected[SpikeDiscriminator::NumUnits + 1];
        for (int i = 0; i < numPoints; ++i) {
            const SpikeClusterPoint& point = (*points)[i];
            const int unit = (point.unit <= SpikeDiscriminator::NumUnits) ? point.unit : 0;
            projected[unit].append(project(point.scores[0], point.scores[1], point.scores[2]));
        }
        painter.setClipRect(rect().adjusted(1, 1, -1, -1));
        for (int unit = 0; unit <= SpikeDiscriminator::NumUnits; ++unit) {
            if (projected[unit].isEmpty()) continue;
            QPen pen((unit == 0) ? QColor(110, 110, 110) : SpikeDiscriminator::unitColor(unit));
            pen.setWidth(2);
            painter.setPen(pen);
            painter.drawPoints(projected[unit].constData(), (int) projected[unit].size());
        }
        painter.setClipping(false);

        // Number of points shown for each unit.
        int x = 6;
        const int y = 4;
        const int textHeight = painter.fontMetrics().height();
        const int spacing = painter.fontMetrics().horizontalAdvance("  ");
        for (int unit = 1; unit <= SpikeDiscriminator::NumUnits + 1; ++unit) {
            const int index = (unit <= SpikeDiscriminator::NumUnits) ? unit : 0;
            if (index != 0 && projected[index].isEmpty()) continue;
            QString text;
            if (index != 0) {
                text = "U" + QString::number(unit) + ": " + QString::number(projected[index].size());
                painter.setPen(SpikeDiscriminator::unitColor(unit));
            } else {
                text = tr("Unsorted: ") + QString::number(projected[0].size());
                painter.setPen(Qt::gray);
            }
            const int textWidth = painter.fontMetrics().horizontalAdvance(text);
            painter.drawText(x, y, textWidth, textHeight, Qt::AlignLeft | Qt::AlignTop, text);
            x += textWidth + spacing;
        }
    }

    QStylePainter stylePainter(this);
    stylePainter.drawImage(0, 0, image);
}

void SpikeClusterScatter::resizeEvent(QResizeEvent* /* event */)
{
    image = QImage(size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::black);
    update();
}

void SpikeClusterScatter::mousePressEvent(QMouseEvent* event)
{
    lastMousePosition = event->position().toPoint();
}

void SpikeClusterScatter::mouseMoveEvent(QMouseEvent* event)
{
    if (!(event->buttons() & Qt::LeftButton)) return;
    const QPoint position = event->position().toPoint();
    yaw += RadiansPerPixel * (position.x() - lastMousePosition.x());
    pitch = qBound(-MaxPitch, pitch + RadiansPerPixel * (position.y() - lastMousePosition.y()), MaxPitch);
    lastMousePosition = position;
    update();
}

void SpikeClusterScatter::mouseDoubleClickEvent(QMouseEvent* /* event */)
{
    resetView();
}

void SpikeClusterScatter::wheelEvent(QWheelEvent* event)
{
    const int delta = event->angleDelta().y();
    if (delta == 0) return;
    zoom = qBound(0.2, zoom * std::pow(1.1, delta / 120.0), 20.0);
    update();
}
