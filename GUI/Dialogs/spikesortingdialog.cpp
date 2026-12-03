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
#include <QSettings>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include "spikeclusterstore.h"
#include "spikeclusterscatter.h"
#include "spikesortingdialog.h"

SpikeSortingDialog:: SpikeSortingDialog(SystemState* state_, ControllerInterface* controllerInterface_,
                                        SpikeDiscriminatorStore* discriminatorStore_, QWidget *parent) :
    QDialog(parent),
    state(state_),
    controllerInterface(controllerInterface_),
    discriminatorStore(discriminatorStore_)
{
    setAcceptDrops(true);
    connect(state, SIGNAL(stateChanged()), this, SLOT(updateFromState()));

    channelName = new QLabel("", this);

    lockScopeCheckbox = new QCheckBox(tr("Lock Plot to Selected"), this);
    connect(lockScopeCheckbox, SIGNAL(clicked()), this, SLOT(toggleLock()));

    setToSelectedButton = new QPushButton(tr("Set to Selected"), this);
    connect(setToSelectedButton, SIGNAL(clicked()), this, SLOT(setToSelected()));

    thresholdSpinBox = new QSpinBox(this);
    thresholdSpinBox->setSingleStep(5);
    thresholdSpinBox->setSuffix(" " + MicroVoltsSymbol);

    // Auto threshold controls. Parameters (not the on/off state) are remembered between sessions.
    QSettings settings;
    const QString AutoThresholdToolTip =
            tr("Periodically set each channel's detection threshold to k") + QChar(0x00B7) + QChar(0x03C3) +
            tr(", where ") + QChar(0x03C3) + tr(" = median(|x|) / 0.6745 of that channel's highpass-filtered signal over the noise window. ") +
            tr("This sets the real threshold: it affects TCP spike output and saved spike events (if enabled).");

    autoThresholdCheckBox = new QCheckBox(tr("Auto Threshold (k") + QChar(0x00B7) + QChar(0x03C3) + ")", this);
    autoThresholdCheckBox->setToolTip(AutoThresholdToolTip);
    autoThresholdCheckBox->setChecked(false);  // Always start off so thresholds never change unexpectedly.
    connect(autoThresholdCheckBox, SIGNAL(clicked(bool)), this, SLOT(toggleAutoThreshold(bool)));

    autoScopeComboBox = new QComboBox(this);
    autoScopeComboBox->addItem(tr("This Channel"));          // AutoScopeThisChannel
    autoScopeComboBox->addItem(tr("All Enabled Channels"));  // AutoScopeAllEnabledChannels
    autoScopeComboBox->setCurrentIndex(qBound(0, settings.value("spikeScopeAutoThreshold/scope", 0).toInt(), 1));
    autoScopeComboBox->setToolTip(tr("Apply to the Spike Scope channel only, or to every enabled amplifier channel. ") +
                                  tr("Auto Threshold gives each channel a threshold from its own ") + QChar(0x03C3) +
                                  tr("; a manual threshold change sets the same value on all of them."));
    connect(autoScopeComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(autoThresholdScopeChanged(int)));

    autoStatusLabel = new QLabel("", this);

    autoMultiplierSpinBox = new QDoubleSpinBox(this);
    autoMultiplierSpinBox->setRange(1.0, 20.0);
    autoMultiplierSpinBox->setSingleStep(0.5);
    autoMultiplierSpinBox->setDecimals(1);
    autoMultiplierSpinBox->setValue(settings.value("spikeScopeAutoThreshold/multiplier", 4.0).toDouble());
    autoMultiplierSpinBox->setToolTip(AutoThresholdToolTip);
    connect(autoMultiplierSpinBox, SIGNAL(valueChanged(double)), this, SLOT(autoThresholdParametersChanged()));

    autoNegativeCheckBox = new QCheckBox(tr("Negative"), this);
    autoNegativeCheckBox->setChecked(settings.value("spikeScopeAutoThreshold/negative", true).toBool());
    connect(autoNegativeCheckBox, SIGNAL(clicked(bool)), this, SLOT(autoThresholdParametersChanged()));

    autoWindowSpinBox = new QDoubleSpinBox(this);
    autoWindowSpinBox->setRange(0.5, 10.0);
    autoWindowSpinBox->setSingleStep(0.5);
    autoWindowSpinBox->setDecimals(1);
    autoWindowSpinBox->setSuffix(" s");
    autoWindowSpinBox->setValue(settings.value("spikeScopeAutoThreshold/windowSeconds", 1.0).toDouble());
    autoWindowSpinBox->setToolTip(tr("Length of the most recent data used to estimate ") + QChar(0x03C3));
    connect(autoWindowSpinBox, SIGNAL(valueChanged(double)), this, SLOT(autoThresholdParametersChanged()));

    autoIntervalSpinBox = new QDoubleSpinBox(this);
    autoIntervalSpinBox->setRange(0.5, 10.0);
    autoIntervalSpinBox->setSingleStep(0.5);
    autoIntervalSpinBox->setDecimals(1);
    autoIntervalSpinBox->setSuffix(" s");
    autoIntervalSpinBox->setValue(settings.value("spikeScopeAutoThreshold/intervalSeconds", 1.0).toDouble());
    autoIntervalSpinBox->setToolTip(tr("How often the threshold is recomputed and applied"));
    connect(autoIntervalSpinBox, SIGNAL(valueChanged(double)), this, SLOT(autoThresholdParametersChanged()));

    voltageScaleComboBox = new QComboBox(this);
    state->yScaleSpikeScope->setupComboBox(voltageScaleComboBox);
    connect(voltageScaleComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(setVoltageScale(int)));

    timeScaleComboBox = new QComboBox(this);
    state->tScaleSpikeScope->setupComboBox(timeScaleComboBox);
    connect(timeScaleComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(setTimeScale(int)));

    showSpikesComboBox = new QComboBox(this);
    state->numSpikesDisplayed->setupComboBox(showSpikesComboBox);
    connect(showSpikesComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(setNumSpikesDisplayed(int)));

    clearScopeButton = new QPushButton(tr("Clear Scope"), this);
    connect(clearScopeButton, SIGNAL(clicked(bool)), this, SLOT(clearScope()));

    takeSnapshotButton = new QPushButton(tr("Take Snapshot"), this);
    connect(takeSnapshotButton, SIGNAL(clicked(bool)), this, SLOT(takeSnapshot()));

    clearSnapshotButton = new QPushButton(tr("Clear Snapshot"), this);
    connect(clearSnapshotButton, SIGNAL(clicked(bool)), this, SLOT(clearSnapshot()));

    QGroupBox *artifactSuppressionBox = new QGroupBox(tr("Artifact Suppression"), this);

    suppressionCheckBox = new QCheckBox(tr("Enable Suppression"), this);
    connect(suppressionCheckBox, SIGNAL(clicked(bool)), this, SLOT(toggleSuppressionEnabled(bool)));

    artifactsShownCheckBox = new QCheckBox(tr("Show Artifacts"), this);
    connect(artifactsShownCheckBox, SIGNAL(clicked(bool)), this, SLOT(toggleArtifactsShown(bool)));

    suppressionThresholdLabel1 = new QLabel(tr("Artifact Threshold"), this);
    suppressionThresholdSpinBox = new QSpinBox(this);
    suppressionThresholdSpinBox->setSingleStep(10);
    suppressionThresholdSpinBox->setSuffix(" " + MicroVoltsSymbol);
    state->suppressionThreshold->setupSpinBox(suppressionThresholdSpinBox);
    connect(suppressionThresholdSpinBox, SIGNAL(valueChanged(int)), this, SLOT(setSuppressionThreshold()));

    QVBoxLayout *artifactSuppressionLayout = new QVBoxLayout;
    QHBoxLayout *suppressionEnabledRow = new QHBoxLayout;
    suppressionEnabledRow->addWidget(suppressionCheckBox);
    QHBoxLayout *artifactsShownRow = new QHBoxLayout;
    artifactsShownRow->addWidget(artifactsShownCheckBox);
    QHBoxLayout *suppressionThresholdRow = new QHBoxLayout;
    suppressionThresholdRow->addWidget(suppressionThresholdLabel1);
    suppressionThresholdRow->addWidget(suppressionThresholdSpinBox);
    suppressionThresholdRow->addStretch(1);
    artifactSuppressionLayout->addLayout(suppressionEnabledRow);
    artifactSuppressionLayout->addLayout(artifactsShownRow);
    artifactSuppressionLayout->addLayout(suppressionThresholdRow);

    artifactSuppressionBox->setLayout(artifactSuppressionLayout);

    // Currently, deactivated any user hoop selection.
    //QGroupBox *hoopSpikeSortingBox = new QGroupBox("Hoop Spike Sorting", this);
    //QCheckBox *useHoopsCheckBox = new QCheckBox("Hoop Sorting Enabled", this);

//    QVBoxLayout *hoopSpikeSortingLayout = new QVBoxLayout;
//    hoopSpikeSortingLayout->addWidget(useHoopsCheckBox);
//    hoopSpikeSortingBox->setLayout(hoopSpikeSortingLayout);

//    unitTabWidget = new QTabWidget;

//    for (int unit = 0; unit < 4; unit++) {
//        QWidget *page = new QWidget(this);
//        QVBoxLayout *pageLayout = new QVBoxLayout;
//        for (int hoop = 0; hoop < 4; hoop++) {
//            QGroupBox *hoopGroupBox = new QGroupBox(this);

//            hoopEnabledCheckBoxes.append(new QCheckBox("Hoop " + QString::number(hoop + 1), this));

//            QHBoxLayout *rowA = new QHBoxLayout;
//            QLabel *labelA = new QLabel("A: ");
//            rowA->addWidget(labelA);

//            tALabels.append(new QLabel("tA"));
//            rowA->addWidget(tALabels[unit * 4 + hoop]);

//            vALabels.append(new QLabel("vA"));
//            rowA->addWidget(vALabels[unit * 4 + hoop]);

//            QHBoxLayout *rowB = new QHBoxLayout;
//            QLabel *labelB = new QLabel("B: ");
//            rowB->addWidget(labelB);

//            tBLabels.append(new QLabel("tB"));
//            rowB->addWidget(tBLabels[unit * 4 + hoop]);

//            vBLabels.append(new QLabel("vB"));
//            rowB->addWidget(vBLabels[unit * 4 + hoop]);

//            QVBoxLayout *hoopLayout = new QVBoxLayout;
//            hoopLayout->addWidget(hoopEnabledCheckBoxes[unit * 4 + hoop]);
//            hoopLayout->addLayout(rowA);
//            hoopLayout->addLayout(rowB);

//            hoopGroupBox->setLayout(hoopLayout);
//            pageLayout->addWidget(hoopGroupBox);
//        }
//        page->setLayout(pageLayout);
//        unitTabWidget->addTab(page, "Unit " + QString::number(unit + 1));
//    }

    loadSpikeSortingParametersButton = new QPushButton(tr("Load Detection Parameters"), this);
    connect(loadSpikeSortingParametersButton, SIGNAL(clicked(bool)), this, SLOT(loadSpikeSortingParameters()));

    saveSpikeSortingParametersButton = new QPushButton(tr("Save Detection Parameters"), this);
    connect(saveSpikeSortingParametersButton, SIGNAL(clicked(bool)), this, SLOT(saveSpikeSortingParameters()));

    spikePlot = new SpikePlot(state, discriminatorStore_, this);
    connect(spikePlot, SIGNAL(manualThresholdRequested(int)), this, SLOT(setVoltageThreshold(int)));

    // Unit discriminator controls. Units color the Spike Scope traces and can be selected in the ISI and PSTH tools.
    // They never affect recorded data, and boxes are not saved.
    const QString DiscriminatorToolTip =
            tr("Define up to 4 units on this channel with voltage/time boxes. A spike belongs to a unit if its waveform ") +
            tr("passes through every box of that unit; if it qualifies for several units, the lowest-numbered unit wins. ") +
            tr("Units can be selected in the ISI and PSTH tools; editing a channel's boxes restarts those tools for that channel. ") +
            tr("This does not change spike detection, audio, TCP output, or recorded data, and boxes are not saved.");

    drawBoxesCheckBox = new QCheckBox(tr("Draw Boxes"), this);
    drawBoxesCheckBox->setToolTip(tr("While checked, the mouse edits boxes in the scope: drag to draw a box for the selected unit, ") +
                                  tr("drag a box to move it, drag its edge or corner to resize it, right-click it to delete it ") +
                                  tr("(Esc cancels a drag). Clicking the scope does not set the threshold while this is checked."));
    connect(drawBoxesCheckBox, SIGNAL(toggled(bool)), this, SLOT(toggleDrawBoxes(bool)));

    unitButtonGroup = new QButtonGroup(this);
    unitButtonGroup->setExclusive(true);
    QHBoxLayout *unitButtonRow = new QHBoxLayout;
    unitButtonRow->addWidget(new QLabel(tr("Unit"), this));
    for (int unit = 1; unit <= SpikeDiscriminator::NumUnits; ++unit) {
        QToolButton *unitButton = new QToolButton(this);
        unitButton->setText(QString::number(unit));
        unitButton->setIcon(SpikeDiscriminator::swatchIcon(SpikeDiscriminator::unitColor(unit)));
        unitButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        unitButton->setCheckable(true);
        unitButton->setToolTip(tr("Draw new boxes for unit ") + QString::number(unit));
        unitButtonGroup->addButton(unitButton, unit);
        unitButtonRow->addWidget(unitButton);
    }
    unitButtonGroup->button(1)->setChecked(true);
    connect(unitButtonGroup, SIGNAL(idClicked(int)), this, SLOT(setActiveUnit(int)));

    clearUnitButton = new QPushButton(tr("Clear Unit"), this);
    clearUnitButton->setToolTip(tr("Delete the selected unit's boxes on this channel"));
    connect(clearUnitButton, SIGNAL(clicked(bool)), this, SLOT(clearActiveUnit()));

    clearAllUnitsButton = new QPushButton(tr("Clear All"), this);
    clearAllUnitsButton->setToolTip(tr("Delete all units' boxes on this channel"));
    connect(clearAllUnitsButton, SIGNAL(clicked(bool)), this, SLOT(clearAllUnits()));

    showUnsortedCheckBox = new QCheckBox(tr("Show Unsorted"), this);
    showUnsortedCheckBox->setChecked(true);
    showUnsortedCheckBox->setToolTip(tr("Draw spikes that belong to no unit (dim gray) when this channel has boxes"));
    connect(showUnsortedCheckBox, SIGNAL(toggled(bool)), this, SLOT(toggleShowUnsorted(bool)));

    QLabel *discriminatorHintLabel = new QLabel(tr("Drag: draw  |  Drag box or edge: move or resize  |  Right-click: delete"), this);
    discriminatorHintLabel->setEnabled(false);  // Grayed-out hint text.

    QHBoxLayout *discriminatorRow1 = new QHBoxLayout;
    discriminatorRow1->addWidget(drawBoxesCheckBox);
    discriminatorRow1->addSpacing(10);
    discriminatorRow1->addLayout(unitButtonRow);
    discriminatorRow1->addStretch(1);
    discriminatorRow1->addWidget(clearUnitButton);
    discriminatorRow1->addWidget(clearAllUnitsButton);

    QHBoxLayout *discriminatorRow2 = new QHBoxLayout;
    discriminatorRow2->addWidget(showUnsortedCheckBox);
    discriminatorRow2->addSpacing(10);
    discriminatorRow2->addWidget(discriminatorHintLabel);
    discriminatorRow2->addStretch(1);

    QVBoxLayout *discriminatorColumn = new QVBoxLayout;
    discriminatorColumn->addLayout(discriminatorRow1);
    discriminatorColumn->addLayout(discriminatorRow2);
    QGroupBox *discriminatorGroup = new QGroupBox(tr("Unit Discriminator (not saved)"), this);
    discriminatorGroup->setToolTip(DiscriminatorToolTip);
    discriminatorGroup->setLayout(discriminatorColumn);

    // Automatic unit controls. Like the boxes, automatic units only color the Spike Scope traces and feed the ISI
    // and PSTH tools; unlike them, they can also color the spike rasters of the main display. They never affect
    // recorded data. Models are not saved; the options below are remembered.
    const QString AutomaticToolTip =
            tr("Sort this channel's spikes into up to 4 units automatically. Train collects spikes while running ") +
            tr("(up to 1500, fewer on slowly firing channels), reduces their waveforms to three principal components, ") +
            tr("and groups them into clusters; every later spike is then assigned to the nearest cluster, or left ") +
            tr("unsorted if it is far from all of them. The model is fixed once trained: use Retrain if the waveforms ") +
            tr("drift. While a channel has a model, it is used instead of that channel's boxes, and by the ISI and ") +
            tr("PSTH tools. With Neighbors above zero and a probe map loaded, the waveforms on the nearest sites are ") +
            tr("used as well. ") +
            tr("This is a monitoring aid, not spike sorting for analysis. It does not change spike detection, audio, ") +
            tr("TCP output, or recorded data, and models are not saved.");

    automaticTrainButton = new QPushButton(tr("Train"), this);
    automaticTrainButton->setToolTip(tr("Collect spikes on this channel and fit a model (Cancel while collecting). ") +
                                     tr("An existing model stays in use until the new one is ready."));
    connect(automaticTrainButton, SIGNAL(clicked(bool)), this, SLOT(trainAutomaticUnits()));

    automaticClearButton = new QPushButton(tr("Clear"), this);
    automaticClearButton->setToolTip(tr("Remove this channel's model; its boxes, if any, are used again"));
    connect(automaticClearButton, SIGNAL(clicked(bool)), this, SLOT(clearAutomaticUnits()));

    automaticUnitsComboBox = new QComboBox(this);
    automaticUnitsComboBox->addItem(tr("Auto"));
    for (int units = 1; units <= SpikeDiscriminator::NumUnits; ++units) {
        automaticUnitsComboBox->addItem(QString::number(units));
    }
    automaticUnitsComboBox->setCurrentIndex(qBound(0, settings.value("spikeScopeAutomaticUnits/units", 0).toInt(),
                                                   SpikeDiscriminator::NumUnits));
    automaticUnitsComboBox->setToolTip(tr("Number of units to look for at the next Train. Auto chooses it from the data; ") +
                                       tr("pick a number if Auto splits one unit or merges two."));
    connect(automaticUnitsComboBox, SIGNAL(currentIndexChanged(int)), this, SLOT(automaticUnitsOptionsChanged()));

    automaticHashCheckBox = new QCheckBox(tr("Ignore Threshold Clusters"), this);
    automaticHashCheckBox->setChecked(settings.value("spikeScopeAutomaticUnits/ignoreThresholdCluster", true).toBool());
    automaticHashCheckBox->setToolTip(tr("With Units set to Auto and a detection threshold within about 5 noise standard ") +
                                      tr("deviations, leave clusters of spikes that barely cross the threshold unsorted ") +
                                      tr("(they are usually background activity, not units). A channel with nothing else ") +
                                      tr("then has no units. Applies at the next Train."));
    automaticHashCheckBox->setEnabled(automaticUnitsComboBox->currentIndex() == 0);  // Only used with Auto.
    connect(automaticHashCheckBox, SIGNAL(clicked(bool)), this, SLOT(automaticUnitsOptionsChanged()));

    automaticNeighborsSpinBox = new QSpinBox(this);
    automaticNeighborsSpinBox->setRange(0, SpikeClusterStore::MaxChannels - 1);
    automaticNeighborsSpinBox->setValue(qBound(0, settings.value("spikeScopeAutomaticUnits/neighbors", 2).toInt(),
                                               SpikeClusterStore::MaxChannels - 1));
    automaticNeighborsSpinBox->setToolTip(tr("Number of neighboring channels to sort this channel together with at the next ") +
                                          tr("Train: the channels of the nearest sites on the same page of the probe map ") +
                                          tr("(Tools > Probe Map). Neighbors that do not pick up this channel's spikes are ") +
                                          tr("left out automatically. Without a probe map, or with 0, the channel is sorted ") +
                                          tr("alone."));
    connect(automaticNeighborsSpinBox, SIGNAL(valueChanged(int)), this, SLOT(automaticUnitsOptionsChanged()));

    automaticDistanceSpinBox = new QDoubleSpinBox(this);
    automaticDistanceSpinBox->setRange(0.0, 100000.0);
    automaticDistanceSpinBox->setDecimals(1);
    automaticDistanceSpinBox->setSingleStep(5.0);
    automaticDistanceSpinBox->setSpecialValueText(tr("Any"));
    automaticDistanceSpinBox->setValue(qBound(0.0, settings.value("spikeScopeAutomaticUnits/maxNeighborDistance", 0.0).toDouble(),
                                              100000.0));
    automaticDistanceSpinBox->setToolTip(tr("Farthest site that may be used as a neighbor, in the units of the probe map's ") +
                                         tr("site coordinates. Any: no limit."));
    automaticDistanceSpinBox->setEnabled(automaticNeighborsSpinBox->value() > 0);  // Only used with neighbors.
    connect(automaticDistanceSpinBox, SIGNAL(valueChanged(double)), this, SLOT(automaticUnitsOptionsChanged()));

    colorRastersCheckBox = new QCheckBox(tr("Color Rasters"), this);
    colorRastersCheckBox->setChecked(settings.value("spikeScopeAutomaticUnits/colorRasters", true).toBool());
    colorRastersCheckBox->setToolTip(tr("In the main display, draw the spike raster (SPK) ticks of channels that have a ") +
                                     tr("model in the color of their unit: gray for spikes that belong to no unit, and ") +
                                     tr("the channel's own color for spikes that were not sorted (likely artifacts, and ") +
                                     tr("spikes skipped because the computer was busy). Applies to all channels."));
    connect(colorRastersCheckBox, SIGNAL(toggled(bool)), this, SLOT(toggleColorRasters(bool)));
    discriminatorStore->clusters()->setColorRasters(colorRastersCheckBox->isChecked());

    scatterCheckBox = new QCheckBox(tr("Show Scatter"), this);
    scatterCheckBox->setChecked(settings.value("spikeScopeAutomaticUnits/showScatter", false).toBool());
    scatterCheckBox->setToolTip(tr("Show this channel's spikes in principal component space, colored by unit"));
    connect(scatterCheckBox, SIGNAL(toggled(bool)), this, SLOT(toggleScatter(bool)));

    // The status lines change often and can be long (channel lists): they must not resize the dialog. Text that
    // does not fit is cut off, and shown in full in the tooltip.
    automaticStatusLabel = new QLabel(tr("Off"), this);
    automaticStatusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    automaticDetailLabel = new QLabel(this);
    automaticDetailLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

    scatterPlot = new SpikeClusterScatter(discriminatorStore->clusters(), this);
    scatterPlot->setVisible(scatterCheckBox->isChecked());

    connect(discriminatorStore->clusters(), SIGNAL(statusChanged(QString)), this, SLOT(automaticUnitsStatusChanged(QString)));
    connect(discriminatorStore->clusters(), SIGNAL(unitsChanged(QString)), this, SLOT(automaticUnitsModelChanged(QString)));

    QHBoxLayout *automaticRow1 = new QHBoxLayout;
    automaticRow1->addWidget(automaticTrainButton);
    automaticRow1->addWidget(automaticClearButton);
    automaticRow1->addSpacing(10);
    automaticRow1->addWidget(new QLabel(tr("Units"), this));
    automaticRow1->addWidget(automaticUnitsComboBox);
    automaticRow1->addSpacing(10);
    automaticRow1->addWidget(automaticHashCheckBox);
    automaticRow1->addStretch(1);
    automaticRow1->addWidget(colorRastersCheckBox);
    automaticRow1->addWidget(scatterCheckBox);

    QHBoxLayout *automaticRow2 = new QHBoxLayout;
    automaticRow2->addWidget(new QLabel(tr("Neighbors"), this));
    automaticRow2->addWidget(automaticNeighborsSpinBox);
    automaticRow2->addSpacing(10);
    automaticRow2->addWidget(new QLabel(tr("Max Distance"), this));
    automaticRow2->addWidget(automaticDistanceSpinBox);
    automaticRow2->addStretch(1);

    QVBoxLayout *automaticColumn = new QVBoxLayout;
    automaticColumn->addLayout(automaticRow1);
    automaticColumn->addLayout(automaticRow2);
    automaticColumn->addWidget(automaticStatusLabel);
    automaticColumn->addWidget(automaticDetailLabel);
    QGroupBox *automaticGroup = new QGroupBox(tr("Automatic Units (PCA clustering, not saved)"), this);
    automaticGroup->setToolTip(AutomaticToolTip);
    automaticGroup->setLayout(automaticColumn);

    QHBoxLayout *channelRow = new QHBoxLayout;
    channelRow->addWidget(channelName);
    channelRow->addStretch(1);

    QHBoxLayout *lockRow = new QHBoxLayout;
    lockRow->addWidget(lockScopeCheckbox);

    QHBoxLayout *setRow = new QHBoxLayout;
    setRow->addWidget(setToSelectedButton);

    QVBoxLayout *channelColumn = new QVBoxLayout;
    channelColumn->addLayout(channelRow);
    channelColumn->addLayout(lockRow);
    channelColumn->addLayout(setRow);
    QGroupBox *channelGroup = new QGroupBox(tr("Channel"), this);
    channelGroup->setLayout(channelColumn);

    QHBoxLayout *thresholdRow = new QHBoxLayout;
    thresholdRow->addWidget(new QLabel(tr("Detection Threshold"), this));
    thresholdRow->addWidget(thresholdSpinBox);
    thresholdRow->addStretch(1);

    QHBoxLayout *autoEnableRow = new QHBoxLayout;
    autoEnableRow->addWidget(autoThresholdCheckBox);
    autoEnableRow->addStretch(1);

    QHBoxLayout *autoScopeRow = new QHBoxLayout;
    autoScopeRow->addWidget(new QLabel(tr("Apply To"), this));
    autoScopeRow->addWidget(autoScopeComboBox);
    autoScopeRow->addStretch(1);

    QHBoxLayout *autoMultiplierRow = new QHBoxLayout;
    autoMultiplierRow->addWidget(new QLabel(tr("Multiplier k"), this));
    autoMultiplierRow->addWidget(autoMultiplierSpinBox);
    autoMultiplierRow->addWidget(autoNegativeCheckBox);
    autoMultiplierRow->addStretch(1);

    QHBoxLayout *autoWindowRow = new QHBoxLayout;
    autoWindowRow->addWidget(new QLabel(tr("Noise Window"), this));
    autoWindowRow->addWidget(autoWindowSpinBox);
    autoWindowRow->addStretch(1);

    QHBoxLayout *autoIntervalRow = new QHBoxLayout;
    autoIntervalRow->addWidget(new QLabel(tr("Update Every"), this));
    autoIntervalRow->addWidget(autoIntervalSpinBox);
    autoIntervalRow->addStretch(1);

    QVBoxLayout *detectionSettingsColumn = new QVBoxLayout;
    detectionSettingsColumn->addLayout(thresholdRow);
    detectionSettingsColumn->addLayout(autoEnableRow);
    detectionSettingsColumn->addLayout(autoScopeRow);
    detectionSettingsColumn->addLayout(autoMultiplierRow);
    detectionSettingsColumn->addLayout(autoWindowRow);
    detectionSettingsColumn->addLayout(autoIntervalRow);
    detectionSettingsColumn->addWidget(autoStatusLabel);
    QGroupBox *detectionSettingsGroup = new QGroupBox(tr("Spike Detection Settings"), this);
    detectionSettingsGroup->setLayout(detectionSettingsColumn);

    QHBoxLayout *voltageScaleRow = new QHBoxLayout;
    voltageScaleRow->addWidget(new QLabel(tr("Voltage Scale"), this));
    voltageScaleRow->addWidget(voltageScaleComboBox);
    voltageScaleRow->addStretch(1);

    QHBoxLayout *timeScaleRow = new QHBoxLayout;
    timeScaleRow->addWidget(new QLabel(tr("Time Scale"), this));
    timeScaleRow->addWidget(timeScaleComboBox);
    timeScaleRow->addStretch(1);

    QHBoxLayout *showSpikesRow = new QHBoxLayout;
    showSpikesRow->addWidget(new QLabel(tr("Show"), this));
    showSpikesRow->addWidget(showSpikesComboBox);
    showSpikesRow->addWidget(new QLabel(tr("spikes"), this));
    showSpikesRow->addStretch(1);

    QHBoxLayout *snapshotRow = new QHBoxLayout;
    snapshotRow->addWidget(takeSnapshotButton);
    snapshotRow->addWidget(clearSnapshotButton);

    QVBoxLayout *displaySettingsColumn = new QVBoxLayout;
    displaySettingsColumn->addLayout(voltageScaleRow);
    displaySettingsColumn->addLayout(timeScaleRow);
    displaySettingsColumn->addLayout(showSpikesRow);
    displaySettingsColumn->addWidget(clearScopeButton);
    displaySettingsColumn->addLayout(snapshotRow);
    QGroupBox *displaySettingsGroup = new QGroupBox(tr("Display Settings"), this);
    displaySettingsGroup->setLayout(displaySettingsColumn);

    QVBoxLayout *leftColumn = new QVBoxLayout;
    leftColumn->addWidget(channelGroup);
    leftColumn->addWidget(displaySettingsGroup);
    leftColumn->addWidget(detectionSettingsGroup);
    leftColumn->addWidget(artifactSuppressionBox);
//    leftColumn->addWidget(hoopSpikeSortingBox);
//    leftColumn->addWidget(unitTabWidget);
    leftColumn->addStretch();
    leftColumn->addWidget(loadSpikeSortingParametersButton);
    leftColumn->addWidget(saveSpikeSortingParametersButton);

    QHBoxLayout *plotRow = new QHBoxLayout;
    plotRow->addWidget(spikePlot, 1);
    plotRow->addWidget(scatterPlot, 1);

    QVBoxLayout *rightColumn = new QVBoxLayout;
    rightColumn->addLayout(plotRow, 1);
    rightColumn->addWidget(discriminatorGroup);
    rightColumn->addWidget(automaticGroup);

    QHBoxLayout *mainLayout = new QHBoxLayout;
    mainLayout->addLayout(leftColumn);
    mainLayout->addLayout(rightColumn);
    mainLayout->setStretch(0, 0);
    mainLayout->setStretch(1, 1);

    setLayout(mainLayout);

    spikeSettingsInterface = new XMLInterface(state, controllerInterface, XMLIncludeSpikeSortingParameters);

    state->updateForChangeHeadstages();

    state->signalSources->channelByName(state->spikeScopeChannel->getValue())->setupSpikeThresholdSpinBox(thresholdSpinBox);
    connect(thresholdSpinBox, SIGNAL(valueChanged(int)), this, SLOT(setVoltageThreshold(int)));
    autoThresholdModeChanged();  // Set up the widgets for the scope restored from settings above.

    if (state->running) updateForRun();
    else updateForStop();
}

SpikeSortingDialog::~SpikeSortingDialog()
{
    delete spikeSettingsInterface;
    delete spikePlot;
}

void SpikeSortingDialog::dragEnterEvent(QDragEnterEvent *event)
{
    // Loading a file is not allowed while the controller is running (the Load button or menu item is disabled then).
    // Refuse a dropped file too: loading can also open a blocking message box, which suspends the display loop in
    // ControllerInterface::runController() until it is closed (Software Buffer Overrun Error after 15 s).
    if (state->running) return;

    if (event->mimeData()->hasUrls()) {
        // Only accept events with a single local file url
        if (event->mimeData()->urls().size() == 1) {
            if (event->mimeData()->urls().at(0).isLocalFile())
                event->accept();
        }
    }
}

void SpikeSortingDialog::dropEvent(QDropEvent *event)
{
    QSettings settings;
    QString filename = event->mimeData()->urls().at(0).toLocalFile();

    QFileInfo fileInfo(filename);
    settings.setValue("spikeSortingDirectory", fileInfo.absolutePath());

    QString errorMessage;
    bool loadSuccess = spikeSettingsInterface->loadFile(filename, errorMessage);

    if (!loadSuccess) {
        QMessageBox::critical(this, tr("Error: Loading from XML"), errorMessage);
        return;
    } else if (!errorMessage.isEmpty()) {
        QMessageBox::warning(this, tr("Warning: Loading from XML"), errorMessage);
    }
}

void SpikeSortingDialog::updateFromState()
{
    // Check if single channel selection has changed at all.
    QString channelNativeName = state->signalSources->singleSelectedAmplifierChannelName();
    if (channelNativeName != state->spikeScopeChannel->getValue()) {
        if (!channelNativeName.isEmpty()) {
            setToSelectedButton->setEnabled(true);
            if (lockScopeCheckbox->isChecked()) {
                changeCurrentChannel(channelNativeName);
            }
        } else {
            setToSelectedButton->setEnabled(false); // (a) Disable setToSelectedButton.
        }
    }

    // Update channel name label.
    if (channelName->text() != state->spikeScopeChannel->getValue()) {
        channelName->setText(state->signalSources->getNativeAndCustomNames(state->spikeScopeChannel->getValue()));
    }
    if (channelName->text().isEmpty()) {
        channelName->setText(tr("N/A"));
    }

    // Update spike plot if channel has changed.
    if (spikePlot->getWaveform() != state->spikeScopeChannel->getValue()) {
        spikePlot->setWaveform(state->spikeScopeChannel->getValue().toStdString());
        autoThresholdTimer.invalidate();  // New channel: compute its auto threshold right away.
    }

    // Update spike threshold if spikeScopeChannel exists.
    QString channelName = state->spikeScopeChannel->getValue();

    if (channelName != "N/A") {
        if (thresholdSpinBox->value() != state->signalSources->channelByName(channelName)->getSpikeThreshold()) {
            // This only syncs the display. Block valueChanged so it is not taken for a manual edit, which
            // setVoltageThreshold() could write to every enabled channel (e.g. on switching scope channel).
            QSignalBlocker blocker(thresholdSpinBox);
            thresholdSpinBox->setValue(state->signalSources->channelByName(channelName)->getSpikeThreshold());
        }
    }

    if (voltageScaleComboBox->currentIndex() != state->yScaleSpikeScope->getIndex())
        voltageScaleComboBox->setCurrentIndex(state->yScaleSpikeScope->getIndex());

    if (timeScaleComboBox->currentIndex() != state->tScaleSpikeScope->getIndex())
        timeScaleComboBox->setCurrentIndex(state->tScaleSpikeScope->getIndex());

    if (showSpikesComboBox->currentIndex() != state->numSpikesDisplayed->getIndex())
        showSpikesComboBox->setCurrentIndex(state->numSpikesDisplayed->getIndex());

    if (suppressionCheckBox->isChecked() != state->suppressionEnabled->getValue())
        suppressionCheckBox->setChecked(state->suppressionEnabled->getValue());

    if (artifactsShownCheckBox->isChecked() != state->artifactsShown->getValue())
        artifactsShownCheckBox->setChecked(state->artifactsShown->getValue());

    if (suppressionThresholdSpinBox->value() != state->suppressionThreshold->getValue())
        suppressionThresholdSpinBox->setValue(state->suppressionThreshold->getValue());

    scatterPlot->setChannel(state->spikeScopeChannel->getValue().toStdString());
    updateAutomaticUnitsControls();

    updateTitle();
}

void SpikeSortingDialog::updateForRun()
{
    loadSpikeSortingParametersButton->setEnabled(false);
    saveSpikeSortingParametersButton->setEnabled(false);
}

void SpikeSortingDialog::updateForLoad()
{
    updateForRun();
}

void SpikeSortingDialog::updateForStop()
{
    loadSpikeSortingParametersButton->setEnabled(true);
    saveSpikeSortingParametersButton->setEnabled(true);
}

void SpikeSortingDialog::updateForChangeHeadstages()
{
    spikePlot->setWaveform(state->spikeScopeChannel->getValue().toStdString());
    autoThresholdTimer.invalidate();
}

void SpikeSortingDialog::activate()
{
    updateFromState();
    show();
    raise();
    activateWindow();
}

void SpikeSortingDialog::updateSpikeScope(WaveformFifo *waveformFifo, int numSamples)
{
    // The automatic unit sorter collects its training spikes here, also while the window is closed. It does
    // nothing (and returns at once) unless training was requested on some channel.
    discriminatorStore->clusters()->update(waveformFifo, numSamples);

    // Spike plot is only drawn while visible, but auto threshold (if on) keeps running when the
    // window is closed, since it sets real detection thresholds.
    if (!isHidden()) {
        spikePlot->updateWaveforms(waveformFifo, numSamples);
        scatterPlot->refresh();
    }
    updateAutoThreshold(waveformFifo);
}

bool SpikeSortingDialog::autoThresholdAllChannelsActive() const
{
    return autoThresholdCheckBox->isChecked() && autoScopeComboBox->currentIndex() == AutoScopeAllEnabledChannels;
}

void SpikeSortingDialog::updateAutoThreshold(WaveformFifo *waveformFifo)
{
    if (!autoThresholdCheckBox->isChecked()) return;

    // Recompute at most once per user-set interval. An invalid timer means "update at next opportunity".
    if (autoThresholdTimer.isValid() &&
            autoThresholdTimer.elapsed() < (qint64) round(1000.0 * autoIntervalSpinBox->value())) return;

    int numWords = (int) ceil(autoWindowSpinBox->value() * state->sampleRate->getNumericValue());
    if (numWords <= 0) return;
    if (waveformFifo->numWordsInMemory(WaveformFifo::ReaderDisplay) < numWords) {
        autoStatusLabel->setText(tr("Auto: waiting for data..."));
        return;  // Wait until the full noise window is in memory; retry next refresh.
    }

    // Build list of channels to update.
    QElapsedTimer computeTimer;
    computeTimer.start();

    QString scopeChannelName = state->spikeScopeChannel->getValue();
    std::vector<Channel*> channels;
    std::vector<GpuWaveformAddress> addresses;
    auto addChannel = [&](const std::string &name) {
        Channel* channel = state->signalSources->channelByName(name);
        if (!channel || !channel->isEnabled() || channel->getSignalType() != AmplifierSignal) return;
        std::string waveName = name + "|HIGH";
        if (!waveformFifo->gpuWaveformPresent(waveName)) return;
        GpuWaveformAddress address = waveformFifo->getGpuWaveformAddress(waveName);
        if (address.waveformIndex < 0) return;
        channels.push_back(channel);
        addresses.push_back(address);
    };
    if (autoScopeComboBox->currentIndex() == AutoScopeAllEnabledChannels) {
        std::vector<std::string> names = state->signalSources->amplifierChannelsNameList();
        for (const std::string &name : names) addChannel(name);
    } else {
        addChannel(scopeChannelName.toStdString());
    }
    if (channels.empty()) {
        autoStatusLabel->setText(tr("Auto: no enabled channel"));
        autoThresholdTimer.start();
        return;
    }

    std::vector<double> sigmas;
    if (!measureNoiseSigmas(waveformFifo, addresses, numWords, sigmas)) return;
    autoThresholdTimer.start();

    // Apply each channel's own threshold, batching state updates into one.
    const double k = autoMultiplierSpinBox->value();
    const bool negative = autoNegativeCheckBox->isChecked();
    int numChanged = 0;
    state->holdUpdate();
    for (int i = 0; i < (int) channels.size(); ++i) {
        if (channels[i]->getNativeName() == scopeChannelName) spikePlot->setLatestSigma(sigmas[i]);
        if (sigmas[i] <= 0.0) continue;  // Flat signal (or median beyond histogram range); leave threshold alone.
        double threshold = negative ? -k * sigmas[i] : k * sigmas[i];
        int thresholdInt = qBound(-5000, (int) round(threshold), 5000);  // Range of Channel's SpikeThresholdMicroVolts.
        if (thresholdInt == 0) continue;  // A zero threshold would trigger on nearly every sample.
        if (thresholdInt != channels[i]->getSpikeThreshold()) {
            channels[i]->setSpikeThreshold(thresholdInt);
            ++numChanged;
        }
    }
    state->releaseUpdate();

    autoStatusLabel->setText(tr("Auto: ") + QString::number(channels.size()) +
                             (channels.size() == 1 ? tr(" channel, ") : tr(" channels, ")) +
                             QString::number((double) computeTimer.nsecsElapsed() / 1.0e6, 'f', 1) + tr(" ms"));
}

// Median-based noise estimate for each channel in 'addresses', over the most recent numWords samples of
// the display reader's memory: sigma = median(|x|) / 0.6745, with x the highpass-filtered signal.
// Uses one pass over the raw (uint16, offset 32768, 0.195 uV/LSB) interleaved data with a per-channel
// histogram of |x|, so cost is linear in samples and memory is read in order. Channels whose median
// falls beyond the histogram range get sigma = -1 (not applied).
bool SpikeSortingDialog::measureNoiseSigmas(WaveformFifo *waveformFifo, const std::vector<GpuWaveformAddress> &addresses,
                                            int numWords, std::vector<double> &sigmas)
{
    const int numChannels = (int) addresses.size();
    const int NumBins = 4096;        // |x| in LSB: 0 ... 4095 (0 ... ~799 uV); last bin collects anything larger.
    const int ChunkSamples = 2048;   // Copy in chunks to bound memory use for long windows / many channels.
    const double MicroVoltsPerLsb = 0.195;

    noiseHistograms.assign((size_t) numChannels * NumBins, 0U);
    noiseChunkBuffer.resize((size_t) numChannels * ChunkSamples);

    for (int t = -numWords; t < 0; t += ChunkSamples) {
        int n = std::min(ChunkSamples, -t);
        waveformFifo->copyGpuAmplifierDataArrayRaw(WaveformFifo::ReaderDisplay, noiseChunkBuffer.data(), addresses, t, n);
        const uint16_t* p = noiseChunkBuffer.data();
        for (int s = 0; s < n; ++s) {
            for (int c = 0; c < numChannels; ++c) {
                int value = std::abs((int) *p++ - 32768);
                if (value >= NumBins) value = NumBins - 1;
                ++noiseHistograms[(size_t) c * NumBins + value];
            }
        }
    }

    // Grouped median with linear interpolation inside the median bin. Integer value v covers [v - 0.5, v + 0.5),
    // except v = 0 which (as an absolute value) covers [0, 0.5).
    sigmas.assign(numChannels, -1.0);
    const double half = 0.5 * (double) numWords;
    for (int c = 0; c < numChannels; ++c) {
        const uint32_t* hist = &noiseHistograms[(size_t) c * NumBins];
        double cumulative = 0.0;
        for (int v = 0; v < NumBins - 1; ++v) {
            double count = (double) hist[v];
            if (cumulative + count >= half && count > 0.0) {
                double lower = (v == 0) ? 0.0 : v - 0.5;
                double width = (v == 0) ? 0.5 : 1.0;
                double medianLsb = lower + width * (half - cumulative) / count;
                sigmas[c] = medianLsb * MicroVoltsPerLsb / 0.6745;
                break;
            }
            cumulative += count;
        }
    }
    return true;
}

void SpikeSortingDialog::toggleAutoThreshold(bool enabled)
{
    autoThresholdModeChanged();
    if (enabled) autoStatusLabel->setText(tr("Auto: starts when running"));
    else autoStatusLabel->setText("");
}

void SpikeSortingDialog::autoThresholdScopeChanged(int /* index */)
{
    saveAutoThresholdSettings();
    autoThresholdModeChanged();
    if (!autoThresholdCheckBox->isChecked()) autoStatusLabel->setText("");  // Manual status belonged to the old scope.
}

// Manual threshold edit from the spin box or the Spike Scope plot (mouse click, Ctrl+wheel). It is written to
// the Spike Scope channel, and also to every enabled amplifier channel if Apply To is All Enabled Channels.
// Like auto threshold, this sets real thresholds: it affects TCP spike output and saved spike events (if enabled).
void SpikeSortingDialog::setVoltageThreshold(int threshold)
{
    if (autoThresholdCheckBox->isChecked()) return;  // Auto threshold owns the thresholds while it is on.
    // The spin box has the range of Channel's SpikeThresholdMicroVolts, which rejects values outside it.
    if (threshold < thresholdSpinBox->minimum() || threshold > thresholdSpinBox->maximum()) return;

    const bool allChannels = autoScopeComboBox->currentIndex() == AutoScopeAllEnabledChannels;
    int numChannels = 0;
    state->holdUpdate();  // Batch the state updates into one.
    Channel* scopeChannel = state->signalSources->channelByName(state->spikeScopeChannel->getValue());
    if (scopeChannel) scopeChannel->setSpikeThreshold(threshold);
    if (allChannels) {
        std::vector<std::string> names = state->signalSources->amplifierChannelsNameList();
        for (const std::string &name : names) {
            Channel* channel = state->signalSources->channelByName(name);
            if (!channel || !channel->isEnabled()) continue;
            channel->setSpikeThreshold(threshold);
            ++numChannels;
        }
    }
    state->releaseUpdate();

    if (allChannels) {
        autoStatusLabel->setText(tr("Manual: set on ") + QString::number(numChannels) +
                                 (numChannels == 1 ? tr(" channel") : tr(" channels")));
    }
}

void SpikeSortingDialog::autoThresholdModeChanged()
{
    bool enabled = autoThresholdCheckBox->isChecked();
    thresholdSpinBox->setEnabled(!enabled);
    // When a manual edit goes to all enabled channels, apply a typed value only once it is complete (Enter,
    // focus out, or an arrow step), so the partial numbers on the way (the "-7" of "-70") never reach them.
    thresholdSpinBox->setKeyboardTracking(autoScopeComboBox->currentIndex() != AutoScopeAllEnabledChannels);
    spikePlot->setAutoThresholdActive(enabled);
    autoThresholdTimer.invalidate();  // Apply as soon as enough data is available.
    state->forceUpdate();             // Let ControlWindow re-evaluate whether Set Spike Detection Thresholds is enabled.
}

void SpikeSortingDialog::autoThresholdParametersChanged()
{
    saveAutoThresholdSettings();
    autoThresholdTimer.invalidate();  // Apply new parameters at the next display refresh.
}

void SpikeSortingDialog::saveAutoThresholdSettings() const
{
    QSettings settings;
    settings.setValue("spikeScopeAutoThreshold/scope", autoScopeComboBox->currentIndex());
    settings.setValue("spikeScopeAutoThreshold/multiplier", autoMultiplierSpinBox->value());
    settings.setValue("spikeScopeAutoThreshold/negative", autoNegativeCheckBox->isChecked());
    settings.setValue("spikeScopeAutoThreshold/windowSeconds", autoWindowSpinBox->value());
    settings.setValue("spikeScopeAutoThreshold/intervalSeconds", autoIntervalSpinBox->value());
}

void SpikeSortingDialog::loadSpikeSortingParameters()
{
    QSettings settings;
    QString defaultDirectory = settings.value("spikeSortingDirectory", ".").toString();
    QString filename = QFileDialog::getOpenFileName(this, "Select Parameter File", defaultDirectory, "XML files (*.xml)");

    // If user clicked 'cancel', then abort.
    if (filename.isEmpty()) return;

    QFileInfo fileInfo(filename);
    settings.setValue("spikeSortingDirectory", fileInfo.absolutePath());

    QString errorMessage;
    bool loadSuccess = spikeSettingsInterface->loadFile(filename, errorMessage);

    if (!loadSuccess) {
        QMessageBox::critical(this, tr("Error: Loading from XML"), errorMessage);
        return;
    } else if (!errorMessage.isEmpty()) {
        QMessageBox::warning(this, tr("Warning: Loading from XML"), errorMessage);
    }
}

void SpikeSortingDialog::saveSpikeSortingParameters()
{
    QSettings settings;
    QString defaultDirectory = settings.value("spikeSortingDirectory", ".").toString();
    QString filename = QFileDialog::getSaveFileName(this, "Save Spike Sorting Parameters As", defaultDirectory, "XML files (*.xml)");

    // If user clicked 'cancel', then abort.
    if (filename.isEmpty()) return;

    QFileInfo fileInfo(filename);
    settings.setValue("spikeSortingDirectory", fileInfo.absolutePath());

    if (!spikeSettingsInterface->saveFile(filename)) qDebug() << "Failure writing XML Spike Sorting Parameters";
}

void SpikeSortingDialog::setToSelected()
{
    QString channelNativeName = state->signalSources->singleSelectedAmplifierChannelName();
    if (channelNativeName.isEmpty()) {
        qDebug() << "Error: Somehow this was triggered without a single channel being selected";
        return;
    }
    changeCurrentChannel(channelNativeName);
    spikePlot->setFocus();
}

void SpikeSortingDialog::toggleSuppressionEnabled(bool enabled)
{
    artifactsShownCheckBox->setEnabled(enabled);
    suppressionThresholdLabel1->setEnabled(enabled);
    suppressionThresholdSpinBox->setEnabled(enabled);
    state->suppressionEnabled->setValue(enabled);
}

void SpikeSortingDialog::toggleDrawBoxes(bool enabled)
{
    spikePlot->setDrawBoxesMode(enabled);
    spikePlot->setFocus();
}

void SpikeSortingDialog::setActiveUnit(int unit)
{
    spikePlot->setActiveUnit(unit);
    spikePlot->setFocus();
}

void SpikeSortingDialog::clearActiveUnit()
{
    spikePlot->clearUnitBoxes(unitButtonGroup->checkedId());
    spikePlot->setFocus();
}

void SpikeSortingDialog::clearAllUnits()
{
    spikePlot->clearAllUnitBoxes();
    spikePlot->setFocus();
}

void SpikeSortingDialog::toggleShowUnsorted(bool show)
{
    spikePlot->setShowUnsorted(show);
}

// Train / Retrain starts collecting spikes on the Spike Scope channel; while that is in progress, the same
// button cancels it. These only set flags in the store: spikes are collected in updateSpikeScope().
void SpikeSortingDialog::trainAutomaticUnits()
{
    const std::string channelName = state->spikeScopeChannel->getValue().toStdString();
    SpikeClusterStore* clusters = discriminatorStore->clusters();
    if (clusters->phase(channelName) != SpikeClusterStore::Idle) {
        clusters->cancelTraining(channelName);
    } else {
        SpikeClusterOptions options;
        options.fixedUnits = automaticUnitsComboBox->currentIndex();  // 0 = Auto
        options.hashToUnsorted = automaticHashCheckBox->isChecked();
        options.numNeighbors = automaticNeighborsSpinBox->value();
        options.maxNeighborDistance = automaticDistanceSpinBox->value();
        clusters->requestTraining(channelName, options);
    }
    updateAutomaticUnitsControls();
    spikePlot->setFocus();
}

void SpikeSortingDialog::clearAutomaticUnits()
{
    discriminatorStore->clusters()->clear(state->spikeScopeChannel->getValue().toStdString());
    updateAutomaticUnitsControls();
    spikePlot->setFocus();
}

void SpikeSortingDialog::automaticUnitsOptionsChanged()
{
    QSettings settings;
    settings.setValue("spikeScopeAutomaticUnits/units", automaticUnitsComboBox->currentIndex());
    settings.setValue("spikeScopeAutomaticUnits/ignoreThresholdCluster", automaticHashCheckBox->isChecked());
    settings.setValue("spikeScopeAutomaticUnits/neighbors", automaticNeighborsSpinBox->value());
    settings.setValue("spikeScopeAutomaticUnits/maxNeighborDistance", automaticDistanceSpinBox->value());
    automaticDistanceSpinBox->setEnabled(automaticNeighborsSpinBox->value() > 0);
    automaticHashCheckBox->setEnabled(automaticUnitsComboBox->currentIndex() == 0);  // Only used with Auto.
}

void SpikeSortingDialog::toggleColorRasters(bool enabled)
{
    QSettings settings;
    settings.setValue("spikeScopeAutomaticUnits/colorRasters", enabled);
    discriminatorStore->clusters()->setColorRasters(enabled);
}

void SpikeSortingDialog::toggleScatter(bool show)
{
    QSettings settings;
    settings.setValue("spikeScopeAutomaticUnits/showScatter", show);
    scatterPlot->setVisible(show);
}

void SpikeSortingDialog::automaticUnitsStatusChanged(const QString& nativeChannelName)
{
    if (nativeChannelName == state->spikeScopeChannel->getValue()) updateAutomaticUnitsControls();
}

void SpikeSortingDialog::automaticUnitsModelChanged(const QString& nativeChannelName)
{
    if (nativeChannelName != state->spikeScopeChannel->getValue()) return;
    updateAutomaticUnitsControls();
    scatterPlot->update();
}

void SpikeSortingDialog::updateAutomaticUnitsControls()
{
    const std::string channelName = state->spikeScopeChannel->getValue().toStdString();
    SpikeClusterStore* clusters = discriminatorStore->clusters();
    QString buttonText = tr("Train");
    if (clusters->phase(channelName) != SpikeClusterStore::Idle) buttonText = tr("Cancel");
    else if (clusters->hasModel(channelName)) buttonText = tr("Retrain");
    if (automaticTrainButton->text() != buttonText) automaticTrainButton->setText(buttonText);
    const QString status = clusters->statusText(channelName);
    if (automaticStatusLabel->text() != status) {
        automaticStatusLabel->setText(status);
        automaticStatusLabel->setToolTip(status);
    }
    const QString detail = clusters->detailText(channelName);
    if (automaticDetailLabel->text() != detail) {
        automaticDetailLabel->setText(detail);
        automaticDetailLabel->setToolTip(detail);
    }
    // A model that no longer fits the channel's spikes is pointed out in color.
    const QString detailStyle = clusters->stale(channelName) ? "color: #E08000;" : "";
    if (automaticDetailLabel->styleSheet() != detailStyle) automaticDetailLabel->setStyleSheet(detailStyle);
}

void SpikeSortingDialog::updateTitle()
{
    setWindowTitle(tr("Spike Scope") + " (" + state->spikeScopeChannel->getValue() + ")");
}
