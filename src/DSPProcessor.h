#pragma once

#include <vector>
#include <string>
#include <memory>
#include <algorithm>
#include <cmath>
#include <atomic>
#include <functional>

// Hardware acceleration and float control
#include <immintrin.h>
#include <pmmintrin.h> // for SSE3 denormals control

// KissFFT Headers
#include "kiss_fft.h"
#include "kiss_fftr.h"

struct DSPSettings {
    // Hum notch filter settings
    bool hum_reduction_enabled = false;
    float hum_reduction_amount = 0.8f; // 0.0 to 1.0 (notch depth)
    bool auto_detect_hum = true;
    int detected_hum_frequency = 0;   // 0 (none), 50, or 60 Hz

    // De-clicker settings
    bool declick_enabled = false;
    float declick_sensitivity = 0.5f; // 0.0 to 1.0

    // Wiener noise reduction settings
    bool wiener_denoise_enabled = false;
    float wiener_reduction_amount = 0.8f; // 0.0 to 1.0

    // De-esser settings
    bool deesser_enabled = false;
    float deesser_frequency = 6000.0f; // 3000Hz to 9000Hz
    float deesser_threshold_db = -20.0f; // dB

    // Noise gate settings
    bool gate_enabled = false;
    float gate_threshold_db = -45.0f; // dB
    float gate_attack_ms = 2.0f;
    float gate_hold_ms = 50.0f;
    float gate_release_ms = 150.0f;

    // Compressor settings
    bool compressor_enabled = false;
    float compressor_threshold_db = -18.0f; // dB
    float compressor_ratio = 3.0f; // 1.0 to 10.0
    float compressor_knee_db = 4.0f; // dB
    float compressor_attack_ms = 10.0f;
    float compressor_release_ms = 100.0f;

    // Loudness normalization settings
    bool loudness_normalization_enabled = false;
    float target_lufs = -16.0f; // dB LUFS

    // Look-ahead limiter settings
    bool limiter_enabled = false;
    float limiter_threshold_db = -1.0f; // dB
    float limiter_release_ms = 50.0f;
    float limiter_lookahead_ms = 5.0f;
};

// Simple Biquad filter state and coefficients
struct BiquadCoeffs {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
    float a1 = 0.0f, a2 = 0.0f;
};

struct BiquadState {
    float x1 = 0.0f, x2 = 0.0f;
    float y1 = 0.0f, y2 = 0.0f;

    void reset() {
        x1 = x2 = y1 = y2 = 0.0f;
    }

    inline float process(float x, const BiquadCoeffs& coeffs) {
        float y = coeffs.b0 * x + coeffs.b1 * x1 + coeffs.b2 * x2 - coeffs.a1 * y1 - coeffs.a2 * y2;
        
        // Denormal protection
        if (std::abs(y) < 1e-15f) {
            y = 0.0f;
        }

        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        return y;
    }
};

class DSPProcessor {
public:
    DSPProcessor();
    ~DSPProcessor();

    // Initialize all buffers and state for a given sample rate and channel count
    void initialize(double sampleRate, int channels);

    // Reset runtime state buffers
    void reset();

    // Process a block of multi-channel interleaved float audio samples
    // input: pointer to input float buffer
    // output: pointer to output float buffer
    // frameCount: total number of audio frames
    void process(const float* input, float* output, size_t frameCount);

    // Offline process a full vector of audio samples (runs M2 Wiener & VAD & LUFS)
    // channelData: vector of channels, each containing float samples
    // Returns warning count of NaNs caught
    size_t processOffline(std::vector<std::vector<float>>& channelData, std::function<void(float)> progressCallback = nullptr, std::atomic<bool>* cancelRequested = nullptr);

    // Apply settings
    void updateSettings(const DSPSettings& settings);
    DSPSettings getSettings() const;

    // Get current warnings count
    size_t getWarningCount() const { return m_warningCount.load(); }
    void resetWarningCount() { m_warningCount.store(0); }

    // Calibration helper for hum detection & Wiener noise estimation
    void calibrateNoiseAndHum(const std::vector<std::vector<float>>& channelData);

private:
    double m_sampleRate = 48000.0;
    int m_channels = 2;
    DSPSettings m_settings;
    std::atomic<size_t> m_warningCount{0};

    // --- DSP States per channel ---
    
    // 1. De-clicker State
    struct DeclickState {
        std::vector<float> history; // Ring buffer of recent samples
        size_t writeIdx = 0;
        void init(size_t size) {
            history.assign(size, 0.0f);
            writeIdx = 0;
        }
    };
    std::vector<DeclickState> m_declickStates;

    // 2. Hum Notch Filter State
    // We support notches at 50/60Hz and their harmonics up to 5th harmonic (e.g. 5 notches per frequency series)
    // 50Hz series: 50, 100, 150, 200, 250
    // 60Hz series: 60, 120, 180, 240, 300
    std::vector<std::vector<BiquadState>> m_humNotchStates; // [channel][notch_idx]
    std::vector<BiquadCoeffs> m_humNotchCoeffs50;
    std::vector<BiquadCoeffs> m_humNotchCoeffs60;
    bool m_useNotchSeries50 = false;
    bool m_useNotchSeries60 = false;

    // 3. Wiener Noise Gate / Spectral state (Milestone 2)
    static constexpr size_t FFT_SIZE = 2048;
    static constexpr size_t HOP_SIZE = 512;
    static constexpr size_t BIN_COUNT = FFT_SIZE / 2 + 1;

    kiss_fftr_cfg m_fftCfg = nullptr;
    kiss_fftr_cfg m_ifftCfg = nullptr;

    std::vector<std::vector<float>> m_fftInputBuffers;       // [channel][FFT_SIZE]
    std::vector<std::vector<float>> m_fftOutputAccumulators;  // [channel][FFT_SIZE * 2]
    size_t m_fftWriteIdx = 0;

    struct WienerState {
        std::vector<float> prev_enhanced_power; // size BIN_COUNT
        std::vector<float> noise_variance;      // size BIN_COUNT
    };
    std::vector<WienerState> m_wienerStates;

    // Voice Activity Detection state
    struct VadState {
        std::vector<float> prev_magnitude; // size BIN_COUNT
        float fluxMean = 0.05f;
        float fluxVar = 0.02f;
    };
    std::vector<VadState> m_vadStates;

    // 4. De-esser State
    struct DeesserState {
        BiquadState bpFilter;
        float rmsEnvelope = 0.0f;
        void reset() {
            bpFilter.reset();
            rmsEnvelope = 0.0f;
        }
    };
    std::vector<DeesserState> m_deesserStates;
    BiquadCoeffs m_deesserBpCoeffs;

    // 5. Noise Gate State
    struct GateState {
        float envelope = 0.0f;
        float currentGain = 1.0f;
        float holdTimerSamples = 0.0f;
        void reset() {
            envelope = 0.0f;
            currentGain = 1.0f;
            holdTimerSamples = 0.0f;
        }
    };
    std::vector<GateState> m_gateStates;

    // 6. Compressor State
    struct CompressorState {
        float envelope = 0.0f;
        float currentGain = 1.0f;
        void reset() {
            envelope = 0.0f;
            currentGain = 1.0f;
        }
    };
    std::vector<CompressorState> m_compressorStates;

    // 7. Loudness Normalization Stage
    float m_loudnessGain = 1.0f;
    std::vector<BiquadState> m_lufsStage1States; // [channel]
    std::vector<BiquadState> m_lufsStage2States; // [channel]
    BiquadCoeffs m_lufsStage1Coeffs;
    BiquadCoeffs m_lufsStage2Coeffs;

    // 8. Look-ahead Limiter State
    struct LimiterState {
        std::vector<float> delayBuffer;
        size_t writeIdx = 0;
        float currentGain = 1.0f;
        void init(size_t size) {
            delayBuffer.assign(size, 0.0f);
            writeIdx = 0;
            currentGain = 1.0f;
        }
    };
    std::vector<LimiterState> m_limiterStates;
    size_t m_limiterLookaheadSamples = 0;

    // Helper functions for coefficients calculation
    void calculateHumCoefficients();
    void calculateDeesserCoefficients();
    void calculateLufsCoefficients();
    
    // Spectral-domain processing helpers (Wiener filter)
    void processWienerSpectral(int channel, float* realFrameTimeDomain);
    float measureLufsLoudness(const std::vector<std::vector<float>>& channelData);
    
    // Core time-domain single-sample processors
    float processDeclick(int channel, float sample);
    float processHumNotch(int channel, float sample);
    float processDeesser(int channel, float sample);
    float processNoiseGate(int channel, float sample);
    float processCompressor(int channel, float sample);
    float processLimiter(int channel, float sample);

    // Safe mathematical function wraps
    inline float safeLog10(float val) {
        return log10f(std::max(val, 1e-9f));
    }

    inline float safeSampleCheck(float sample) {
        if (!std::isfinite(sample)) {
            sample = 0.0f;
            m_warningCount++;
        }
        return sample;
    }
};
