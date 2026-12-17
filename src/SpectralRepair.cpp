#include "SpectralRepair.h"
#include <cmath>
#include <algorithm>
#include <iostream>
#include "kiss_fft.h"
#include "kiss_fftr.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

SpectrogramData SpectralRepair::computeSpectrogram(const AudioFile& file, int channel) {
    SpectrogramData data;
    data.sampleRate = file.sampleRate;
    data.fftSize = 2048;
    data.numBins = data.fftSize / 2 + 1; // 1025

    if (file.totalFrames == 0 || channel < 0 || channel >= static_cast<int>(file.channels)) {
        return data;
    }

    // Adaptive hop sizing to cap columns under 2048
    data.hopSize = std::max(512ULL, file.totalFrames / 2048);
    
    if (file.totalFrames <= data.fftSize) {
        data.numColumns = 1;
    } else {
        data.numColumns = (file.totalFrames - data.fftSize) / data.hopSize + 1;
    }

    data.magnitudes.resize(data.numColumns, std::vector<float>(data.numBins, -96.0f));

    // Allocate KissFFT real-to-complex config
    kiss_fftr_cfg cfg = kiss_fftr_alloc(static_cast<int>(data.fftSize), 0, nullptr, nullptr);
    if (!cfg) return data;

    std::vector<float> window(data.fftSize);
    for (size_t i = 0; i < data.fftSize; ++i) {
        window[i] = 0.5f * (1.0f - cosf(2.0f * static_cast<float>(M_PI) * i / (data.fftSize - 1)));
    }

    std::vector<float> inputFrame(data.fftSize);
    std::vector<kiss_fft_cpx> outputSpectrum(data.numBins);

    for (size_t col = 0; col < data.numColumns; ++col) {
        size_t startFrame = col * data.hopSize;
        
        // Window the frame
        for (size_t i = 0; i < data.fftSize; ++i) {
            size_t idx = startFrame + i;
            float sample = (idx < file.totalFrames) ? file.channelsData[channel][idx] : 0.0f;
            inputFrame[i] = sample * window[i];
        }

        // Run FFT
        kiss_fftr(cfg, inputFrame.data(), outputSpectrum.data());

        // Convert to dB
        for (size_t bin = 0; bin < data.numBins; ++bin) {
            float r = outputSpectrum[bin].r;
            float i = outputSpectrum[bin].i;
            // Normalize by FFT_SIZE / 2
            float mag = sqrtf(r * r + i * i) / (data.fftSize / 2.0f);
            // Limit floor to -96 dB
            float db = 20.0f * log10f(std::max(mag, 1.58e-5f));
            data.magnitudes[col][bin] = db;
        }
    }

    kiss_fftr_free(cfg);
    return data;
}

bool SpectralRepair::applyAttenuation(AudioFile& file, const SpectralSelection& selection, float attenuationDb, int channel, SpectralHistoryItem& outHistory) {
    if (channel < 0 || channel >= static_cast<int>(file.channels)) return false;

    size_t startFrame = static_cast<size_t>(selection.startTime * file.sampleRate);
    size_t endFrame = static_cast<size_t>(selection.endTime * file.sampleRate);
    
    startFrame = std::min(startFrame, file.totalFrames);
    endFrame = std::min(endFrame, file.totalFrames);

    if (startFrame >= endFrame) return false;

    // Save backup of original samples for undo
    outHistory.channel = channel;
    outHistory.startFrame = startFrame;
    outHistory.originalSamples.assign(
        file.channelsData[channel].begin() + startFrame,
        file.channelsData[channel].begin() + endFrame
    );

    double binFreqWidth = static_cast<double>(file.sampleRate) / 2048.0;
    size_t startBin = static_cast<size_t>(selection.startFreq / binFreqWidth);
    size_t endBin = static_cast<size_t>(selection.endFreq / binFreqWidth);
    
    if (startBin > endBin) std::swap(startBin, endBin);
    startBin = std::min(startBin, (size_t)1024);
    endBin = std::min(endBin, (size_t)1024);

    size_t processStart = (startFrame > 2048) ? startFrame - 2048 : 0;
    size_t processEnd = std::min(endFrame + 2048, file.totalFrames);
    size_t len = processEnd - processStart;

    if (len < 2048) return true; // too short to process with 2048 FFT

    std::vector<float> outBuf(len, 0.0f);
    std::vector<float> winSum(len, 0.0f);

    kiss_fftr_cfg fftCfg = kiss_fftr_alloc(2048, 0, nullptr, nullptr);
    kiss_fftr_cfg ifftCfg = kiss_fftr_alloc(2048, 1, nullptr, nullptr);
    if (!fftCfg || !ifftCfg) {
        if (fftCfg) kiss_fftr_free(fftCfg);
        if (ifftCfg) kiss_fftr_free(ifftCfg);
        return false;
    }

    size_t numHops = (len - 2048) / 512 + 1;
    std::vector<float> window(2048);
    for (size_t i = 0; i < 2048; ++i) {
        window[i] = 0.5f * (1.0f - cosf(2.0f * static_cast<float>(M_PI) * i / 2047.0f));
    }

    std::vector<float> inputFrame(2048);
    std::vector<kiss_fft_cpx> spectrum(1025);
    std::vector<float> reconstructed(2048);

    for (size_t hop = 0; hop < numHops; ++hop) {
        size_t localStart = hop * 512;
        size_t globalStart = processStart + localStart;

        // Window input
        for (size_t i = 0; i < 2048; ++i) {
            inputFrame[i] = file.channelsData[channel][globalStart + i] * window[i];
        }

        // Run FFT
        kiss_fftr(fftCfg, inputFrame.data(), spectrum.data());

        // Center index of current window in file
        size_t windowCenter = globalStart + 1024;
        if (windowCenter >= startFrame && windowCenter <= endFrame) {
            float gain = powf(10.0f, attenuationDb / 20.0f);
            for (size_t bin = startBin; bin <= endBin; ++bin) {
                spectrum[bin].r *= gain;
                spectrum[bin].i *= gain;
            }
        }

        // Inverse FFT
        kiss_fftri(ifftCfg, spectrum.data(), reconstructed.data());

        // Overlap-add with output windowing
        for (size_t i = 0; i < 2048; ++i) {
            outBuf[localStart + i] += (reconstructed[i] / 2048.0f) * window[i];
            winSum[localStart + i] += window[i] * window[i];
        }
    }

    // Write back normalized audio only inside selection boundaries
    for (size_t i = 0; i < len; ++i) {
        size_t globalIdx = processStart + i;
        if (globalIdx >= startFrame && globalIdx < endFrame) {
            if (winSum[i] > 1e-4f) {
                file.channelsData[channel][globalIdx] = outBuf[i] / winSum[i];
            }
        }
    }

    kiss_fftr_free(fftCfg);
    kiss_fftr_free(ifftCfg);
    return true;
}

bool SpectralRepair::applyInterpolation(AudioFile& file, const SpectralSelection& selection, int channel, SpectralHistoryItem& outHistory) {
    if (channel < 0 || channel >= static_cast<int>(file.channels)) return false;

    size_t startFrame = static_cast<size_t>(selection.startTime * file.sampleRate);
    size_t endFrame = static_cast<size_t>(selection.endTime * file.sampleRate);

    startFrame = std::min(startFrame, file.totalFrames);
    endFrame = std::min(endFrame, file.totalFrames);

    if (startFrame >= endFrame) return false;

    // Save backup of original samples for undo
    outHistory.channel = channel;
    outHistory.startFrame = startFrame;
    outHistory.originalSamples.assign(
        file.channelsData[channel].begin() + startFrame,
        file.channelsData[channel].begin() + endFrame
    );

    double binFreqWidth = static_cast<double>(file.sampleRate) / 2048.0;
    size_t startBin = static_cast<size_t>(selection.startFreq / binFreqWidth);
    size_t endBin = static_cast<size_t>(selection.endFreq / binFreqWidth);

    if (startBin > endBin) std::swap(startBin, endBin);
    startBin = std::min(startBin, (size_t)1024);
    endBin = std::min(endBin, (size_t)1024);

    // Compute left and right boundary healthy blocks (fully outside muted range)
    size_t L_center = (startFrame >= 2048) ? startFrame - 2048 : 0;
    size_t R_center = std::min(endFrame, file.totalFrames - 2048);

    if (file.totalFrames < 2048) return true; // too short to interpolate with 2048 FFT

    kiss_fftr_cfg fftCfg = kiss_fftr_alloc(2048, 0, nullptr, nullptr);
    kiss_fftr_cfg ifftCfg = kiss_fftr_alloc(2048, 1, nullptr, nullptr);
    if (!fftCfg || !ifftCfg) {
        if (fftCfg) kiss_fftr_free(fftCfg);
        if (ifftCfg) kiss_fftr_free(ifftCfg);
        return false;
    }

    std::vector<float> window(2048);
    for (size_t i = 0; i < 2048; ++i) {
        window[i] = 0.5f * (1.0f - cosf(2.0f * static_cast<float>(M_PI) * i / 2047.0f));
    }

    // FFT of Left boundary block
    std::vector<float> L_frame(2048);
    std::vector<kiss_fft_cpx> L_spectrum(1025);
    for (size_t i = 0; i < 2048; ++i) {
        L_frame[i] = file.channelsData[channel][L_center + i] * window[i];
    }
    kiss_fftr(fftCfg, L_frame.data(), L_spectrum.data());

    // FFT of Right boundary block
    std::vector<float> R_frame(2048);
    std::vector<kiss_fft_cpx> R_spectrum(1025);
    for (size_t i = 0; i < 2048; ++i) {
        R_frame[i] = file.channelsData[channel][R_center + i] * window[i];
    }
    kiss_fftr(fftCfg, R_frame.data(), R_spectrum.data());

    size_t processStart = (startFrame > 2048) ? startFrame - 2048 : 0;
    size_t processEnd = std::min(endFrame + 2048, file.totalFrames);
    size_t len = processEnd - processStart;

    std::vector<float> outBuf(len, 0.0f);
    std::vector<float> winSum(len, 0.0f);

    size_t numHops = (len - 2048) / 512 + 1;
    std::vector<float> inputFrame(2048);
    std::vector<kiss_fft_cpx> spectrum(1025);
    std::vector<float> reconstructed(2048);

    for (size_t hop = 0; hop < numHops; ++hop) {
        size_t localStart = hop * 512;
        size_t globalStart = processStart + localStart;

        // Window input
        for (size_t i = 0; i < 2048; ++i) {
            inputFrame[i] = file.channelsData[channel][globalStart + i] * window[i];
        }

        // Run FFT
        kiss_fftr(fftCfg, inputFrame.data(), spectrum.data());

        // Center index of current window
        size_t windowCenter = globalStart + 1024;
        if (windowCenter >= startFrame && windowCenter <= endFrame) {
            // Find interpolation alpha (using frame starts)
            float alpha = 0.5f;
            if (R_center > L_center) {
                float dist = static_cast<float>(globalStart) - static_cast<float>(L_center);
                alpha = dist / static_cast<float>(R_center - L_center);
                alpha = std::max(0.0f, std::min(1.0f, alpha));
            }

            for (size_t bin = startBin; bin <= endBin; ++bin) {
                // Left magnitude and phase
                float L_r = L_spectrum[bin].r;
                float L_i = L_spectrum[bin].i;
                float L_mag = sqrtf(L_r * L_r + L_i * L_i);
                float L_phase = atan2f(L_i, L_r);

                // Right magnitude and phase
                float R_r = R_spectrum[bin].r;
                float R_i = R_spectrum[bin].i;
                float R_mag = sqrtf(R_r * R_r + R_i * R_i);
                float R_phase = atan2f(R_i, R_r);

                // Interpolated magnitude
                float interpMag = (1.0f - alpha) * L_mag + alpha * R_mag;

                // Coherent Phase Propagation with phase unwrapping
                float dp = R_phase - L_phase;
                while (dp < -static_cast<float>(M_PI)) dp += 2.0f * static_cast<float>(M_PI);
                while (dp > static_cast<float>(M_PI)) dp -= 2.0f * static_cast<float>(M_PI);
                float interpPhase = L_phase + alpha * dp;

                // Reconstruct complex coefficients
                spectrum[bin].r = interpMag * cosf(interpPhase);
                spectrum[bin].i = interpMag * sinf(interpPhase);
            }
        }

        // Inverse FFT
        kiss_fftri(ifftCfg, spectrum.data(), reconstructed.data());

        // Overlap-add with output windowing
        for (size_t i = 0; i < 2048; ++i) {
            outBuf[localStart + i] += (reconstructed[i] / 2048.0f) * window[i];
            winSum[localStart + i] += window[i] * window[i];
        }
    }

    // Write back normalized audio inside boundaries
    for (size_t i = 0; i < len; ++i) {
        size_t globalIdx = processStart + i;
        if (globalIdx >= startFrame && globalIdx < endFrame) {
            if (winSum[i] > 1e-4f) {
                file.channelsData[channel][globalIdx] = outBuf[i] / winSum[i];
            }
        }
    }

    kiss_fftr_free(fftCfg);
    kiss_fftr_free(ifftCfg);
    return true;
}
