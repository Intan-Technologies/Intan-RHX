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

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <exception>
#include "systemstate.h"
#include "spikeclusterstore.h"

// Feature window: from PrePeakMsec before to PostPeakMsec after the spike peak, which is searched for from the
// detection sample through SearchMsec after it. (Detection is a level test at the threshold, so the detection
// sample moves along the waveform when the threshold changes; the peak does not.)
static const double MinSampleRate = 10000.0;  // Below this, a spike is too few samples to sort.
static const double PrePeakMsec = 0.4;
static const double PostPeakMsec = 0.9;
static const double SearchMsec = 0.6;

// Training: collect up to TargetSpikes, but fit earlier on slowly firing channels.
static const int TargetSpikes = 1500;
static const int EarlySpikes = 300;         // Enough to fit once EarlySeconds of data have been scanned...
static const double EarlySeconds = 30.0;
static const int MinSpikes = 150;           // ...and the least that is ever fitted, after LateSeconds.
static const double LateSeconds = 120.0;
static const double GiveUpSeconds = 300.0;
static const double BackfillSeconds = 10.0;      // Training starts with spikes already in the display reader's memory.
static const double SigmaWindowSeconds = 1.0;    // Data used for the noise estimate...
static const double MinSigmaWindowSeconds = 0.25;  // ...and the least that must be in memory to make one.
static const int MaxCollectPerUpdate = 64;       // Spikes copied per channel per display refresh, after the first.

// The sorter pauses while the software buffer is this full (percent), and resumes once it has drained.
static const double BusyOnPercent = 15.0;
static const double BusyOffPercent = 5.0;

static const qint64 StatusIntervalMsec = 250;
static const double MicroVoltsPerLsb = 0.195;

SpikeClusterFitThread::SpikeClusterFitThread(QObject *parent) :
    QThread(parent),
    quit(false)
{
}

void SpikeClusterFitThread::submit(Job&& job)
{
    {
        std::lock_guard<std::mutex> lock(mtx);
        for (std::deque<Job>::iterator it = jobs.begin(); it != jobs.end(); ) {
            if (it->channelName == job.channelName) it = jobs.erase(it);
            else ++it;
        }
        jobs.push_back(std::move(job));
    }
    if (!isRunning()) start(QThread::LowPriority);
    workAvailable.notify_one();
}

bool SpikeClusterFitThread::takeResult(Result& result)
{
    std::lock_guard<std::mutex> lock(mtx);
    if (results.empty()) return false;
    result = std::move(results.front());
    results.pop_front();
    return true;
}

void SpikeClusterFitThread::shutdown()
{
    {
        std::lock_guard<std::mutex> lock(mtx);
        quit = true;
        jobs.clear();
    }
    workAvailable.notify_all();
}

void SpikeClusterFitThread::run()
{
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mtx);
            workAvailable.wait(lock, [this] { return quit.load() || !jobs.empty(); });
            if (quit.load()) return;
            job = std::move(jobs.front());
            jobs.pop_front();
        }

        Result result;
        result.id = job.id;
        result.channelName = job.channelName;
        try {
            result.ok = SpikeClusterMath::fit(job.data, job.options, result.model, result.scores, result.units,
                                              result.error, &quit);
        } catch (const std::exception& e) {
            result.ok = false;
            result.error = e.what();
        } catch (...) {
            result.ok = false;
            result.error = "Unexpected error";
        }
        if (quit.load()) return;

        {
            std::lock_guard<std::mutex> lock(mtx);
            results.push_back(std::move(result));
        }
        emit resultReady();
    }
}

SpikeClusterStore::SpikeClusterStore(SystemState* state_, QObject *parent) :
    QObject(parent),
    state(state_),
    fitThread(nullptr),
    numModels(0),
    numCollecting(0),
    nextJobId(1),
    colorRastersEnabled(true),
    samplesPrePeak(0),
    samplesPostPeak(0),
    searchSamples(0),
    windowLength(0),
    sampleRate(0.0),
    blockStart(0),
    busy(false),
    workNsec(0),
    workMsecPerSec(0.0),
    classifyCounter(0)
{
    sampleRate = state->sampleRate->getNumericValue();
    if (sampleRate >= MinSampleRate) {
        samplesPrePeak = (int) std::lround(PrePeakMsec * sampleRate / 1000.0);
        samplesPostPeak = (int) std::lround(PostPeakMsec * sampleRate / 1000.0);
        searchSamples = (int) std::lround(SearchMsec * sampleRate / 1000.0);
        windowLength = samplesPrePeak + 1 + samplesPostPeak;
        runBuffer.resize(samplesPrePeak + searchSamples + samplesPostPeak + 1);
        rawBuffer.resize((size_t) MaxChannels * windowLength);
        featureBuffer.resize((size_t) MaxChannels * windowLength);
    }

    fitThread = new SpikeClusterFitThread(this);
    connect(fitThread, &SpikeClusterFitThread::resultReady, this, &SpikeClusterStore::collectFitResults,
            Qt::QueuedConnection);

    rateTimer.start();
    statusTimer.start();
}

SpikeClusterStore::~SpikeClusterStore()
{
    fitThread->shutdown();
    fitThread->wait();
}

void SpikeClusterStore::recount()
{
    numModels = 0;
    numCollecting = 0;
    for (const std::pair<const std::string, Entry>& item : entries) {
        if (item.second.fitted) ++numModels;
        if (item.second.phase == Collecting) ++numCollecting;
    }
}

void SpikeClusterStore::requestTraining(const std::string& channelName, const SpikeClusterOptions& options)
{
    Channel* channel = state->signalSources->channelByName(channelName);
    if (!channel || channel->getSignalType() != AmplifierSignal) return;

    Entry& entry = entries[channelName];
    entry.options = options;
    entry.channelNames.assign(1, channelName);
    entry.invSigma.clear();
    entry.measured = false;
    entry.scanStarted = false;
    entry.samplesScanned = 0;
    entry.training.clear();
    entry.numCollected = 0;
    entry.jobId = 0;  // A fit already running for this channel is now out of date; its result will be dropped.
    entry.message.clear();
    if (supported()) {
        entry.phase = Collecting;
        entry.training.reserve((size_t) TargetSpikes * entry.channelNames.size() * windowLength);
    } else {
        entry.phase = Idle;
        entry.message = tr("needs a sample rate of at least 10 kS/s");
    }
    recount();
    emit statusChanged(QString::fromStdString(channelName));
}

void SpikeClusterStore::cancelTraining(const std::string& channelName)
{
    std::map<std::string, Entry>::iterator it = entries.find(channelName);
    if (it == entries.end() || it->second.phase == Idle) return;
    if (it->second.fitted) {
        Entry& entry = it->second;
        entry.phase = Idle;
        entry.jobId = 0;
        std::vector<float>().swap(entry.training);
        entry.numCollected = 0;
    } else {
        entries.erase(it);
    }
    recount();
    emit statusChanged(QString::fromStdString(channelName));
}

void SpikeClusterStore::clear(const std::string& channelName)
{
    std::map<std::string, Entry>::iterator it = entries.find(channelName);
    if (it == entries.end()) return;
    const bool hadModel = (bool) it->second.fitted;
    entries.erase(it);
    recount();
    if (hadModel) emit unitsChanged(QString::fromStdString(channelName));
    emit statusChanged(QString::fromStdString(channelName));
}

void SpikeClusterStore::setColorRasters(bool enabled)
{
    if (colorRastersEnabled == enabled) return;
    colorRastersEnabled = enabled;
    emit colorRastersChanged();
}

bool SpikeClusterStore::hasModel(const std::string& channelName) const
{
    if (numModels == 0) return false;
    std::map<std::string, Entry>::const_iterator it = entries.find(channelName);
    return it != entries.end() && it->second.fitted;
}

bool SpikeClusterStore::unitUsed(const std::string& channelName, int unit) const
{
    if (unit < 1 || unit > SpikeClusterMath::MaxUnits) return false;
    std::map<std::string, Entry>::const_iterator it = entries.find(channelName);
    if (it == entries.end() || !it->second.fitted) return false;
    return it->second.fitted->model.unitUsed[unit - 1];
}

SpikeClusterStore::Phase SpikeClusterStore::phase(const std::string& channelName) const
{
    std::map<std::string, Entry>::const_iterator it = entries.find(channelName);
    return (it == entries.end()) ? Idle : it->second.phase;
}

QString SpikeClusterStore::statusText(const std::string& channelName) const
{
    std::map<std::string, Entry>::const_iterator it = entries.find(channelName);
    if (it == entries.end()) return tr("Off");
    const Entry& entry = it->second;

    QString text;
    if (entry.fitted) {
        const SpikeClusterMath::Model& model = entry.fitted->model;
        if (model.numUnits == 0) {
            text = tr("Active: no units found");
        } else {
            text = tr("Active: ") + QString::number(model.numUnits) + (model.numUnits == 1 ? tr(" unit") : tr(" units"));
        }
        text += tr(", ") + QString::number(qRound(100.0 * model.trainingUnsortedFraction)) + tr("% unsorted, from ") +
                QString::number(entry.fitted->numTrainingSpikes) + tr(" spikes");
    }

    QString progress;
    if (entry.phase == Collecting) {
        if (!entry.measured) {
            progress = tr("waiting for data");
        } else {
            // Show the number of spikes at which the fit will start, which drops as time passes (see collect()).
            const double secondsScanned = (double) entry.samplesScanned / sampleRate;
            const int target = (secondsScanned >= LateSeconds) ? MinSpikes :
                               ((secondsScanned >= EarlySeconds) ? EarlySpikes : TargetSpikes);
            progress = tr("collecting spikes: ") + QString::number(entry.numCollected) + " / " + QString::number(target);
        }
    } else if (entry.phase == Fitting) {
        progress = tr("fitting ") + QString::number(entry.numCollected) + tr(" spikes");
    } else if (!entry.message.isEmpty()) {
        progress = tr("training failed: ") + entry.message;
    }
    if (!progress.isEmpty()) {
        if (text.isEmpty()) {
            progress[0] = progress[0].toUpper();
            text = progress;
        } else {
            text += tr("; ") + progress;
        }
    }
    if (text.isEmpty()) text = tr("Off");

    if (busy) {
        text += tr(" (paused: system busy)");
    } else if (entry.fitted || entry.phase == Collecting) {
        text += "  [" + QString::number(workMsecPerSec, 'f', (workMsecPerSec < 9.95) ? 2 : 0) + tr(" ms/s]");
    }
    return text;
}

const std::vector<SpikeClusterPoint>* SpikeClusterStore::scatterPoints(const std::string& channelName, int& serial) const
{
    std::map<std::string, Entry>::const_iterator it = entries.find(channelName);
    if (it == entries.end() || !it->second.fitted) return nullptr;
    serial = it->second.scatterSerial;
    return &it->second.scatter;
}

// Finds the waveforms of the given channels in the FIFO: the spike raster of the first channel, and the highpass
// waveform of each. Returns false if any is missing (e.g., a channel that is disabled or no longer exists).
bool SpikeClusterStore::resolve(const WaveformFifo* waveformFifo, const std::vector<std::string>& channelNames,
                                const uint16_t*& raster, GpuWaveformAddress* addresses) const
{
    const int numChannels = (int) channelNames.size();
    if (numChannels < 1 || numChannels > MaxChannels) return false;
    for (int c = 0; c < numChannels; ++c) {
        const std::string waveName = channelNames[c] + "|HIGH";
        if (!waveformFifo->gpuWaveformPresent(waveName)) return false;
        addresses[c] = waveformFifo->getGpuWaveformAddress(waveName);
        if (addresses[c].waveformIndex < 0) return false;
    }
    raster = waveformFifo->getDigitalWaveformPointer(channelNames[0] + "|SPK");
    return raster != nullptr;
}

void SpikeClusterStore::update(const WaveformFifo* waveformFifo, int numSamples)
{
    const int64_t thisBlockStart = blockStart;
    blockStart += numSamples;
    if (entries.empty()) return;

    // Pause while the software buffer is filling (some reader is behind), with hysteresis.
    const double percentFull = waveformFifo->percentFull();
    bool busyChanged = false;
    if (!busy && percentFull > BusyOnPercent) {
        busy = true;
        busyChanged = true;
    } else if (busy && percentFull < BusyOffPercent) {
        busy = false;
        busyChanged = true;
    }

    if (numCollecting > 0) {
        QElapsedTimer workTimer;
        workTimer.start();
        const int numWordsInMemory = waveformFifo->numWordsInMemory(WaveformFifo::ReaderDisplay);
        // collect() never adds or removes entries, so iterating the map here is safe.
        for (std::pair<const std::string, Entry>& item : entries) {
            Entry& entry = item.second;
            if (entry.phase != Collecting) continue;
            if (busy) {
                entry.scanStarted = false;  // Skip (not postpone) the data that arrives while paused.
                continue;
            }
            collect(item.first, entry, waveformFifo, numSamples, thisBlockStart, numWordsInMemory);
        }
        workNsec += workTimer.nsecsElapsed();
    }

    const qint64 elapsedMsec = rateTimer.elapsed();
    if (elapsedMsec >= 1000) {
        workMsecPerSec = ((double) workNsec / 1.0e6) / ((double) elapsedMsec / 1000.0);
        workNsec = 0;
        rateTimer.restart();
    }

    // Progress, and the time estimate, change continuously: report them a few times per second.
    if (busyChanged || statusTimer.elapsed() >= StatusIntervalMsec) {
        statusTimer.restart();
        for (const std::pair<const std::string, Entry>& item : entries) {
            emit statusChanged(QString::fromStdString(item.first));
        }
    }
}

// Index, in a run of the sorted channel that starts samplesPrePeak before the detection sample, of the spike
// peak: the extremum from the detection sample through searchSamples after it. Returns -1 if the extremum is
// the last sample searched, since the real peak is then probably later (the spike cannot be aligned).
int SpikeClusterStore::findPeak(const float* run, bool negative) const
{
    const int first = samplesPrePeak;
    const int last = samplesPrePeak + searchSamples;
    int peak = first;
    if (negative) {
        for (int i = first + 1; i <= last; ++i) {
            if (run[i] < run[peak]) peak = i;
        }
    } else {
        for (int i = first + 1; i <= last; ++i) {
            if (run[i] > run[peak]) peak = i;
        }
    }
    return (peak == last) ? -1 : peak;
}

// Copies the raw feature (uV) of the spike detected at sample t: for each channel, windowLength samples around
// the sorted channel's peak. Returns false, reading nothing out of range, if those samples are not all
// available in [-numWordsInMemory, validEnd), or if the spike cannot be aligned.
bool SpikeClusterStore::extractRaw(const WaveformFifo* waveformFifo, const GpuWaveformAddress* addresses, int numChannels,
                                   bool negative, int t, int validEnd, int numWordsInMemory, float* raw)
{
    const int runLength = (int) runBuffer.size();
    const int runStart = t - samplesPrePeak;
    if (runLength == 0 || runStart < -numWordsInMemory || runStart + runLength > validEnd) return false;

    float* run = runBuffer.data();
    waveformFifo->copyGpuAmplifierData(WaveformFifo::ReaderDisplay, run, addresses[0], runStart, runLength);
    const int peak = findPeak(run, negative);
    if (peak < 0) return false;

    const int windowOffset = peak - samplesPrePeak;  // Window start, relative to runStart: 0 ... searchSamples - 1.
    std::copy(run + windowOffset, run + windowOffset + windowLength, raw);
    for (int c = 1; c < numChannels; ++c) {
        waveformFifo->copyGpuAmplifierData(WaveformFifo::ReaderDisplay, raw + (size_t) c * windowLength, addresses[c],
                                           runStart + windowOffset, windowLength);
    }
    return true;
}

bool SpikeClusterStore::beginRead(const std::string& channelName, const WaveformFifo* waveformFifo, ChannelReader& reader)
{
    if (numModels == 0) return false;
    std::map<std::string, Entry>::iterator it = entries.find(channelName);
    if (it == entries.end() || !it->second.fitted) return false;
    const Fitted& fitted = *it->second.fitted;
    const int numChannels = (int) fitted.channelNames.size();
    if (fitted.model.dim != numChannels * windowLength || (int) fitted.invSigma.size() != numChannels) return false;
    if (!resolve(waveformFifo, fitted.channelNames, reader.raster, reader.addresses)) return false;
    reader.entry = &it->second;
    reader.numChannels = numChannels;
    reader.numWordsInMemory = waveformFifo->numWordsInMemory(WaveformFifo::ReaderDisplay);
    return true;
}

int SpikeClusterStore::classifyAt(const ChannelReader& reader, const WaveformFifo* waveformFifo, int t, int validEnd,
                                  float scores[SpikeClusterMath::NumScores])
{
    // Time one call in 32, to estimate the GUI-thread time used without slowing every call down.
    if ((++classifyCounter & 31u) != 0) return classifyAtUntimed(reader, waveformFifo, t, validEnd, scores);
    QElapsedTimer workTimer;
    workTimer.start();
    const int unit = classifyAtUntimed(reader, waveformFifo, t, validEnd, scores);
    workNsec += 32 * workTimer.nsecsElapsed();
    return unit;
}

int SpikeClusterStore::classifyAtUntimed(const ChannelReader& reader, const WaveformFifo* waveformFifo, int t, int validEnd,
                                         float scores[SpikeClusterMath::NumScores])
{
    if (busy || !reader.entry || !reader.entry->fitted) return NotClassifiable;
    const Fitted& fitted = *reader.entry->fitted;

    // The detector uses a level test with a dead time of SnippetSize samples, so a waveform still beyond the
    // threshold when the dead time ends is detected a second time, exactly SnippetSize + 1 samples after the
    // first. Such a detection is somewhere in the middle of a waveform and cannot be sorted.
    const int previous = t - (SnippetSize + 1);
    if (previous >= -reader.numWordsInMemory && t < validEnd &&
            waveformFifo->getDigitalData(WaveformFifo::ReaderDisplay, reader.raster, previous) != SpikeIdNoSpike) {
        return NotClassifiable;
    }

    float* raw = rawBuffer.data();
    if (!extractRaw(waveformFifo, reader.addresses, reader.numChannels, fitted.negative, t, validEnd,
                    reader.numWordsInMemory, raw)) return NotClassifiable;
    float* feature = featureBuffer.data();
    for (int c = 0; c < reader.numChannels; ++c) {
        const float scale = fitted.invSigma[c];
        const float* source = raw + (size_t) c * windowLength;
        float* destination = feature + (size_t) c * windowLength;
        for (int i = 0; i < windowLength; ++i) destination[i] = scale * source[i];
    }
    return SpikeClusterMath::classify(fitted.model, feature, scores);
}

void SpikeClusterStore::appendScatter(const ChannelReader& reader, const float scores[SpikeClusterMath::NumScores], int unit)
{
    Entry* entry = reader.entry;
    if (!entry) return;
    SpikeClusterPoint point;
    for (int k = 0; k < SpikeClusterMath::NumScores; ++k) point.scores[k] = scores[k];
    point.unit = (uint8_t) qBound(0, unit, SpikeClusterMath::MaxUnits);
    if ((int) entry->scatter.size() < ScatterCapacity) {
        entry->scatter.push_back(point);
        entry->scatterNext = (int) entry->scatter.size() % ScatterCapacity;
    } else {
        entry->scatter[entry->scatterNext] = point;
        entry->scatterNext = (entry->scatterNext + 1) % ScatterCapacity;
    }
    ++entry->scatterSerial;
}

int SpikeClusterStore::classifySnippet(const std::string& channelName, const float* snippet, int snippetLength,
                                       int detectIndex, float scores[SpikeClusterMath::NumScores])
{
    std::map<std::string, Entry>::const_iterator it = entries.find(channelName);
    if (it == entries.end() || !it->second.fitted) return NotClassifiable;
    const Fitted& fitted = *it->second.fitted;
    if (fitted.channelNames.size() != 1 || fitted.model.dim != windowLength || fitted.invSigma.size() != 1) return NotClassifiable;

    const int runLength = (int) runBuffer.size();
    const int runStart = detectIndex - samplesPrePeak;
    if (runLength == 0 || runStart < 0 || runStart + runLength > snippetLength) return NotClassifiable;
    const float* run = snippet + runStart;
    const int peak = findPeak(run, fitted.negative);
    if (peak < 0) return NotClassifiable;

    const float* window = run + (peak - samplesPrePeak);
    float* feature = featureBuffer.data();
    const float scale = fitted.invSigma[0];
    for (int i = 0; i < windowLength; ++i) feature[i] = scale * window[i];
    return SpikeClusterMath::classify(fitted.model, feature, scores);
}

// Noise estimate (uV) of a channel's highpass waveform over the most recent numWords samples in the display
// reader's memory: sigma = median(|x|) / 0.6745, which spikes hardly affect.
double SpikeClusterStore::measureSigma(const WaveformFifo* waveformFifo, GpuWaveformAddress address, int numWords)
{
    if (numWords <= 0) return 0.0;
    sigmaBuffer.resize(numWords);
    waveformFifo->copyGpuAmplifierDataRaw(WaveformFifo::ReaderDisplay, sigmaBuffer.data(), address, -numWords, numWords);
    for (uint16_t& value : sigmaBuffer) value = (uint16_t) std::abs((int) value - 32768);
    std::vector<uint16_t>::iterator middle = sigmaBuffer.begin() + numWords / 2;
    std::nth_element(sigmaBuffer.begin(), middle, sigmaBuffer.end());
    return MicroVoltsPerLsb * (double) *middle / 0.6745;
}

void SpikeClusterStore::failTraining(const std::string& channelName, Entry& entry, const QString& message)
{
    entry.phase = Idle;
    entry.jobId = 0;
    entry.message = message;
    std::vector<float>().swap(entry.training);
    entry.numCollected = 0;
    recount();
    emit statusChanged(QString::fromStdString(channelName));
}

// Copies the features of a channel's new spikes into its training set, and starts the fit once there are enough.
void SpikeClusterStore::collect(const std::string& channelName, Entry& entry, const WaveformFifo* waveformFifo,
                                int numSamples, int64_t thisBlockStart, int numWordsInMemory)
{
    const uint16_t* raster = nullptr;
    GpuWaveformAddress addresses[MaxChannels] = {};
    Channel* channel = state->signalSources->channelByName(channelName);
    if (!channel || !resolve(waveformFifo, entry.channelNames, raster, addresses)) {
        failTraining(channelName, entry, tr("channel is not available"));
        return;
    }
    const int numChannels = (int) entry.channelNames.size();
    const int lookAhead = searchSamples + samplesPostPeak + 1;

    int budget = MaxCollectPerUpdate;
    if (!entry.measured) {
        // First, estimate each channel's noise, and note the detection polarity. This needs some data in memory.
        const int numWords = std::min(numWordsInMemory, (int) std::ceil(SigmaWindowSeconds * sampleRate));
        if (numWords < (int) std::ceil(MinSigmaWindowSeconds * sampleRate)) return;  // Try again next refresh.
        entry.invSigma.assign(numChannels, 1.0F);
        for (int c = 0; c < numChannels; ++c) {
            const double sigma = measureSigma(waveformFifo, addresses[c], numWords);
            if (!(sigma > 0.0)) {
                failTraining(channelName, entry, tr("no signal on ") + QString::fromStdString(entry.channelNames[c]));
                return;
            }
            entry.invSigma[c] = (float) (1.0 / sigma);
        }
        const int threshold = channel->getSpikeThreshold();
        entry.negative = threshold < 0;
        entry.thresholdInSigma = (float) threshold * entry.invSigma[0];
        entry.measured = true;

        // Then start with the spikes already in memory, so that training does not begin from nothing.
        const int backfill = std::min(numWordsInMemory, (int) std::ceil(BackfillSeconds * sampleRate));
        entry.nextSample = thisBlockStart - backfill;
        entry.scanStarted = true;
        budget = TargetSpikes;
    }
    if (!entry.scanStarted) {
        entry.nextSample = thisBlockStart;
        entry.scanStarted = true;
    }

    // Scan from where the last scan ended (limited to data still in memory) up to the last sample whose feature
    // window is complete in this block.
    const int tBegin = (int) std::max<int64_t>(entry.nextSample - thisBlockStart, -numWordsInMemory);
    const int tEnd = std::max(tBegin, numSamples - lookAhead);
    entry.nextSample = thisBlockStart + tEnd;
    entry.samplesScanned += tEnd - tBegin;

    const int rawLength = numChannels * windowLength;
    float* raw = rawBuffer.data();
    for (int t = tBegin; t < tEnd; ++t) {
        const uint16_t spikeId = waveformFifo->getDigitalData(WaveformFifo::ReaderDisplay, raster, t);
        if (spikeId == SpikeIdNoSpike || (spikeId & SpikeIdLikelyArtifact)) continue;
        const int previous = t - (SnippetSize + 1);  // Second detection of one waveform: see classifyAtUntimed().
        if (previous >= -numWordsInMemory &&
                waveformFifo->getDigitalData(WaveformFifo::ReaderDisplay, raster, previous) != SpikeIdNoSpike) continue;
        if (!extractRaw(waveformFifo, addresses, numChannels, entry.negative, t, numSamples, numWordsInMemory, raw)) continue;
        entry.training.insert(entry.training.end(), raw, raw + rawLength);
        ++entry.numCollected;
        if (entry.numCollected >= TargetSpikes || --budget <= 0) break;
    }

    const double secondsScanned = (double) entry.samplesScanned / sampleRate;
    if (entry.numCollected >= TargetSpikes ||
            (secondsScanned >= EarlySeconds && entry.numCollected >= EarlySpikes) ||
            (secondsScanned >= LateSeconds && entry.numCollected >= MinSpikes)) {
        startFit(channelName, entry);
    } else if (secondsScanned >= GiveUpSeconds) {
        failTraining(channelName, entry, tr("too few spikes (") + QString::number(entry.numCollected) + tr(" in ") +
                     QString::number(qRound(secondsScanned)) + tr(" s)"));
    }
}

// Hands the collected spikes to the fit thread. The features are divided by each channel's noise sigma here.
void SpikeClusterStore::startFit(const std::string& channelName, Entry& entry)
{
    const int numChannels = (int) entry.channelNames.size();
    const int dim = numChannels * windowLength;

    SpikeClusterFitThread::Job job;
    job.id = nextJobId++;
    job.channelName = channelName;
    job.options.fixedUnits = qBound(0, entry.options.fixedUnits, SpikeClusterMath::MaxUnits);
    job.options.hashToUnsorted = entry.options.hashToUnsorted;
    job.options.minSpikes = MinSpikes;
    job.data.numSpikes = entry.numCollected;
    job.data.dim = dim;
    job.data.peakIndex = samplesPrePeak;
    job.data.thresholdInSigma = entry.thresholdInSigma;
    job.data.features = std::move(entry.training);
    job.data.features.resize((size_t) entry.numCollected * dim);
    for (int i = 0; i < entry.numCollected; ++i) {
        float* feature = &job.data.features[(size_t) i * dim];
        for (int c = 0; c < numChannels; ++c) {
            const float scale = entry.invSigma[c];
            float* window = feature + (size_t) c * windowLength;
            for (int j = 0; j < windowLength; ++j) window[j] *= scale;
        }
    }

    entry.training.clear();
    entry.jobId = job.id;
    entry.phase = Fitting;
    recount();
    fitThread->submit(std::move(job));
    emit statusChanged(QString::fromStdString(channelName));
}

// Takes finished fits from the fit thread. Runs from the event loop, so never inside a display-loop call.
void SpikeClusterStore::collectFitResults()
{
    SpikeClusterFitThread::Result result;
    while (fitThread->takeResult(result)) {
        std::map<std::string, Entry>::iterator it = entries.find(result.channelName);
        if (it == entries.end()) continue;
        Entry& entry = it->second;
        if (entry.phase != Fitting || entry.jobId != result.id) continue;  // Cancelled or superseded.
        const QString channelName = QString::fromStdString(result.channelName);

        entry.phase = Idle;
        entry.jobId = 0;
        if (!result.ok) {
            entry.message = QString::fromStdString(result.error).toLower();
            entry.numCollected = 0;
            recount();
            emit statusChanged(channelName);
            continue;
        }

        std::shared_ptr<Fitted> fitted = std::make_shared<Fitted>();
        fitted->channelNames = entry.channelNames;
        fitted->invSigma = entry.invSigma;
        fitted->negative = entry.negative;
        fitted->numTrainingSpikes = (int) result.units.size();
        fitted->model = std::move(result.model);
        // Retraining: keep the numbers (colors) of units that are still there.
        if (entry.fitted && entry.fitted->channelNames == fitted->channelNames) {
            SpikeClusterMath::matchUnitNumbers(fitted->model, entry.fitted->model, &result.units);
        }
        entry.fitted = fitted;
        entry.message.clear();
        entry.numCollected = 0;

        // The scatter plot starts with the (most recent) training spikes, as the new model labels them.
        const int numSpikes = (int) result.units.size();
        const int first = std::max(0, numSpikes - ScatterCapacity);
        entry.scatter.clear();
        entry.scatter.reserve(ScatterCapacity);
        for (int i = first; i < numSpikes; ++i) {
            SpikeClusterPoint point;
            for (int k = 0; k < SpikeClusterMath::NumScores; ++k) {
                point.scores[k] = result.scores[(size_t) i * SpikeClusterMath::NumScores + k];
            }
            point.unit = result.units[i];
            entry.scatter.push_back(point);
        }
        entry.scatterNext = (int) entry.scatter.size() % ScatterCapacity;
        ++entry.scatterSerial;

        recount();
        emit unitsChanged(channelName);
        emit statusChanged(channelName);
    }
}

void SpikeClusterStore::rescanFinished()
{
    // The set of channels may have changed. Drop every entry that refers to a channel that is gone; models of
    // channels that are still there stay valid, because waveforms are looked up by name on every use.
    std::vector<std::string> removed;
    for (std::pair<const std::string, Entry>& item : entries) {
        Entry& entry = item.second;
        entry.scanStarted = false;
        bool valid = true;
        std::vector<std::string> names = entry.channelNames;
        if (entry.fitted) names.insert(names.end(), entry.fitted->channelNames.begin(), entry.fitted->channelNames.end());
        names.push_back(item.first);
        for (const std::string& name : names) {
            Channel* channel = state->signalSources->channelByName(name);
            if (!channel || channel->getSignalType() != AmplifierSignal) valid = false;
        }
        if (!valid) removed.push_back(item.first);
    }
    for (const std::string& name : removed) clear(name);
}
