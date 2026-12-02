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

#include "systemstate.h"
#include "signalsources.h"
#include "channel.h"
#include "digitaldisplaydialog.h"

DigitalDisplayDialog::DigitalDisplayDialog(SystemState* state_, QWidget *parent) :
    QDialog(parent),
    state(state_)
{
    QGridLayout *grid = new QGridLayout;
    int gridRow = 0;
    grid->addWidget(new QLabel(tr("<b>Channel</b>"), this), gridRow, 0);
    grid->addWidget(new QLabel(tr("<b>Plot Style</b>"), this), gridRow, 1);
    grid->addWidget(new QLabel(tr("<b>Invert</b>"), this), gridRow, 2, Qt::AlignHCenter);
    grid->addWidget(new QLabel(tr("<b>Overlay Markers</b>"), this), gridRow, 3);
    grid->addWidget(new QLabel(tr("<b>Shade Active</b>"), this), gridRow, 4, Qt::AlignHCenter);
    ++gridRow;

    for (int g = 0; g < state->signalSources->numBaseGroups(); ++g) {
        SignalGroup* group = state->signalSources->baseGroupByIndex(g);
        if (!group) continue;
        for (int c = 0; c < group->numChannels(); ++c) {
            Channel* channel = group->channelByIndex(c);
            if (!channel || !channel->isDigital()) continue;

            Row row;
            row.nativeName = channel->getNativeName();

            QString labelText = channel->getNativeName();
            if (channel->getCustomName() != channel->getNativeName()) labelText += " (" + channel->getCustomName() + ")";
            QLabel *swatch = new QLabel(this);
            QPixmap swatchPixmap(12, 12);
            swatchPixmap.fill(channel->getColor());
            swatch->setPixmap(swatchPixmap);
            QHBoxLayout *nameLayout = new QHBoxLayout;
            nameLayout->addWidget(swatch);
            nameLayout->addWidget(new QLabel(labelText, this));
            nameLayout->addStretch();

            row.styleComboBox = new QComboBox(this);
            row.styleComboBox->addItem(tr("Line"), "Line");
            row.styleComboBox->addItem(tr("Block"), "Block");
            row.styleComboBox->setCurrentIndex(row.styleComboBox->findData(channel->getDigitalPlotStyle()));

            row.invertCheckBox = new QCheckBox(this);
            row.invertCheckBox->setChecked(channel->isDigitalInverted());
            row.invertCheckBox->setToolTip(tr("Treat low as the active state (blocks, markers, and shading)"));

            row.edgesComboBox = new QComboBox(this);
            row.edgesComboBox->addItem(tr("None"), "None");
            row.edgesComboBox->addItem(tr("Onset"), "Onset");
            row.edgesComboBox->addItem(tr("Offset"), "Offset");
            row.edgesComboBox->addItem(tr("Onset and Offset"), "Both");
            row.edgesComboBox->setCurrentIndex(row.edgesComboBox->findData(channel->getDigitalOverlayEdges()));

            row.shadeCheckBox = new QCheckBox(this);
            row.shadeCheckBox->setChecked(channel->getDigitalOverlayShade());
            row.shadeCheckBox->setToolTip(tr("Shade all plots while this line is active"));

            grid->addLayout(nameLayout, gridRow, 0);
            grid->addWidget(row.styleComboBox, gridRow, 1);
            grid->addWidget(row.invertCheckBox, gridRow, 2, Qt::AlignHCenter);
            grid->addWidget(row.edgesComboBox, gridRow, 3);
            grid->addWidget(row.shadeCheckBox, gridRow, 4, Qt::AlignHCenter);
            ++gridRow;

            rows.append(row);
        }
    }

    QWidget *gridWidget = new QWidget(this);
    gridWidget->setLayout(grid);
    QScrollArea *scrollArea = new QScrollArea(this);
    scrollArea->setWidget(gridWidget);
    scrollArea->setWidgetResizable(true);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setMinimumWidth(gridWidget->sizeHint().width() + scrollArea->verticalScrollBar()->sizeHint().width() + 4);
    scrollArea->setMinimumHeight(qMin(gridWidget->sizeHint().height() + 4, 480));

    QPushButton *allLineButton = new QPushButton(tr("All Line"), this);
    QPushButton *allBlockButton = new QPushButton(tr("All Block"), this);
    connect(allLineButton, SIGNAL(clicked()), this, SLOT(setAllLine()));
    connect(allBlockButton, SIGNAL(clicked()), this, SLOT(setAllBlock()));
    QHBoxLayout *allLayout = new QHBoxLayout;
    allLayout->addWidget(allLineButton);
    allLayout->addWidget(allBlockButton);
    allLayout->addStretch();

    QLabel *noteLabel = new QLabel(tr("Block style fills the trace while the line is active and draws a midline across the trace. "
                                      "Overlay markers and shading are drawn across all plots in all columns, in the source "
                                      "channel's color; a source does not need to be displayed. Display only: recorded data "
                                      "are not changed."), this);
    noteLabel->setWordWrap(true);

    buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
    connect(buttonBox, SIGNAL(accepted()), this, SLOT(applySettings()));
    connect(buttonBox, SIGNAL(accepted()), this, SLOT(accept()));
    connect(buttonBox, SIGNAL(rejected()), this, SLOT(reject()));
    connect(buttonBox->button(QDialogButtonBox::Apply), SIGNAL(clicked()), this, SLOT(applySettings()));

    QVBoxLayout *mainLayout = new QVBoxLayout;
    if (rows.isEmpty()) {
        mainLayout->addWidget(new QLabel(tr("No digital channels are present."), this));
    } else {
        mainLayout->addWidget(scrollArea);
        mainLayout->addLayout(allLayout);
    }
    mainLayout->addWidget(noteLabel);
    mainLayout->addWidget(buttonBox);
    setLayout(mainLayout);

    setWindowTitle(tr("Digital Channel Display"));
}

void DigitalDisplayDialog::applySettings()
{
    state->holdUpdate();
    for (const Row& row : rows) {
        Channel* channel = state->signalSources->channelByName(row.nativeName);
        if (!channel || !channel->isDigital()) continue;
        channel->setDigitalPlotStyle(row.styleComboBox->currentData().toString());
        channel->setDigitalInverted(row.invertCheckBox->isChecked());
        channel->setDigitalOverlayEdges(row.edgesComboBox->currentData().toString());
        channel->setDigitalOverlayShade(row.shadeCheckBox->isChecked());
    }
    state->releaseUpdate();
}

void DigitalDisplayDialog::setAllLine()
{
    setAllStyles("Line");
}

void DigitalDisplayDialog::setAllBlock()
{
    setAllStyles("Block");
}

void DigitalDisplayDialog::setAllStyles(const QString& style)
{
    for (const Row& row : rows) {
        row.styleComboBox->setCurrentIndex(row.styleComboBox->findData(style));
    }
}
