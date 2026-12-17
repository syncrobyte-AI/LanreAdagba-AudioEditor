#pragma once

#include <vector>
#include <array>
#include <complex>
#include "AudioEngine.h"

struct SpectralSelection {
    double startTime = 0.0;     // in seconds
    double endTime = 0.0;       // in seconds
    double startFreq = 0.0;     // in Hz
    double endFreq = 0.0;       // in Hz
};

struct SpectrogramData {
    std::vector<std::vector<float>> magnitudes; // [time_column][freq_bin] in dB
    size_t fftSize = 2048;
    size_t hopSize = 512;
    size_t numColumns = 0;
    size_t numBins = 1025;
    double sampleRate = 48000.0;
};

struct SpectralHistoryItem {
    int channel = 0;
    size_t startFrame = 0;
    std::vector<float> originalSamples;
};

class SpectralRepair {
public:
    // Computes the spectrogram magnitude data for a given channel in the audio file
    static SpectrogramData computeSpectrogram(const AudioFile& file, int channel = 0);

    // Applies surgical frequency-based attenuation (gain reduction) to a selected region
    // Returns a SpectralHistoryItem containing the original samples to back up for undo
    static bool applyAttenuation(AudioFile& file, const SpectralSelection& selection, float attenuationDb, int channel, SpectralHistoryItem& outHistory);

    // Reconstructs/interpolates the selected region using coherent phase and magnitude boundary data
    // Returns a SpectralHistoryItem containing the original samples to back up for undo
    static bool applyInterpolation(AudioFile& file, const SpectralSelection& selection, int channel, SpectralHistoryItem& outHistory);
};
