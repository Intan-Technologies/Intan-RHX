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

#ifndef SPIKECLUSTERSTORE_H
#define SPIKECLUSTERSTORE_H

#include <QObject>
#include <QString>
#include <QThread>
#include <QElapsedTimer>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "waveformfifo.h"
#include "spikeclustermath.h"

class SystemState;

// Automatic unit sorter: an online monitoring aid that sorts the detected spikes of a channel into units by
// clustering their waveforms (see SpikeClusterMath). Like the box discriminator (SpikeDiscriminator), it is used
// only for display and by the ISI and PSTH tools. It never changes detected spikes, the spike raster, thresholds,
// audio, TCP output, or saved recordings, and its models are kept in memory only (per channel, for this session).
//
// How it stays out of the way of recording:
//  - It reads waveform data only through the display reader (WaveformFifo::ReaderDisplay), on the GUI thread,
//    inside the display loop, with const functions. It is not a FIFO reader of its own.
//  - On the GUI thread it only copies short windows and classifies single spikes (a few dot products). Models are
//    fitted on a separate low-priority thread that is given a copy of the training spikes and touches nothing else.
//  - The work done per display refresh is capped, and collection and classification pause while the software
//    buffer is filling.
//
// Workflow for one channel: requestTraining() -> spikes are collected by update() -> a model is fitted in the
// background -> spikes are classified with that fixed model until it is cleared or replaced by retraining.
//
// Neighbors: a channel can be sorted together with the channels of its nearest sites in the probe map (see
// SpikeClusterOptions). A spike is then described by its waveform on all of those channels, which separates
// units that look alike on one channel but are picked up differently by the sites around it. The probe map is
// only read, when training is requested; neighbors that turn out not to pick up the channel's spikes are left
// out when the model is fitted.

struct SpikeClusterOptions
{
    int fixedUnits = 0;          // 0 = find the number of units automatically; 1 ... 4 = exactly that many.
    bool hashToUnsorted = true;  // Automatic mode: leave clusters hugging the detection threshold unsorted.
    int numNeighbors = 0;        // Channels of the nearest probe map sites to sort with: 0 ... 4.
    double maxNeighborDistance = 0.0;  // Farthest neighbor site, in the units of the probe map; 0 = no limit.
};

struct SpikeClusterPoint  // One spike in principal component space, for the scatter plot.
{
    float scores[SpikeClusterMath::NumScores];
    uint8_t unit;  // 1 ... 4, or 0 = unsorted
};

// Background thread that fits models. It works only on the data handed to it in a job.
class SpikeClusterFitThread : public QThread
{
    Q_OBJECT
public:
    struct Job
    {
        int id = 0;
        std::string channelName;
        SpikeClusterMath::TrainingSet data;
        SpikeClusterMath::FitOptions options;
    };

    struct Result
    {
        int id = 0;
        std::string channelName;
        bool ok = false;
        std::string error;
        SpikeClusterMath::Model model;
        std::vector<float> scores;
        std::vector<uint8_t> units;
    };

    explicit SpikeClusterFitThread(QObject *parent = nullptr);

    void submit(Job&& job);          // Replaces a queued job for the same channel. Starts the thread if needed.
    bool takeResult(Result& result); // False if there is no finished result waiting.
    void shutdown();                 // Abandons all work; follow with wait().

signals:
    void resultReady();              // Emitted from this thread; connect with a queued connection.

protected:
    void run() override;

private:
    std::mutex mtx;
    std::condition_variable workAvailable;
    std::deque<Job> jobs;
    std::deque<Result> results;
    std::atomic<bool> quit;
};

class SpikeClusterStore : public QObject
{
    Q_OBJECT
private:
    struct Entry;

public:
    static constexpr int NotClassifiable = -1;
    static constexpr int MaxChannels = 5;       // Channels per feature: the sorted channel plus its neighbors.
    static constexpr int ScatterCapacity = 2000;

    enum Phase { Idle, Collecting, Fitting };

    explicit SpikeClusterStore(SystemState* state_, QObject *parent = nullptr);
    ~SpikeClusterStore();

    // User actions. Call these from the GUI thread outside the display loop (e.g., from button slots);
    // they do not read waveform data.
    void requestTraining(const std::string& channelName, const SpikeClusterOptions& options);
    void cancelTraining(const std::string& channelName);  // Keeps the channel's current model, if any.
    void clear(const std::string& channelName);           // Removes the channel's model and stops training.

    bool hasModel(const std::string& channelName) const;
    bool anyModels() const { return numModels > 0; }
    bool unitUsed(const std::string& channelName, int unit) const;  // unit = 1 ... 4
    Phase phase(const std::string& channelName) const;
    QString statusText(const std::string& channelName) const;

    // Second status line: the channels the model uses (or training will use), and a warning if the model is stale.
    QString detailText(const std::string& channelName) const;

    // True if the channel's model may no longer fit its spikes: the detection threshold is not the one it was
    // trained with (changed by more than a quarter, or reversed), or clearly fewer spikes are sorted into units
    // than when it was trained (the waveforms have drifted).
    bool stale(const std::string& channelName) const;

    // True if the channel's model uses neighbor channels (classifySnippet() then cannot be used).
    bool usesNeighbors(const std::string& channelName) const;

    // Identifies the channel's current model: changes whenever it is replaced; zero if there is none.
    int modelSerial(const std::string& channelName) const;

    // Option, for all channels: show units as colored ticks in the spike rasters of the main display.
    bool colorRasters() const { return colorRastersEnabled; }
    void setColorRasters(bool enabled);

    // True while the sorter has paused itself because the software buffer is filling. classifyAt() then
    // returns NotClassifiable for every spike.
    bool paused() const { return busy; }

    // Scatter plot data of a channel: its training spikes, then the spikes reported by appendScatter().
    // Returns nullptr if the channel has no model. serial changes whenever the points change.
    const std::vector<SpikeClusterPoint>* scatterPoints(const std::string& channelName, int& serial) const;

    // --- Everything below is called from the display loop only (GUI thread, between the display reader's
    // --- requestReadNewData() and freeOldData()), with timeIndex values as WaveformFifo uses them. The one
    // --- exception is the main display, which also loads waveforms from the FIFO's memory while stopped; it
    // --- then passes validEnd = 0 to classifyAt(), since there is no new data to read.

    // Call once per display-loop iteration: collects training spikes and tracks the software buffer level.
    void update(const WaveformFifo* waveformFifo, int numSamples);

    // Access to one channel's model for the duration of one display-loop call. Do not keep it.
    struct ChannelReader
    {
        Entry* entry = nullptr;
        const uint16_t* raster = nullptr;
        GpuWaveformAddress addresses[MaxChannels] = {};
        int numChannels = 0;
        int numWordsInMemory = 0;
    };

    // Returns false (quickly) if the channel has no model or its waveforms are not available.
    bool beginRead(const std::string& channelName, const WaveformFifo* waveformFifo, ChannelReader& reader);

    // Unit (1 ... 4) of the spike detected at sample t, 0 if it is unsorted, or NotClassifiable if it cannot be
    // classified: the samples it needs (up to lookAheadSamples() after t, and before validEnd) are not available,
    // or the sorter is paused. scores is filled unless NotClassifiable is returned. The result depends only on
    // the model and the waveform, so every caller gets the same answer for the same spike.
    int classifyAt(const ChannelReader& reader, const WaveformFifo* waveformFifo, int t, int validEnd,
                   float scores[SpikeClusterMath::NumScores]);

    void appendScatter(const ChannelReader& reader, const float scores[SpikeClusterMath::NumScores], int unit);

    // Classifies a spike from a stored single-channel snippet in which the detection sample is at detectIndex
    // (as the Spike Scope keeps them). Works only for models that use no neighbor channels; otherwise, and when
    // the snippet is too short, returns NotClassifiable. Reads no waveform data, so it may be called at any time.
    int classifySnippet(const std::string& channelName, const float* snippet, int snippetLength, int detectIndex,
                        float scores[SpikeClusterMath::NumScores]);

    int lookAheadSamples() const { return searchSamples + samplesPostPeak; }

signals:
    void unitsChanged(const QString& channelName);   // A channel's model was created, replaced, or removed.
    void statusChanged(const QString& channelName);  // statusText() of a channel changed.
    void colorRastersChanged();                      // colorRasters() changed.

public slots:
    void rescanFinished();  // Channels may have gone: drop the models that refer to missing channels.

private slots:
    void collectFitResults();

private:
    // A fitted model with everything classification needs. Never modified after it is created.
    struct Fitted
    {
        std::vector<std::string> channelNames;  // Sorted channel first, then its neighbors.
        std::vector<float> invSigma;            // 1 / noise sigma (uV) of each channel.
        bool negative = true;                   // Spike peak is the minimum (negative threshold) or the maximum.
        int numTrainingSpikes = 0;
        int serial = 0;                         // See modelSerial().
        int thresholdMicroVolts = 0;            // Detection threshold of the sorted channel during training.
        float artifactFraction = 0.0F;          // Share of the detections seen in training that were flagged as
                                                // likely artifacts, which are never sorted.
        QString neighborNote;                   // Why neighbors that were asked for are not used, if so.
        SpikeClusterMath::Model model;
    };

    struct Entry
    {
        Phase phase = Idle;
        SpikeClusterOptions options;

        // Training in progress.
        std::vector<std::string> channelNames;
        std::vector<float> invSigma;
        bool negative = true;
        float thresholdInSigma = 0.0F;
        int thresholdMicroVolts = 0;
        int numDetections = 0;        // Detections scanned for training, and how many of them were flagged as
        int numArtifacts = 0;         // likely artifacts (and so left out).
        bool measured = false;        // Noise sigmas and polarity have been measured.
        bool scanStarted = false;
        int64_t nextSample = 0;       // Absolute index of the next sample to scan for spikes.
        int64_t samplesScanned = 0;
        std::vector<float> training;  // Raw features (uV), numCollected x rawDim.
        int numCollected = 0;
        int jobId = 0;                // Fit job whose result is awaited (phase Fitting).
        QString neighborNote;         // Why neighbors that were asked for are not used, if so.

        // How the model in use is doing: counts over roughly the last thousand spikes classified with it.
        int recentTotal = 0;
        int recentUnsorted = 0;

        std::shared_ptr<const Fitted> fitted;  // Model in use; null if none.
        QString message;                       // Why the last training attempt failed, if it did.

        std::vector<SpikeClusterPoint> scatter;  // Ring buffer once it holds ScatterCapacity points.
        int scatterNext = 0;
        int scatterSerial = 0;
    };

    SystemState* state;
    SpikeClusterFitThread* fitThread;
    std::map<std::string, Entry> entries;
    int numModels;
    int numCollecting;
    int nextJobId;
    bool colorRastersEnabled;

    // Feature window, in samples (set from the sample rate; all zero if the sample rate is too low).
    int samplesPrePeak;
    int samplesPostPeak;
    int searchSamples;
    int windowLength;   // samplesPrePeak + 1 + samplesPostPeak
    double sampleRate;

    int64_t blockStart;  // Absolute index of the first sample of the next display-loop block.
    bool busy;           // Software buffer is filling: collection and classification are paused.

    // Scratch buffers (GUI thread), sized once so that the display loop does not allocate.
    std::vector<float> runBuffer;      // Sorted channel around a spike: samplesPrePeak + searchSamples + samplesPostPeak + 1.
    std::vector<float> rawBuffer;      // One raw feature.
    std::vector<float> featureBuffer;  // One scaled feature.
    std::vector<uint16_t> sigmaBuffer;

    // Running estimate of GUI-thread time used, shown in the status text.
    QElapsedTimer rateTimer;
    QElapsedTimer statusTimer;
    qint64 workNsec;
    double workMsecPerSec;
    unsigned int classifyCounter;

    void recount();
    bool supported() const { return windowLength > 0; }
    std::vector<std::string> findNeighbors(const std::string& channelName, const SpikeClusterOptions& options,
                                           QString& note) const;
    bool waveformAvailable(const WaveformFifo* waveformFifo, const std::string& channelName) const;
    bool staleReason(const std::string& channelName, const Entry& entry, QString& reason) const;
    static QString channelListText(const std::vector<std::string>& channelNames);
    bool resolve(const WaveformFifo* waveformFifo, const std::vector<std::string>& channelNames,
                 const uint16_t*& raster, GpuWaveformAddress* addresses) const;

    int findPeak(const float* run, bool negative) const;
    bool extractRaw(const WaveformFifo* waveformFifo, const GpuWaveformAddress* addresses, int numChannels,
                    bool negative, int t, int validEnd, int numWordsInMemory, float* raw);
    int classifyAtUntimed(const ChannelReader& reader, const WaveformFifo* waveformFifo, int t, int validEnd,
                          float scores[SpikeClusterMath::NumScores]);
    double measureSigma(const WaveformFifo* waveformFifo, GpuWaveformAddress address, int numWords);
    void collect(const std::string& channelName, Entry& entry, const WaveformFifo* waveformFifo, int numSamples,
                 int64_t thisBlockStart, int numWordsInMemory);
    void startFit(const std::string& channelName, Entry& entry);
    void failTraining(const std::string& channelName, Entry& entry, const QString& message);
};

#endif // SPIKECLUSTERSTORE_H
