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

#ifndef DIGITALDISPLAYDIALOG_H
#define DIGITALDISPLAYDIALOG_H

#include <QtWidgets>
#include <QDialog>

class SystemState;

// Display-only settings for board digital input/output channels: line or block plot style, inverted (active-low)
// display, and onset/offset markers and active-state shading overlaid across all waveform plots.
class DigitalDisplayDialog : public QDialog
{
    Q_OBJECT
public:
    explicit DigitalDisplayDialog(SystemState* state_, QWidget *parent = nullptr);

private slots:
    void applySettings();
    void setAllLine();
    void setAllBlock();

private:
    SystemState* state;

    struct Row {
        QString nativeName;
        QComboBox *styleComboBox;
        QCheckBox *invertCheckBox;
        QComboBox *edgesComboBox;
        QCheckBox *shadeCheckBox;
    };
    QVector<Row> rows;

    QDialogButtonBox *buttonBox;

    void setAllStyles(const QString& style);
};

#endif // DIGITALDISPLAYDIALOG_H
