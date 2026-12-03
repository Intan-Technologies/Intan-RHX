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

#ifndef SPIKECLUSTERSCATTER_H
#define SPIKECLUSTERSCATTER_H

#include <QWidget>
#include <QImage>
#include <QElapsedTimer>
#include <QPoint>
#include <string>

class SpikeClusterStore;

// Rotatable 3-D scatter plot of one channel's spikes in principal component space, colored by automatic unit
// (see SpikeClusterStore). Drag to rotate, turn the wheel to zoom, double-click to reset the view.
// It only draws points the store already holds, so it reads no waveform data.
class SpikeClusterScatter : public QWidget
{
    Q_OBJECT
public:
    explicit SpikeClusterScatter(SpikeClusterStore* store_, QWidget *parent = nullptr);

    void setChannel(const std::string& channelName_);

    // Repaints if the channel's points have changed, at most about ten times per second. Cheap to call often.
    void refresh();

    QSize minimumSizeHint() const override;
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private:
    SpikeClusterStore* store;
    std::string channelName;
    QImage image;

    double yaw;    // Rotation about the vertical screen axis (radians).
    double pitch;  // Rotation about the horizontal screen axis (radians).
    double zoom;
    QPoint lastMousePosition;

    int drawnSerial;  // Store's point serial number at the last repaint.
    QElapsedTimer refreshTimer;

    void resetView();
};

#endif // SPIKECLUSTERSCATTER_H
