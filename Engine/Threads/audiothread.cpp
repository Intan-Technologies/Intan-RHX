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

#include <QMediaDevices>
#include <algorithm>
#include <cmath>
#include <map>
#include "signalsources.h"
#include "audiothread.h"

AudioThread::AudioThread(SystemState *state_, WaveformFifo *waveformFifo_, const double sampleRate_, QObject *parent) :
    QThread(parent),
    state(state_),
    waveformFifo(waveformFifo_),
    volume(0),
    threshold(0),
    minVolume(state_->audioVolume->getMinValue()),
    maxVolume(state->audioVolume->getMaxValue()),
    minThreshold(state->audioThreshold->getMinValue()),
    maxThreshold(state->audioThreshold->getMaxValue()),
    sampleRate(sampleRate_),
    keepGoing(false),
    running(false),
    stopThread(false),
    toneMinFrequency(-1),
    toneMaxFrequency(-1),
    toneDurationSamples(2),
    toneRampSamples(1)
{
}

void AudioThread::initialize()
{
    QAudioDevice defaultDevice(QMediaDevices::defaultAudioOutput());
    mFormat = defaultDevice.preferredFormat();
    mFormat.setChannelConfig(QAudioFormat::ChannelConfigMono);
    mFormat.setSampleFormat(QAudioFormat::Float);
    numSoundBytes = NumSoundSamples * mFormat.bytesPerSample();


    // Initialize variables.
    currentValue = 0.0F;
    nextValue = 0.0F;
    interpRatio = 0.0;
    interpLength = 0;
    dataRatio = sampleRate / mFormat.sampleRate();
    rawBlockSampleSize = ceil(dataRatio * NumSoundSamples);

    // Initialize raw data (microVolts) array.
    rawDatauV = new float[rawBlockSampleSize];
    for (int i = 0; i < rawBlockSampleSize; ++i) {
        rawDatauV[i] = 0.0F;
    }

    // Initialize interp float array.
    interpFloats = new float[NumSoundSamples];
    for (int i = 0; i < NumSoundSamples; ++i) {
        interpFloats[i] = 0.0F;
    }

    // Initialize buffer.
    finalSoundBytesBuffer.resize(numSoundBytes * mFormat.channelCount());
    for (int i = 0; i < numSoundBytes; ++i) {
        finalSoundBytesBuffer[i] = 0;
    }

    // Initialize spike tone state.  Monitored channels and tone pitches are assigned on the first block.
    spikeScratch.assign(rawBlockSampleSize, 0);
    resetSpikeTones();

    // Create audio IO and output device.
    mAudioSink = std::make_unique<QAudioSink>(defaultDevice, mFormat);
    connect(mAudioSink.get(), SIGNAL(stateChanged(QAudio::State)), this, SLOT(catchError()));
    qreal linearVolume = QAudio::convertVolume(volume / qreal(100), QAudio::LogarithmicVolumeScale, QAudio::LinearVolumeScale);
    mAudioSink->setVolume(linearVolume);
}


void AudioThread::run()
{
    while (!stopThread) {
        if (keepGoing) {
            running = true;

            // Any 'start up' code goes here.
            initialize();
            QBuffer m_buffer;
            m_buffer.setBuffer(&finalSoundBytesBuffer);
            m_buffer.open(QIODevice::ReadOnly);

            while (keepGoing && !stopThread) {

                if (!state->running) {
                    qApp->processEvents();
                    continue;
                }

                // Start audio (if it's not started already)
                if (mAudioSink->state() != QAudio::ActiveState) {
                    mAudioSink->start(&m_buffer);
                }

                // Wait for samples to arrive from WaveformFifo (enough where, when scaled to audio sample rate, NumSoundSamples can be written)
                if (waveformFifo->requestReadNewData(WaveformFifo::ReaderAudio, rawBlockSampleSize)) {
                    m_buffer.seek(0);

                    updateVolumeAndThreshold();
                    bool spikeToneMode = (state->audioMode->getValue() == "SpikeTones");

                    if (spikeToneMode) {
                        // Find detected spikes on all monitored channels
                        readSpikeOnsetsFromWaveformFifo();
                    } else {
                        // Drop any leftover tone bursts, so returning to spike tone mode starts fresh.
                        if (!toneVoices.empty()) resetSpikeTones();

                        // Populate rawData from WaveformFifo
                        if (!fillBufferFromWaveformFifo()) {
                            qDebug() << "Error with fillBufferFromWaveformFifo()";
                        }
                    }
                    waveformFifo->freeOldData(WaveformFifo::ReaderAudio);

                    if (spikeToneMode) {
                        // Populate finalSoundBytesBuffer with a tone burst for each detected spike
                        renderSpikeTones();
                    } else {
                        // Populate finalSoundBytesBuffer from rawData
                        processAudioData();
                    }

                } else {
                    // Probably could sleep here for a while
                    qApp->processEvents();
                }
           }

           // Any 'finish up' code goes here.
           mAudioSink->stop();

           delete [] rawDatauV;
           delete [] interpFloats;

           running = false;
        } else {
            usleep(1000);
        }
    }
}

void AudioThread::startRunning()
{
    keepGoing = true;
}

void AudioThread::stopRunning()
{
    keepGoing = false;
}

void AudioThread::close()
{
    keepGoing = false;
    stopThread = true;
}

void AudioThread::updateVolumeAndThreshold()
{
    // Update volume and noise slicer threshold values.
    // Out of an abundance of caution, bound these values read from state in case of any glitches due to threading issues.
    if (volume != state->audioVolume->getValue()) {
        volume = qBound(minVolume, state->audioVolume->getValue(), maxVolume);
        qreal linearVolume = QAudio::convertVolume(volume / qreal(100), QAudio::LogarithmicVolumeScale, QAudio::LinearVolumeScale);
        mAudioSink->setVolume(linearVolume);
    }
    if (threshold != state->audioThreshold->getValue()) {
        threshold = qBound(minThreshold, state->audioThreshold->getValue(), maxThreshold);
    }
}

bool AudioThread::fillBufferFromWaveformFifo()
{
    // Fill rawDatauV with samples from waveformFifo, based on single selected channel.
    bool validAudioSource = true;
    QString selectedChannelName = state->signalSources->singleSelectedAmplifierChannelName();
    if (selectedChannelName.isEmpty()) validAudioSource = false;
    QString selectedChannelFilterName = selectedChannelName + "|" + state->audioFilter->getDisplayValueString();
    if (!waveformFifo->gpuWaveformPresent(selectedChannelFilterName.toStdString())) {
        qDebug() << "Failure... channel name: " << selectedChannelFilterName;
        validAudioSource = false;
    }
    GpuWaveformAddress waveformAddress = waveformFifo->getGpuWaveformAddress(selectedChannelFilterName.toStdString());
    if (waveformAddress.waveformIndex < 0) validAudioSource = false;

    QString newChannelString;
    if (validAudioSource) {
        newChannelString = selectedChannelFilterName;
        for (int i = 0; i < rawBlockSampleSize; ++i) {
            rawDatauV[i] = waveformFifo->getGpuAmplifierData(WaveformFifo::ReaderAudio, waveformAddress, i);
        }
    } else {
        newChannelString = "";
        for (int i = 0; i < rawBlockSampleSize; ++i) {
            rawDatauV[i] = 0.0F;
        }
    }
    if (newChannelString != currentChannelString) {
        emit newChannel(newChannelString);
        currentChannelString = newChannelString;
    }

    return validAudioSource;
}

void AudioThread::processAudioData()
{
    // Do floating point interpolation.
    originalSamplesCopied = 0;
    soundSamplesCopied = 0;
    while (originalSamplesCopied < rawBlockSampleSize) {
        currentValue = nextValue;
        nextValue = rawDatauV[originalSamplesCopied];

        while (interpRatio < 1.0) {
            // Ensure that no writing beyond allocated memory for interpFloats occurs
            if (soundSamplesCopied >= NumSoundSamples) {
                break;
            }
            interpFloats[soundSamplesCopied++] = currentValue + interpRatio * (nextValue - currentValue);
            interpRatio += dataRatio;
        }

        interpRatio = interpRatio - floor(interpRatio);
        ++originalSamplesCopied;
    }

    // Extra while loop that will execute occasionally to make sure no samples are dropped due to remainder in interp ratio
    while (soundSamplesCopied < NumSoundSamples) {
        interpFloats[soundSamplesCopied] = interpFloats[soundSamplesCopied - 1];
        ++soundSamplesCopied;
    }

    // Do thresholding.
    for (int i = 0; i < soundSamplesCopied; ++i) {
        if (interpFloats[i] > threshold) {
            interpFloats[i] -= threshold;
        } else if (interpFloats[i] < -threshold) {
            interpFloats[i] += threshold;
        } else {
            interpFloats[i] = 0.0F;
        }
    }

    float myMin = 0.0f;
    float myMax = 0.0f;
    for (int i = 0; i < soundSamplesCopied; ++i) {
        if (interpFloats[i] > myMax) {
            myMax = interpFloats[i];
        }
        if (interpFloats[i] < myMin) {
            myMin = interpFloats[i];
        }
    }

    // Scale from -ClipLevel:+ClipLevel to -1.0:1.0
    // Default: ClipLevel = 6000.0;
    for (int i = 0; i < soundSamplesCopied; ++i) {
        interpFloats[i] = interpFloats[i] / ClipLevel;

        // Clamp any values outside this range to max/min values
        if (interpFloats[i] > 1.0) {
            interpFloats[i] = 1.0;
        } else if (interpFloats[i] < -1.0) {
            interpFloats[i] = -1.0;
        }

        // Additional volume scaling (+-1 to +-VolumeBoost)
        // Default: VolumeBoost = 10.0;
        interpFloats[i] = interpFloats[i] * VolumeBoost;
    }

    convertToSoundBytes(soundSamplesCopied);
}

void AudioThread::resetSpikeTones()
{
    toneChannelNames.clear();
    newToneChannelNames.clear();
    toneSpikeWaveforms.clear();
    toneVoices.clear();
    toneOnsets.clear();
    toneMinFrequency = -1;
    toneMaxFrequency = -1;
}

void AudioThread::updateToneChannels()
{
    // Build the list of monitored amplifier channels, in port/channel order.
    const bool allEnabled = (state->audioSpikeToneChannels->getValue() == "AllEnabled");
    SignalSources* signalSources = state->signalSources;

    newToneChannelNames.clear();
    for (int group = 0; group < signalSources->numPortGroups(); ++group) {
        SignalGroup* signalGroup = signalSources->portGroupByIndex(group);
        for (int signal = 0; signal < signalGroup->numChannels(); ++signal) {
            Channel* channel = signalGroup->channelByIndex(signal);
            if (channel->getSignalType() != AmplifierSignal) continue;
            if (allEnabled ? channel->isEnabled() : channel->isSelected()) {
                newToneChannelNames.push_back(channel->getNativeNameString());
            }
        }
    }

    if (newToneChannelNames != toneChannelNames) {
        // Carry over the state of voices whose channel is still monitored, so bursts already playing aren't cut off.
        std::map<std::string, ToneVoice> oldVoices;
        for (int v = 0; v < (int) toneChannelNames.size(); ++v) {
            oldVoices[toneChannelNames[v]] = toneVoices[v];
        }

        toneChannelNames.swap(newToneChannelNames);
        const int numVoices = (int) toneChannelNames.size();
        toneVoices.assign(numVoices, ToneVoice());
        toneSpikeWaveforms.assign(numVoices, nullptr);
        toneOnsets.resize(numVoices);
        for (int v = 0; v < numVoices; ++v) {
            auto oldVoice = oldVoices.find(toneChannelNames[v]);
            if (oldVoice != oldVoices.end()) toneVoices[v] = oldVoice->second;

            std::string spikeWaveName = toneChannelNames[v] + "|SPK";
            if (waveformFifo->gpuWaveformPresent(spikeWaveName)) {
                toneSpikeWaveforms[v] = waveformFifo->getDigitalWaveformPointer(spikeWaveName);
            }
        }

        toneMinFrequency = -1;  // Force pitches to be reassigned across the new set of channels.
    }

    QString newChannelString = toneChannelNames.empty() ? tr("Tones: none") :
                                                          tr("Tones: %1 ch").arg((int) toneChannelNames.size());
    if (newChannelString != currentChannelString) {
        emit newChannel(newChannelString);
        currentChannelString = newChannelString;
    }
}

void AudioThread::updateToneFrequencies()
{
    // Out of an abundance of caution, bound these values read from state in case of any glitches due to threading issues.
    const double audioSampleRate = mFormat.sampleRate();
    const int durationMs = qBound(state->audioToneDuration->getMinValue(), state->audioToneDuration->getValue(),
                                  state->audioToneDuration->getMaxValue());
    toneDurationSamples = std::max(2, (int) std::lround(durationMs * audioSampleRate / 1000.0));
    toneRampSamples = std::max(1, std::min((int) std::lround(ToneRampMs * audioSampleRate / 1000.0), toneDurationSamples / 3));

    const int minFrequency = qBound(state->audioToneMinFrequency->getMinValue(), state->audioToneMinFrequency->getValue(),
                                    state->audioToneMinFrequency->getMaxValue());
    const int maxFrequency = qBound(state->audioToneMaxFrequency->getMinValue(), state->audioToneMaxFrequency->getValue(),
                                    state->audioToneMaxFrequency->getMaxValue());
    if (minFrequency == toneMinFrequency && maxFrequency == toneMaxFrequency) return;
    toneMinFrequency = minFrequency;
    toneMaxFrequency = maxFrequency;

    // Spread pitches evenly on a log scale across the monitored channels: the first channel gets the lowest
    // frequency and the last gets the highest.  A single channel gets the (geometric) middle of the range.
    double high = std::min((double) std::max(minFrequency, maxFrequency), 0.45 * audioSampleRate);
    double low = std::min((double) std::min(minFrequency, maxFrequency), high);
    const int numVoices = (int) toneVoices.size();
    for (int v = 0; v < numVoices; ++v) {
        double frequency = (numVoices == 1) ? std::sqrt(low * high) :
                                              low * std::pow(high / low, (double) v / (double) (numVoices - 1));
        toneVoices[v].phaseIncrement = frequency / audioSampleRate;
    }
}

void AudioThread::readSpikeOnsetsFromWaveformFifo()
{
    updateToneChannels();
    updateToneFrequencies();

    // For each monitored channel, record the audio sample index at which each detected spike occurred.
    // Spikes flagged as likely artifacts are skipped.
    const int numVoices = (int) toneVoices.size();
    for (int v = 0; v < numVoices; ++v) {
        toneOnsets[v].clear();
        if (!toneSpikeWaveforms[v]) continue;
        waveformFifo->copyDigitalData(WaveformFifo::ReaderAudio, spikeScratch.data(), toneSpikeWaveforms[v], 0, rawBlockSampleSize);
        for (int i = 0; i < rawBlockSampleSize; ++i) {
            uint16_t spikeId = spikeScratch[i];
            if (spikeId != SpikeIdNoSpike && !(spikeId & SpikeIdLikelyArtifact)) {
                int onset = (int) (i / dataRatio);  // amplifier sample index -> audio sample index
                toneOnsets[v].push_back(std::min(onset, NumSoundSamples - 1));
            }
        }
    }
}

void AudioThread::renderSpikeTones()
{
    for (int i = 0; i < NumSoundSamples; ++i) {
        interpFloats[i] = 0.0F;
    }

    // Mix one voice per monitored channel.  Bursts that run past the end of this block carry over into the next one.
    const int numVoices = (int) toneVoices.size();
    for (int v = 0; v < numVoices; ++v) {
        ToneVoice& voice = toneVoices[v];
        int position = 0;
        for (int onset : toneOnsets[v]) {
            renderToneVoice(voice, position, onset);  // Continue any burst already playing, up to this spike
            triggerToneVoice(voice);
            position = onset;
        }
        renderToneVoice(voice, position, NumSoundSamples);
    }

    // Soft limiter, so many overlapping bursts saturate smoothly instead of clipping harshly.
    for (int i = 0; i < NumSoundSamples; ++i) {
        interpFloats[i] = std::tanh(interpFloats[i]);
    }

    convertToSoundBytes(NumSoundSamples);
}

void AudioThread::triggerToneVoice(ToneVoice& voice) const
{
    if (!voice.active) {
        voice.active = true;
        voice.elapsed = 0;
        return;
    }

    // A spike arrived while this channel's previous burst is still sounding: extend the burst without a jump in
    // amplitude.  If it's still fading in, let it continue.  Otherwise, re-enter the attack ramp at the current
    // level (full level maps to the end of the ramp, so a sustained burst simply restarts its sustain).
    if (voice.elapsed < toneRampSamples) return;
    double level = toneEnvelope(voice.elapsed);
    double rampPosition = std::acos(qBound(-1.0, 1.0 - 2.0 * level, 1.0)) / Pi;
    voice.elapsed = (int) std::lround(rampPosition * toneRampSamples);
}

void AudioThread::renderToneVoice(ToneVoice& voice, int fromSample, int toSample)
{
    for (int i = fromSample; i < toSample && voice.active; ++i) {
        interpFloats[i] += ToneAmplitude * toneEnvelope(voice.elapsed) * (float) std::sin(TwoPi * voice.phase);
        voice.phase += voice.phaseIncrement;
        if (voice.phase >= 1.0) voice.phase -= 1.0;
        if (++voice.elapsed >= toneDurationSamples) voice.active = false;
    }
}

// Raised-cosine attack and release around a flat sustain, so bursts start and stop without clicks.
float AudioThread::toneEnvelope(int n) const
{
    if (n < 0 || n >= toneDurationSamples) return 0.0F;
    if (n < toneRampSamples) {
        return (float) (0.5 * (1.0 - std::cos(Pi * n / toneRampSamples)));
    }
    int samplesLeft = toneDurationSamples - n;
    if (samplesLeft < toneRampSamples) {
        return (float) (0.5 * (1.0 - std::cos(Pi * samplesLeft / toneRampSamples)));
    }
    return 1.0F;
}

void AudioThread::convertToSoundBytes(int numSamples)
{
    // Convert to correct format for audio output
    // Adapted from Qt example "audiooutput", version 6.8.2
    char *ptr = finalSoundBytesBuffer.data();
    for (int i = 0; i < numSamples; ++i) {
        for (int j = 0; j < mFormat.channelCount(); ++j) {
            switch (mFormat.sampleFormat()) {
            case QAudioFormat::UInt8:
                qToLittleEndian<quint8>((1.0 + interpFloats[i] / 2 * 255), ptr);
                ptr += sizeof(quint8);
                break;
            case QAudioFormat::Int16:
                qToLittleEndian<qint16>(interpFloats[i] * 32767);
                ptr += sizeof(qint16);
                break;
            case QAudioFormat::Int32:
                qToLittleEndian<int32_t>(interpFloats[i] * std::numeric_limits<qint32>::max());
                ptr += sizeof(qint32);
                break;
            case QAudioFormat::Float:
                qToLittleEndian<float>(interpFloats[i], ptr);
                ptr += sizeof(float);
                break;
            default:
                break;
            }
        }
    }
}

void AudioThread::catchError()
{
    QAudio::Error errorValue = mAudioSink->error();
    switch (errorValue) {
    case QAudio::NoError:
        break;
    case QAudio::OpenError:
        qDebug().noquote() << "rhx-audio: Open Error";
        break;
    case QAudio::IOError:
        qDebug().noquote() << "rhx-audio: IO Error";
        break;
    case QAudio::UnderrunError:
        qDebug().noquote() << "rhx-audio: Underrun Error";
        break;
    case QAudio::FatalError:
        qDebug().noquote() << "rhx-audio: Fatal Error";
        break;
    }
}
