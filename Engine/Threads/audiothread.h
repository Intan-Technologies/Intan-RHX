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

#ifndef AUDIOTHREAD_H
#define AUDIOTHREAD_H

#include <QThread>
#include <QAudioSink>
#include <QAudioFormat>
#include <QMediaDevices>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include "systemstate.h"
#include "waveformfifo.h"

class AudioThread : public QThread
{
    Q_OBJECT
public:
    explicit AudioThread(SystemState *state_, WaveformFifo *waveformFifo_, const double sampleRate_, QObject *parent = nullptr);

    void run() override;  // QThread 'run()' method that is called when thread is started
    void startRunning();  // Enter run loop.
    void stopRunning();  // Exit run loop.
    bool isActive() const { return running; }  // Is this thread running?
    void close();  // Close thread.

signals:
    void newChannel(QString name);

private slots:
    void catchError();

private:
    const double ClipLevel = 600.0;
    const double VolumeBoost = 10.0;

    const int NumSoundSamples = 8000;
    int numSoundBytes;

    SystemState* state;
    WaveformFifo* waveformFifo;

    int volume;
    int threshold;

    int minVolume;
    int maxVolume;
    int minThreshold;
    int maxThreshold;

    double sampleRate;

    int rawBlockSampleSize;

    float *rawDatauV;
    float *interpFloats;
    QByteArray finalSoundBytesBuffer;

    double dataRatio;

    int originalSamplesCopied;
    int soundSamplesCopied;

    std::atomic_bool keepGoing;
    std::atomic_bool running;
    std::atomic_bool stopThread;

    float currentValue;
    float nextValue;
    double interpRatio;
    int interpLength;

    QAudioFormat mFormat;
    std::unique_ptr<QAudioSink> mAudioSink;
    QDataStream* s;

    QString currentChannelString;

    // Spike tone mode: each detected spike on a monitored channel plays a short, smoothly gated sine burst
    // whose pitch identifies the channel.
    struct ToneVoice {
        double phase = 0.0;           // oscillator phase (cycles, 0 to 1)
        double phaseIncrement = 0.0;  // cycles per audio sample (tone frequency / audio sample rate)
        int elapsed = 0;              // audio samples since burst onset
        bool active = false;
    };

    const float ToneAmplitude = 0.5F;  // Peak amplitude of one tone burst, before the soft limiter
    const double ToneRampMs = 2.0;     // Raised-cosine attack and release time (shortened for very short bursts)

    std::vector<std::string> toneChannelNames;     // Monitored amplifier channels, in port/channel order
    std::vector<std::string> newToneChannelNames;  // Scratch list used to detect changes in the monitored set
    std::vector<uint16_t*> toneSpikeWaveforms;     // WaveformFifo "|SPK" buffer for each monitored channel
    std::vector<ToneVoice> toneVoices;             // One voice per monitored channel
    std::vector<std::vector<int>> toneOnsets;      // Per voice: audio sample indices of spike onsets in this block
    std::vector<uint16_t> spikeScratch;            // Raw spike IDs for one channel over one block
    int toneMinFrequency;
    int toneMaxFrequency;
    int toneDurationSamples;
    int toneRampSamples;

    void initialize();
    void updateVolumeAndThreshold();
    bool fillBufferFromWaveformFifo();
    void processAudioData();

    void resetSpikeTones();
    void updateToneChannels();
    void updateToneFrequencies();
    void readSpikeOnsetsFromWaveformFifo();
    void renderSpikeTones();
    void triggerToneVoice(ToneVoice& voice) const;
    void renderToneVoice(ToneVoice& voice, int fromSample, int toSample);
    float toneEnvelope(int n) const;

    void convertToSoundBytes(int numSamples);
};

#endif // AUDIOTHREAD_H
