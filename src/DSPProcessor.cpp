#include "DSPProcessor.h"
#include <iostream>
#include <numeric>
#include <cassert>

DSPProcessor::DSPProcessor() {
    // Enable FTZ/DAZ for the main thread as well (compilation safeguard)
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
}

DSPProcessor::~DSPProcessor() {
    if (m_fftCfg) {
        free(m_fftCfg);
        m_fftCfg = nullptr;
    }
    if (m_ifftCfg) {
        free(m_ifftCfg);
        m_ifftCfg = nullptr;
    }
}

void DSPProcessor::initialize(double sampleRate, int channels) {
    m_sampleRate = sampleRate;
    m_channels = channels;

    // Reset warning counter
    resetWarningCount();

    // 1. De-clicker Setup
    // History buffer of 11 samples (delay is 5 samples)
    m_declickStates.resize(channels);
    for (auto& s : m_declickStates) {
        s.init(11);
    }

    // 2. Hum Notch Setup
    m_humNotchStates.resize(channels);
    for (auto& chStates : m_humNotchStates) {
        chStates.resize(10); // Max 5 notches for 50Hz, 5 notches for 60Hz
        for (auto& state : chStates) {
            state.reset();
        }
    }
    calculateHumCoefficients();

    // 3. Wiener & VAD Setup (Milestone 2)
    if (m_fftCfg) free(m_fftCfg);
    if (m_ifftCfg) free(m_ifftCfg);
    m_fftCfg = kiss_fftr_alloc(static_cast<int>(FFT_SIZE), 0, nullptr, nullptr);
    m_ifftCfg = kiss_fftr_alloc(static_cast<int>(FFT_SIZE), 1, nullptr, nullptr);

    m_fftInputBuffers.assign(channels, std::vector<float>(FFT_SIZE, 0.0f));
    m_fftOutputAccumulators.assign(channels, std::vector<float>(FFT_SIZE * 2, 0.0f));
    m_fftWriteIdx = 0;

    m_wienerStates.resize(channels);
    m_vadStates.resize(channels);
    for (int ch = 0; ch < channels; ++ch) {
        m_wienerStates[ch].prev_enhanced_power.assign(BIN_COUNT, 0.0f);
        m_wienerStates[ch].noise_variance.assign(BIN_COUNT, 0.001f);
        m_vadStates[ch].prev_magnitude.assign(BIN_COUNT, 0.0f);
        m_vadStates[ch].fluxMean = 0.05f;
        m_vadStates[ch].fluxVar = 0.02f;
    }

    // 4. De-esser Setup
    m_deesserStates.resize(channels);
    for (auto& s : m_deesserStates) {
        s.reset();
    }
    calculateDeesserCoefficients();

    // 5. Noise Gate Setup
    m_gateStates.resize(channels);
    for (auto& s : m_gateStates) {
        s.reset();
    }

    // 6. Compressor Setup
    m_compressorStates.resize(channels);
    for (auto& s : m_compressorStates) {
        s.reset();
    }

    // 7. LUFS Setup
    m_lufsStage1States.resize(channels);
    m_lufsStage2States.resize(channels);
    for (int ch = 0; ch < channels; ++ch) {
        m_lufsStage1States[ch].reset();
        m_lufsStage2States[ch].reset();
    }
    calculateLufsCoefficients();

    // 8. Limiter Setup
    m_limiterStates.resize(channels);
    m_limiterLookaheadSamples = static_cast<size_t>(std::ceil(m_settings.limiter_lookahead_ms * m_sampleRate / 1000.0f));
    if (m_limiterLookaheadSamples > 4000) {
        m_limiterLookaheadSamples = 4000;
    }
    for (auto& s : m_limiterStates) {
        s.init(4096);
    }
}

void DSPProcessor::reset() {
    for (auto& s : m_declickStates) {
        s.init(s.history.size());
    }
    for (auto& chStates : m_humNotchStates) {
        for (auto& s : chStates) {
            s.reset();
        }
    }
    
    // Reset OLA
    m_fftWriteIdx = 0;
    for (auto& buf : m_fftInputBuffers) {
        buf.assign(FFT_SIZE, 0.0f);
    }
    for (auto& acc : m_fftOutputAccumulators) {
        acc.assign(FFT_SIZE * 2, 0.0f);
    }
    
    // Reset Wiener & VAD
    for (int ch = 0; ch < m_channels; ++ch) {
        m_wienerStates[ch].prev_enhanced_power.assign(BIN_COUNT, 0.0f);
        m_wienerStates[ch].noise_variance.assign(BIN_COUNT, 0.001f);
        m_vadStates[ch].prev_magnitude.assign(BIN_COUNT, 0.0f);
        m_vadStates[ch].fluxMean = 0.05f;
        m_vadStates[ch].fluxVar = 0.02f;
    }

    for (auto& s : m_deesserStates) {
        s.reset();
    }
    for (auto& s : m_gateStates) {
        s.reset();
    }
    for (auto& s : m_compressorStates) {
        s.reset();
    }
    for (auto& s : m_lufsStage1States) s.reset();
    for (auto& s : m_lufsStage2States) s.reset();

    for (auto& s : m_limiterStates) {
        s.init(s.delayBuffer.size());
    }
    m_loudnessGain = 1.0f;
}

void DSPProcessor::updateSettings(const DSPSettings& settings) {
    bool deesserFreqChanged = (settings.deesser_frequency != m_settings.deesser_frequency);
    bool limiterLookaheadChanged = (settings.limiter_lookahead_ms != m_settings.limiter_lookahead_ms);

    m_settings = settings;

    if (deesserFreqChanged) {
        calculateDeesserCoefficients();
    }

    if (limiterLookaheadChanged) {
        m_limiterLookaheadSamples = static_cast<size_t>(std::ceil(m_settings.limiter_lookahead_ms * m_sampleRate / 1000.0f));
        if (m_limiterLookaheadSamples > 4000) {
            m_limiterLookaheadSamples = 4000;
        }
    }
}

DSPSettings DSPProcessor::getSettings() const {
    return m_settings;
}

void DSPProcessor::calculateHumCoefficients() {
    m_humNotchCoeffs50.clear();
    m_humNotchCoeffs60.clear();

    const float Q = 50.0f;

    // Helper to compute biquad notch coefficients
    auto computeNotch = [this](float f0, float q_val) {
        BiquadCoeffs coeffs;
        double omega = 2.0 * 3.141592653589793 * f0 / m_sampleRate;
        double alpha = sin(omega) / (2.0 * q_val);
        double cosw = cos(omega);

        double b0 = 1.0;
        double b1 = -2.0 * cosw;
        double b2 = 1.0;
        double a0 = 1.0 + alpha;
        double a1 = -2.0 * cosw;
        double a2 = 1.0 - alpha;

        coeffs.b0 = static_cast<float>(b0 / a0);
        coeffs.b1 = static_cast<float>(b1 / a0);
        coeffs.b2 = static_cast<float>(b2 / a0);
        coeffs.a1 = static_cast<float>(a1 / a0);
        coeffs.a2 = static_cast<float>(a2 / a0);
        return coeffs;
    };

    // Generate 5 harmonics for 50Hz (50, 100, 150, 200, 250)
    for (int i = 1; i <= 5; ++i) {
        float f = 50.0f * i;
        if (f < m_sampleRate * 0.49) {
            m_humNotchCoeffs50.push_back(computeNotch(f, Q));
        }
    }

    // Generate 5 harmonics for 60Hz (60, 120, 180, 240, 300)
    for (int i = 1; i <= 5; ++i) {
        float f = 60.0f * i;
        if (f < m_sampleRate * 0.49) {
            m_humNotchCoeffs60.push_back(computeNotch(f, Q));
        }
    }
}

void DSPProcessor::calculateDeesserCoefficients() {
    // 2nd-order Bandpass filter centered at settings.deesser_frequency, Q = 1.5
    float f0 = m_settings.deesser_frequency;
    float Q = 1.5f;

    double omega = 2.0 * 3.141592653589793 * f0 / m_sampleRate;
    double alpha = sin(omega) / (2.0 * Q);
    double cosw = cos(omega);

    double b0 = alpha;
    double b1 = 0.0;
    double b2 = -alpha;
    double a0 = 1.0 + alpha;
    double a1 = -2.0 * cosw;
    double a2 = 1.0 - alpha;

    m_deesserBpCoeffs.b0 = static_cast<float>(b0 / a0);
    m_deesserBpCoeffs.b1 = static_cast<float>(b1 / a0);
    m_deesserBpCoeffs.b2 = static_cast<float>(b2 / a0);
    m_deesserBpCoeffs.a1 = static_cast<float>(a1 / a0);
    m_deesserBpCoeffs.a2 = static_cast<float>(a2 / a0);
}

float DSPProcessor::processDeclick(int channel, float sample) {
    auto& state = m_declickStates[channel];
    size_t sz = state.history.size();
    size_t centerIdx = sz / 2; // Index 5 for size 11

    // Write to history
    state.history[state.writeIdx] = sample;

    // Get indices relative to write pointer
    // Center sample index:
    size_t actualCenterIdx = (state.writeIdx + 1 + centerIdx) % sz;
    
    // Perform detection based on neighbors
    // Neighbors are all samples in history except the center one
    float predicted = 0.0f;
    float mad = 0.0f; // Mean absolute deviation
    size_t count = 0;

    for (size_t i = 0; i < sz; ++i) {
        if (i != centerIdx) {
            size_t idx = (state.writeIdx + 1 + i) % sz;
            predicted += state.history[idx];
            count++;
        }
    }
    predicted /= static_cast<float>(count);

    for (size_t i = 0; i < sz; ++i) {
        if (i != centerIdx) {
            size_t idx = (state.writeIdx + 1 + i) % sz;
            mad += std::abs(state.history[idx] - predicted);
        }
    }
    mad /= static_cast<float>(count);

    float centerSample = state.history[actualCenterIdx];
    float diff = std::abs(centerSample - predicted);

    // Dynamic threshold: scale factor based on sensitivity
    // sensitivity = 0.0 (least sensitive, high threshold) -> 1.0 (most sensitive, low threshold)
    float scale = (1.0f - m_settings.declick_sensitivity) * 15.0f + 2.0f;
    float threshold = scale * mad + 1e-4f;

    if (diff > threshold) {
        // Interpolate center sample
        state.history[actualCenterIdx] = predicted;
    }

    // Increment write index and return oldest sample (which exits the history)
    float outSample = state.history[(state.writeIdx + 1) % sz];
    state.writeIdx = (state.writeIdx + 1) % sz;

    return outSample;
}

float DSPProcessor::processHumNotch(int channel, float sample) {
    float wet = sample;

    if (m_useNotchSeries50) {
        for (size_t i = 0; i < m_humNotchCoeffs50.size(); ++i) {
            wet = m_humNotchStates[channel][i].process(wet, m_humNotchCoeffs50[i]);
        }
    }
    if (m_useNotchSeries60) {
        for (size_t i = 0; i < m_humNotchCoeffs60.size(); ++i) {
            // Use indices after 50Hz series
            size_t idx = m_humNotchCoeffs50.size() + i;
            if (idx < m_humNotchStates[channel].size()) {
                wet = m_humNotchStates[channel][idx].process(wet, m_humNotchCoeffs60[i]);
            }
        }
    }

    // Blend wet/dry based on hum reduction amount
    float amt = m_settings.hum_reduction_amount;
    return (1.0f - amt) * sample + amt * wet;
}

float DSPProcessor::processDeesser(int channel, float sample) {
    auto& state = m_deesserStates[channel];

    // 1. Run bandpass filter to extract sibilants
    float bp = state.bpFilter.process(sample, m_deesserBpCoeffs);

    // 2. RMS envelope follower
    // Attack coefficient (fast, ~2ms)
    float attCoeff = static_cast<float>(exp(-1.0 / (m_sampleRate * 0.002)));
    // Release coefficient (slow, ~80ms)
    float relCoeff = static_cast<float>(exp(-1.0 / (m_sampleRate * 0.080)));

    float sq = bp * bp;
    if (sq > state.rmsEnvelope) {
        state.rmsEnvelope = attCoeff * state.rmsEnvelope + (1.0f - attCoeff) * sq;
    } else {
        state.rmsEnvelope = relCoeff * state.rmsEnvelope + (1.0f - relCoeff) * sq;
    }

    float rms = sqrtf(std::max(0.0f, state.rmsEnvelope));

    // 3. Sidechain Compressor logic
    float rmsDb = 20.0f * safeLog10(rms);
    float thresholdDb = m_settings.deesser_threshold_db;
    
    float gainReduction = 1.0f;
    if (rmsDb > thresholdDb) {
        // Apply compression ratio (fixed at 4.0 for standard de-essing)
        float ratio = 4.0f;
        float diffDb = rmsDb - thresholdDb;
        float targetDb = thresholdDb + diffDb / ratio;
        float grDb = targetDb - rmsDb; // negative number
        gainReduction = powf(10.0f, grDb / 20.0f);
    }

    // Smooth gain reduction locally with fast coefficient to prevent clicks
    // Recombine: output = dry + sibilant * (gainReduction - 1.0f)
    return sample + bp * (gainReduction - 1.0f);
}

float DSPProcessor::processNoiseGate(int channel, float sample) {
    auto& state = m_gateStates[channel];

    // Envelope detector
    float absVal = std::abs(sample);
    float attCoeff = static_cast<float>(exp(-1.0 / (m_sampleRate * (m_settings.gate_attack_ms / 1000.0))));
    float relCoeff = static_cast<float>(exp(-1.0 / (m_sampleRate * (m_settings.gate_release_ms / 1000.0))));

    if (absVal > state.envelope) {
        state.envelope = attCoeff * state.envelope + (1.0f - attCoeff) * absVal;
    } else {
        state.envelope = relCoeff * state.envelope + (1.0f - relCoeff) * absVal;
    }

    float envDb = 20.0f * safeLog10(state.envelope);
    float targetGain = 1.0f;

    if (envDb < m_settings.gate_threshold_db) {
        // Count hold timer down
        if (state.holdTimerSamples > 0) {
            state.holdTimerSamples -= 1.0f;
            targetGain = 1.0f;
        } else {
            targetGain = 0.0f; // Mute (gate closed)
        }
    } else {
        // Reset hold timer
        state.holdTimerSamples = static_cast<float>(m_sampleRate * (m_settings.gate_hold_ms / 1000.0));
        targetGain = 1.0f;
    }

    // Smooth gain transitions
    float gainCoeff = targetGain > state.currentGain ? attCoeff : relCoeff;
    state.currentGain = gainCoeff * state.currentGain + (1.0f - gainCoeff) * targetGain;

    return sample * state.currentGain;
}

float DSPProcessor::processCompressor(int channel, float sample) {
    auto& state = m_compressorStates[channel];

    // Peak envelope follower
    float absVal = std::abs(sample);
    float attCoeff = static_cast<float>(exp(-1.0 / (m_sampleRate * (m_settings.compressor_attack_ms / 1000.0))));
    float relCoeff = static_cast<float>(exp(-1.0 / (m_sampleRate * (m_settings.compressor_release_ms / 1000.0))));

    if (absVal > state.envelope) {
        state.envelope = attCoeff * state.envelope + (1.0f - attCoeff) * absVal;
    } else {
        state.envelope = relCoeff * state.envelope + (1.0f - relCoeff) * absVal;
    }

    float envDb = 20.0f * safeLog10(state.envelope);
    float grDb = 0.0f;

    float thresh = m_settings.compressor_threshold_db;
    float ratio = m_settings.compressor_ratio;
    float knee = m_settings.compressor_knee_db;

    if (knee > 0.0f) {
        // Soft knee calculation
        if (envDb > thresh - knee / 2.0f) {
            if (envDb < thresh + knee / 2.0f) {
                // Inside knee
                float diff = envDb - (thresh - knee / 2.0f);
                float compression = (1.0f / ratio - 1.0f) * (diff * diff) / (2.0f * knee);
                grDb = compression;
            } else {
                // Above knee
                grDb = (1.0f / ratio - 1.0f) * (envDb - thresh);
            }
        }
    } else {
        // Hard knee
        if (envDb > thresh) {
            grDb = (1.0f / ratio - 1.0f) * (envDb - thresh);
        }
    }

    float targetGain = powf(10.0f, grDb / 20.0f);

    // Smooth gain change
    float gainCoeff = targetGain < state.currentGain ? attCoeff : relCoeff;
    state.currentGain = gainCoeff * state.currentGain + (1.0f - gainCoeff) * targetGain;

    return sample * state.currentGain;
}

float DSPProcessor::processLimiter(int channel, float sample) {
    auto& state = m_limiterStates[channel];
    size_t size = state.delayBuffer.size();

    // Store in circular delay buffer
    state.delayBuffer[state.writeIdx] = sample;

    // The limiter lookahead delay in samples
    size_t delay = m_limiterLookaheadSamples;
    size_t readIdx = (state.writeIdx + size - delay) % size;

    // Scan lookahead window to find peak amplitude
    float peak = 0.0f;
    for (size_t i = 0; i < delay; ++i) {
        size_t idx = (state.writeIdx + size - i) % size;
        float val = std::abs(state.delayBuffer[idx]);
        if (val > peak) {
            peak = val;
        }
    }

    // Limit threshold
    float limitThresholdLinear = powf(10.0f, m_settings.limiter_threshold_db / 20.0f);
    float targetGain = 1.0f;

    if (peak > limitThresholdLinear) {
        targetGain = limitThresholdLinear / peak;
    }

    // Release envelope follower for limiter gain (very fast attack, controlled release)
    float relCoeff = static_cast<float>(exp(-1.0 / (m_sampleRate * (m_settings.limiter_release_ms / 1000.0))));
    
    if (targetGain < state.currentGain) {
        // Fast attack (instantaneous clamping)
        state.currentGain = targetGain;
    } else {
        // Release
        state.currentGain = relCoeff * state.currentGain + (1.0f - relCoeff) * targetGain;
    }

    // Fetch delayed sample and apply gain
    float outSample = state.delayBuffer[readIdx] * state.currentGain;

    // Increment write index
    state.writeIdx = (state.writeIdx + 1) % size;

    return outSample;
}

void DSPProcessor::process(const float* input, float* output, size_t frameCount) {
    // Flush-to-Zero and Denormals-are-Zero modes set on CPU
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);

    for (size_t frame = 0; frame < frameCount; ++frame) {
        for (int ch = 0; ch < m_channels; ++ch) {
            size_t idx = frame * m_channels + ch;
            float sample = input[idx];

            // 1. De-clicker
            if (m_settings.declick_enabled) {
                sample = processDeclick(ch, sample);
            }

            // 2. Hum Notch
            if (m_settings.hum_reduction_enabled) {
                sample = processHumNotch(ch, sample);
            }

            // 3. Wiener Noise Gate (spectral OLA)
            if (m_settings.wiener_denoise_enabled && m_fftCfg && m_ifftCfg) {
                // Write current sample to circular input buffer
                size_t inputWriteIdx = m_fftWriteIdx % FFT_SIZE;
                m_fftInputBuffers[ch][inputWriteIdx] = sample;

                // Read reconstructed sample from accumulator
                size_t accReadIdx = m_fftWriteIdx % (FFT_SIZE * 2);
                float outSample = m_fftOutputAccumulators[ch][accReadIdx];
                m_fftOutputAccumulators[ch][accReadIdx] = 0.0f; // Clear for next cycle

                // Scale output by COLA sum (1.5 for 75% overlap Hann window)
                sample = outSample / 1.5f;
            }

            // 4. De-esser
            if (m_settings.deesser_enabled) {
                sample = processDeesser(ch, sample);
            }

            // 5. Noise Gate
            if (m_settings.gate_enabled) {
                sample = processNoiseGate(ch, sample);
            }

            // 6. Compressor
            if (m_settings.compressor_enabled) {
                sample = processCompressor(ch, sample);
            }

            // 7. Loudness Normalization (applied as a static makeup gain here)
            if (m_settings.loudness_normalization_enabled) {
                sample *= m_loudnessGain;
            }

            // 8. Look-ahead Limiter
            if (m_settings.limiter_enabled) {
                sample = processLimiter(ch, sample);
            }

            // Clean, NaN/Denormal/Infinity check
            output[idx] = safeSampleCheck(sample);
        }

        // Run spectral FFT processing at hop boundaries
        if (m_settings.wiener_denoise_enabled && m_fftCfg && m_ifftCfg) {
            m_fftWriteIdx++;
            if (m_fftWriteIdx % HOP_SIZE == 0) {
                for (int ch = 0; ch < m_channels; ++ch) {
                    float realFrame[FFT_SIZE];
                    size_t startReadIdx = m_fftWriteIdx % FFT_SIZE;
                    for (size_t i = 0; i < FFT_SIZE; ++i) {
                        realFrame[i] = m_fftInputBuffers[ch][(startReadIdx + i) % FFT_SIZE];
                    }

                    // Run FFT -> Wiener -> IFFT
                    processWienerSpectral(ch, realFrame);

                    // Add windowed results back to accumulator
                    size_t accWriteStartIdx = m_fftWriteIdx % (FFT_SIZE * 2);
                    for (size_t i = 0; i < FFT_SIZE; ++i) {
                        m_fftOutputAccumulators[ch][(accWriteStartIdx + i) % (FFT_SIZE * 2)] += realFrame[i];
                    }
                }
            }
        } else {
            // Keep write pointer in sync or reset/clear accumulators on toggle off
            if (m_fftWriteIdx > 0) {
                for (auto& acc : m_fftOutputAccumulators) {
                    std::fill(acc.begin(), acc.end(), 0.0f);
                }
                m_fftWriteIdx = 0;
            }
        }
    }
}

size_t DSPProcessor::processOffline(std::vector<std::vector<float>>& channelData, std::function<void(float)> progressCallback, std::atomic<bool>* cancelRequested) {
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);

    if (channelData.empty() || channelData[0].empty()) {
        return 0;
    }

    size_t length = channelData[0].size();
    reset();

    // 1. Calibration of Hum and Noise
    calibrateNoiseAndHum(channelData);

    // Progress updates helper
    auto updateProgress = [&](float p) {
        if (progressCallback) {
            progressCallback(p);
        }
    };

    // Stage 1 & 2: Time-domain causal preprocessing (De-clicker & Hum Notch Filter)
    updateProgress(0.05f);
    for (size_t i = 0; i < length; ++i) {
        if (cancelRequested && cancelRequested->load()) return 0;
        for (int ch = 0; ch < m_channels; ++ch) {
            float sample = channelData[ch][i];
            if (m_settings.declick_enabled) {
                sample = processDeclick(ch, sample);
            }
            if (m_settings.hum_reduction_enabled) {
                sample = processHumNotch(ch, sample);
            }
            channelData[ch][i] = sample;
        }
        if (i % 32768 == 0) {
            updateProgress(0.05f + 0.15f * (static_cast<float>(i) / length));
        }
    }

    // Stage 3: Spectral Wiener Denoising (STFT Overlap-Add)
    updateProgress(0.20f);
    if (m_settings.wiener_denoise_enabled && m_fftCfg && m_ifftCfg) {
        for (int ch = 0; ch < m_channels; ++ch) {
            std::vector<float> outVec(length, 0.0f);
            
            // Hop along the file
            if (length >= FFT_SIZE) {
                size_t numHops = (length - FFT_SIZE) / HOP_SIZE + 1;
                for (size_t hop = 0; hop < numHops; ++hop) {
                    if (cancelRequested && cancelRequested->load()) return 0;
                    size_t startIdx = hop * HOP_SIZE;
                    
                    // Copy FFT_SIZE samples
                    float realFrame[FFT_SIZE];
                    for (size_t i = 0; i < FFT_SIZE; ++i) {
                        realFrame[i] = channelData[ch][startIdx + i];
                    }
                    
                    // Process spectrally
                    processWienerSpectral(ch, realFrame);
                    
                    // Accumulate windowed overlap-add (Hann window is applied inside processWienerSpectral)
                    for (size_t i = 0; i < FFT_SIZE; ++i) {
                        outVec[startIdx + i] += realFrame[i];
                    }
                }
                
                // Normalize by 1.5f for COLA Hann window reconstruction at 75% overlap
                // And copy back to channelData
                for (size_t i = 0; i < length; ++i) {
                    float normSample = outVec[i] / 1.5f;
                    
                    // Correct boundary gains where window sum is less than 1.5
                    if (i < FFT_SIZE) {
                        float progressRamp = static_cast<float>(i) / FFT_SIZE;
                        float expectedSum = 1.5f * std::max(0.1f, progressRamp);
                        normSample = outVec[i] / expectedSum;
                    }
                    if (i > length - FFT_SIZE) {
                        float progressRamp = static_cast<float>(length - i) / FFT_SIZE;
                        float expectedSum = 1.5f * std::max(0.1f, progressRamp);
                        normSample = outVec[i] / expectedSum;
                    }
                    
                    channelData[ch][i] = safeSampleCheck(normSample);
                }
            }
            updateProgress(0.20f + 0.30f * (static_cast<float>(ch + 1) / m_channels));
        }
    }

    // Stage 4: Time-domain postprocessing (De-esser, Noise Gate, Compressor)
    updateProgress(0.50f);
    for (size_t i = 0; i < length; ++i) {
        if (cancelRequested && cancelRequested->load()) return 0;
        for (int ch = 0; ch < m_channels; ++ch) {
            float sample = channelData[ch][i];
            if (m_settings.deesser_enabled) {
                sample = processDeesser(ch, sample);
            }
            if (m_settings.gate_enabled) {
                sample = processNoiseGate(ch, sample);
            }
            if (m_settings.compressor_enabled) {
                sample = processCompressor(ch, sample);
            }
            channelData[ch][i] = sample;
        }
        if (i % 32768 == 0) {
            updateProgress(0.50f + 0.20f * (static_cast<float>(i) / length));
        }
    }

    // Stage 5: Loudness Normalization
    updateProgress(0.70f);
    if (m_settings.loudness_normalization_enabled) {
        float currentLufs = measureLufsLoudness(channelData);
        float targetLUFS = m_settings.target_lufs;
        
        // Calculate makeup gain
        float dbDiff = targetLUFS - currentLufs;
        // Limit maximum boost to +15dB to avoid extreme noise amplification
        if (dbDiff > 15.0f) {
            dbDiff = 15.0f;
        }
        
        m_loudnessGain = powf(10.0f, dbDiff / 20.0f);
        
        for (size_t i = 0; i < length; ++i) {
            if (cancelRequested && cancelRequested->load()) return 0;
            for (int ch = 0; ch < m_channels; ++ch) {
                channelData[ch][i] *= m_loudnessGain;
            }
        }
        std::cout << "[DSP] Loudness normalization: Measured: " << currentLufs << " LUFS, Target: " << targetLUFS 
                  << " LUFS, Applied gain: " << dbDiff << " dB" << std::endl;
    }
    updateProgress(0.80f);

    // Stage 6: Look-ahead Limiter & Peak Clamping
    for (size_t i = 0; i < length; ++i) {
        if (cancelRequested && cancelRequested->load()) return 0;
        for (int ch = 0; ch < m_channels; ++ch) {
            float sample = channelData[ch][i];
            if (m_settings.limiter_enabled) {
                sample = processLimiter(ch, sample);
            }
            channelData[ch][i] = safeSampleCheck(sample);
        }
        if (i % 32768 == 0) {
            updateProgress(0.80f + 0.20f * (static_cast<float>(i) / length));
        }
    }

    updateProgress(1.00f);
    return m_warningCount.load();
}

void DSPProcessor::calibrateNoiseAndHum(const std::vector<std::vector<float>>& channelData) {
    if (!m_settings.hum_reduction_enabled || !m_settings.auto_detect_hum) {
        // Just use settings as-is
        m_useNotchSeries50 = m_settings.detected_hum_frequency == 50;
        m_useNotchSeries60 = m_settings.detected_hum_frequency == 60;
        return;
    }

    // Run Goertzel detectors over the calibration window (up to 1.5 seconds)
    size_t samplesToAnalyze = static_cast<size_t>(m_sampleRate * 1.5);
    size_t fileLength = channelData[0].size();
    if (samplesToAnalyze > fileLength) {
        samplesToAnalyze = fileLength;
    }

    if (samplesToAnalyze < 512) {
        m_useNotchSeries50 = false;
        m_useNotchSeries60 = false;
        return;
    }

    // Frequencies of interest
    std::vector<float> freqs = { 50.0f, 60.0f, 100.0f, 120.0f, 150.0f, 180.0f, 200.0f, 240.0f };
    std::vector<float> energies(freqs.size(), 0.0f);

    auto runGoertzel = [this](const std::vector<float>& data, float targetFreq) {
        size_t N = data.size();
        size_t blockSize = 16384;
        if (N < blockSize) blockSize = N;
        size_t numBlocks = N / blockSize;
        if (numBlocks == 0) numBlocks = 1;

        double totalEnergy = 0.0;
        double w = 2.0 * 3.141592653589793 * targetFreq / m_sampleRate;
        double cosine = cos(w);
        double coeff = 2.0 * cosine;

        for (size_t b = 0; b < numBlocks; ++b) {
            size_t startIdx = b * blockSize;
            double q0 = 0.0, q1 = 0.0, q2 = 0.0;
            for (size_t i = 0; i < blockSize; ++i) {
                float hann = 0.5f * (1.0f - cosf(2.0f * 3.14159265f * i / (blockSize - 1)));
                float sample = data[startIdx + i] * hann;
                q0 = coeff * q1 - q2 + sample;
                q2 = q1;
                q1 = q0;
            }
            double magnitudeSq = q1 * q1 + q2 * q2 - coeff * q1 * q2;
            totalEnergy += magnitudeSq / (blockSize * blockSize);
        }
        return static_cast<float>(totalEnergy / numBlocks);
    };

    // Aggregate Goertzel energy across all channels
    for (int ch = 0; ch < m_channels; ++ch) {
        std::vector<float> slice(channelData[ch].begin(), channelData[ch].begin() + samplesToAnalyze);
        for (size_t f = 0; f < freqs.size(); ++f) {
            energies[f] += runGoertzel(slice, freqs[f]);
        }
    }

    // Average energy
    for (size_t f = 0; f < freqs.size(); ++f) {
        energies[f] /= m_channels;
    }

    // Let's check background floor (average energy outside the hum bins)
    // Run Goertzel at adjacent off-harmonic bins to measure noise floor
    std::vector<float> floorFreqs = { 45.0f, 55.0f, 65.0f, 110.0f, 130.0f, 170.0f };
    float noiseFloor = 0.0f;
    for (int ch = 0; ch < m_channels; ++ch) {
        std::vector<float> slice(channelData[ch].begin(), channelData[ch].begin() + samplesToAnalyze);
        for (float ff : floorFreqs) {
            noiseFloor += runGoertzel(slice, ff);
        }
    }
    noiseFloor /= (m_channels * floorFreqs.size());
    if (noiseFloor < 1e-12f) {
        noiseFloor = 1e-12f;
    }

    // Threshold = 6dB above noise floor (i.e. 4x energy)
    float ratio50 = energies[0] / noiseFloor;
    float ratio60 = energies[1] / noiseFloor;

    m_useNotchSeries50 = false;
    m_useNotchSeries60 = false;

    if (ratio50 > 4.0f && ratio50 > ratio60) {
        m_useNotchSeries50 = true;
        m_settings.detected_hum_frequency = 50;
    } else if (ratio60 > 4.0f && ratio60 > ratio50) {
        m_useNotchSeries60 = true;
        m_settings.detected_hum_frequency = 60;
    } else {
        m_settings.detected_hum_frequency = 0;
    }

    // Print hum detection result to console
    std::cout << "[DSP] Hum calibration complete. Noise floor: " << noiseFloor 
              << ", 50Hz Ratio: " << ratio50 
              << ", 60Hz Ratio: " << ratio60 
              << ", Active hum series: " << m_settings.detected_hum_frequency << "Hz" << std::endl;
}

void DSPProcessor::calculateLufsCoefficients() {
    // Stage 1 (High Shelving Filter):
    // fc = 1500Hz, Q = 1.0, Gain = +4.0dB
    float f0_1 = 1500.0f;
    float Q_1 = 1.0f;
    float gain_db_1 = 4.0f;

    double omega1 = 2.0 * 3.141592653589793 * f0_1 / m_sampleRate;
    double A1 = pow(10.0, gain_db_1 / 40.0);
    double beta1 = sqrt(A1) / Q_1;
    double cosw1 = cos(omega1);
    double sinw1 = sin(omega1);

    double b0_1 = A1 * ((A1 + 1.0) + (A1 - 1.0) * cosw1 + beta1 * sinw1);
    double b1_1 = -2.0 * A1 * ((A1 - 1.0) + (A1 + 1.0) * cosw1);
    double b2_1 = A1 * ((A1 + 1.0) + (A1 - 1.0) * cosw1 - beta1 * sinw1);
    double a0_1 = (A1 + 1.0) - (A1 - 1.0) * cosw1 + beta1 * sinw1;
    double a1_1 = 2.0 * ((A1 - 1.0) - (A1 + 1.0) * cosw1);
    double a2_1 = (A1 + 1.0) - (A1 - 1.0) * cosw1 - beta1 * sinw1;

    m_lufsStage1Coeffs.b0 = static_cast<float>(b0_1 / a0_1);
    m_lufsStage1Coeffs.b1 = static_cast<float>(b1_1 / a0_1);
    m_lufsStage1Coeffs.b2 = static_cast<float>(b2_1 / a0_1);
    m_lufsStage1Coeffs.a1 = static_cast<float>(a1_1 / a0_1);
    m_lufsStage1Coeffs.a2 = static_cast<float>(a2_1 / a0_1);

    // Stage 2 (High Pass Filter):
    // fc = 38Hz, Q = 0.5
    float f0_2 = 38.0f;
    float Q_2 = 0.5f;

    double omega2 = 2.0 * 3.141592653589793 * f0_2 / m_sampleRate;
    double alpha2 = sin(omega2) / (2.0 * Q_2);
    double cosw2 = cos(omega2);

    double b0_2 = (1.0 + cosw2) / 2.0;
    double b1_2 = -(1.0 + cosw2);
    double b2_2 = (1.0 + cosw2) / 2.0;
    double a0_2 = 1.0 + alpha2;
    double a1_2 = -2.0 * cosw2;
    double a2_2 = 1.0 - alpha2;

    m_lufsStage2Coeffs.b0 = static_cast<float>(b0_2 / a0_2);
    m_lufsStage2Coeffs.b1 = static_cast<float>(b1_2 / a0_2);
    m_lufsStage2Coeffs.b2 = static_cast<float>(b2_2 / a0_2);
    m_lufsStage2Coeffs.a1 = static_cast<float>(a1_2 / a0_2);
    m_lufsStage2Coeffs.a2 = static_cast<float>(a2_2 / a0_2);
}

void DSPProcessor::processWienerSpectral(int channel, float* realFrameTimeDomain) {
    // 1. Apply Hann window at analysis
    float winFrame[FFT_SIZE];
    for (size_t i = 0; i < FFT_SIZE; ++i) {
        float hann = 0.5f * (1.0f - cosf(2.0f * 3.14159265f * i / (FFT_SIZE - 1)));
        winFrame[i] = realFrameTimeDomain[i] * hann;
    }

    // 2. Run Forward Real FFT
    kiss_fft_cpx freqOut[BIN_COUNT];
    kiss_fftr(m_fftCfg, winFrame, freqOut);

    // 3. Process spectrum in frequency domain
    auto& wiener = m_wienerStates[channel];
    auto& vad = m_vadStates[channel];

    // Compute magnitudes and power
    float mag[BIN_COUNT];
    float P_y[BIN_COUNT];
    float sumMag = 0.0f;
    for (size_t i = 0; i < BIN_COUNT; ++i) {
        mag[i] = sqrtf(freqOut[i].r * freqOut[i].r + freqOut[i].i * freqOut[i].i);
        P_y[i] = mag[i] * mag[i];
        sumMag += mag[i];
    }

    // Voice Activity Detection (VAD)
    // Compute Spectral Flux
    float flux = 0.0f;
    for (size_t i = 0; i < BIN_COUNT; ++i) {
        float diff = mag[i] - vad.prev_magnitude[i];
        if (diff > 0.0f) {
            flux += diff * diff;
        }
    }

    // Compute Spectral Entropy
    float entropy = 0.0f;
    if (sumMag > 1e-6f) {
        for (size_t i = 0; i < BIN_COUNT; ++i) {
            float p = mag[i] / sumMag;
            entropy -= p * safeLog10(p);
        }
    }

    // Save magnitude for next frame's flux
    for (size_t i = 0; i < BIN_COUNT; ++i) {
        vad.prev_magnitude[i] = mag[i];
    }

    // Update VAD adaptive statistics
    vad.fluxMean = 0.95f * vad.fluxMean + 0.05f * flux;
    vad.fluxVar = 0.95f * vad.fluxVar + 0.05f * (flux - vad.fluxMean) * (flux - vad.fluxMean);

    // Decision rule: Is this frame silence/noise?
    float fluxThreshold = vad.fluxMean + 0.5f * sqrtf(std::max(0.0f, vad.fluxVar));
    bool isSpeech = (flux > fluxThreshold) && (entropy < 3.8f);

    // If noise only, update noise variance profile recursively
    if (!isSpeech) {
        for (size_t i = 0; i < BIN_COUNT; ++i) {
            wiener.noise_variance[i] = 0.95f * wiener.noise_variance[i] + 0.05f * P_y[i];
        }
    }

    // Wiener Gain Calculation (Decision-Directed Prior SNR)
    const float alpha = 0.98f;
    float minFloor = 1.0f - m_settings.wiener_reduction_amount;

    for (size_t i = 0; i < BIN_COUNT; ++i) {
        float noiseVar = std::max(wiener.noise_variance[i], 1e-9f);
        float posteriorSNR = P_y[i] / noiseVar;

        // Prior SNR: DD method uses last frame's enhanced power
        float prevEnhancedPower = wiener.prev_enhanced_power[i];
        float priorSNR = alpha * (prevEnhancedPower / noiseVar) + (1.0f - alpha) * std::max(0.0f, posteriorSNR - 1.0f);

        // Wiener Filter Gain
        float gain = priorSNR / (priorSNR + 1.0f);

        // Clamp to spectral floor to prevent musical noise
        gain = std::max(gain, minFloor);

        // Apply gain to frequency bins
        freqOut[i].r *= gain;
        freqOut[i].i *= gain;

        // Update state with current enhanced power
        float enhancedMag = gain * mag[i];
        wiener.prev_enhanced_power[i] = enhancedMag * enhancedMag;
    }

    // 4. Run Inverse Real FFT
    kiss_fftri(m_ifftCfg, freqOut, realFrameTimeDomain);

    // 5. Apply Hann window at synthesis & scale output (KissFFT IFFT scales by FFT_SIZE)
    float scale = 1.0f / static_cast<float>(FFT_SIZE);
    for (size_t i = 0; i < FFT_SIZE; ++i) {
        float hann = 0.5f * (1.0f - cosf(2.0f * 3.14159265f * i / (FFT_SIZE - 1)));
        realFrameTimeDomain[i] *= hann * scale;
    }
}

float DSPProcessor::measureLufsLoudness(const std::vector<std::vector<float>>& channelData) {
    if (channelData.empty() || channelData[0].empty()) {
        return -70.0f;
    }

    size_t length = channelData[0].size();

    // 1. Create a copy of channels and run K-weighting filters
    std::vector<std::vector<float>> filtered(m_channels, std::vector<float>(length));
    
    for (int ch = 0; ch < m_channels; ++ch) {
        BiquadState s1, s2;
        for (size_t i = 0; i < length; ++i) {
            float s = channelData[ch][i];
            s = s1.process(s, m_lufsStage1Coeffs);
            s = s2.process(s, m_lufsStage2Coeffs);
            filtered[ch][i] = s;
        }
    }

    // 2. Compute energy in overlapping 400ms blocks
    size_t blockSize = static_cast<size_t>(m_sampleRate * 0.400);
    size_t hopSize = static_cast<size_t>(m_sampleRate * 0.100);

    if (length < blockSize) {
        return -70.0f;
    }

    size_t numBlocks = (length - blockSize) / hopSize + 1;
    std::vector<double> blockEnergies;
    blockEnergies.reserve(numBlocks);

    for (size_t b = 0; b < numBlocks; ++b) {
        size_t startIdx = b * hopSize;
        double sumEnergy = 0.0;
        
        for (int ch = 0; ch < m_channels; ++ch) {
            double chEnergy = 0.0;
            for (size_t i = 0; i < blockSize; ++i) {
                float sample = filtered[ch][startIdx + i];
                chEnergy += sample * sample;
            }
            chEnergy /= blockSize;
            sumEnergy += chEnergy;
        }
        
        blockEnergies.push_back(sumEnergy);
    }

    // 3. Absolute threshold gate (-70.0 LUFS)
    double absSumEnergy = 0.0;
    size_t absCount = 0;
    std::vector<double> absPassedEnergies;
    absPassedEnergies.reserve(numBlocks);

    for (double energy : blockEnergies) {
        double lufs = -0.691 + 10.0 * log10(std::max(energy, 1e-15));
        if (lufs > -70.0) {
            absSumEnergy += energy;
            absPassedEnergies.push_back(energy);
            absCount++;
        }
    }

    if (absCount == 0) {
        return -70.0f;
    }

    // Average energy of blocks passing absolute threshold
    double absAverageEnergy = absSumEnergy / absCount;
    double absAverageLoudness = -0.691 + 10.0 * log10(std::max(absAverageEnergy, 1e-15));

    // 4. Relative threshold gate (10dB below average loudness)
    double relativeThresholdLoudness = absAverageLoudness - 10.0;
    double relativeThresholdEnergy = pow(10.0, (relativeThresholdLoudness + 0.691) / 10.0);

    double finalSumEnergy = 0.0;
    size_t finalCount = 0;

    for (double energy : absPassedEnergies) {
        if (energy > relativeThresholdEnergy) {
            finalSumEnergy += energy;
            finalCount++;
        }
    }

    if (finalCount == 0) {
        return static_cast<float>(absAverageLoudness);
    }

    double finalAverageEnergy = finalSumEnergy / finalCount;
    double finalLoudness = -0.691 + 10.0 * log10(std::max(finalAverageEnergy, 1e-15));

    return static_cast<float>(finalLoudness);
}
