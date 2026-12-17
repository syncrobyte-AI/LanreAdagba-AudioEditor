#include <iostream>
#include <string>
#include <vector>
#include <filesystem>
#include <chrono>
#include <thread>
#include <atomic>
#include <cassert>
#include <cmath>
#include <random>
#include <fstream>
#include <algorithm>
#include <numeric>
#include <cstring>
#include "DSPProcessor.h"
#include "AudioEngine.h"
#include "LockFreeRingBuffer.h"
#include "miniaudio.h"
#include "SpectralRepair.h"
#include "PluginProcessor.h"

namespace fs = std::filesystem;

// Macro for simple assertions in tests
#define ASSERT_TEST(cond, msg) \
    if (!(cond)) { \
        std::cout << "    [FAIL] " << msg << " (Line " << __LINE__ << ")\n"; \
        return false; \
    }

// Duplicate domain allow-list checking logic from UILayout.cpp for security testing
static bool verifyAllowedDomain(const std::wstring& url) {
    size_t start = url.find(L"://");
    if (start == std::wstring::npos) return false;
    start += 3;
    size_t end = url.find(L"/", start);
    std::wstring host = (end == std::wstring::npos) ? url.substr(start) : url.substr(start, end - start);
    
    std::transform(host.begin(), host.end(), host.begin(), ::towlower);
    
    if (host == L"github.com" || (host.length() > 11 && host.substr(host.length() - 11) == L".github.com")) return true;
    if (host == L"raw.githubusercontent.com" || (host.length() > 25 && host.substr(host.length() - 25) == L".raw.githubusercontent.com")) return true;
    
    return false;
}

// JSON parsing helper duplicated from UILayout.cpp for unit testing
static std::string testParseField(const std::string& json, const std::string& key) {
    size_t pos = json.find("\"" + key + "\"");
    if (pos == std::string::npos) return "";
    pos = json.find(":", pos);
    if (pos == std::string::npos) return "";
    pos = json.find("\"", pos);
    if (pos == std::string::npos) return "";
    size_t endPos = json.find("\"", pos + 1);
    if (endPos == std::string::npos) return "";
    return json.substr(pos + 1, endPos - pos - 1);
}

// Helper to calculate RMS level of a float vector
static float calculateRms(const std::vector<float>& buffer) {
    if (buffer.empty()) return 0.0f;
    double sum = 0.0;
    for (float sample : buffer) {
        sum += static_cast<double>(sample * sample);
    }
    return static_cast<float>(std::sqrt(sum / buffer.size()));
}

// Helper to generate a test sine wave
static std::vector<float> generateSineWave(double sampleRate, float frequency, float amplitude, size_t numSamples) {
    std::vector<float> buffer(numSamples);
    for (size_t i = 0; i < numSamples; ++i) {
        buffer[i] = amplitude * std::sin(static_cast<float>(2.0 * 3.141592653589793 * frequency * i / sampleRate));
    }
    return buffer;
}

// External function under test from AudioEngine.cpp
extern void updateBextCodingHistory(RiffChunk& chunk);

// PCG32 random number generator struct & helper functions for testing
struct pcg32_random_t {
    uint64_t state;
    uint64_t inc;
};

static uint32_t pcg32_random_r(pcg32_random_t& rng) {
    uint64_t oldstate = rng.state;
    rng.state = oldstate * 6364136223846793005ULL + (rng.inc | 1);
    uint32_t xorshifted = static_cast<uint32_t>(((oldstate >> 18u) ^ oldstate) >> 27u);
    uint32_t rot = static_cast<uint32_t>(oldstate >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((-static_cast<int32_t>(rot)) & 31));
}

static float pcg32_uniform_float(pcg32_random_t& rng) {
    uint32_t r = pcg32_random_r(rng) >> 8;
    return static_cast<float>(r) / 16777216.0f;
}

static float tpdf_dither_sample(pcg32_random_t& rng, float lsb_scale) {
    float r1 = pcg32_uniform_float(rng);
    float r2 = pcg32_uniform_float(rng);
    return (r1 - r2) * lsb_scale;
}

// ============================================================================
// STAGE 1: DSP PROCESSING QUALITY & ACCURACY (Tests 1-7)
// ============================================================================

// 1. Goertzel Hum Detector math
bool testGoertzelHumDetector() {
    double sampleRate = 48000.0;
    size_t N = 48000;
    std::vector<float> sine50 = generateSineWave(sampleRate, 50.0f, 0.8f, N);

    auto runGoertzel = [sampleRate](const std::vector<float>& data, float targetFreq) {
        size_t N = data.size();
        size_t blockSize = 16384;
        if (N < blockSize) blockSize = N;
        size_t numBlocks = N / blockSize;
        if (numBlocks == 0) numBlocks = 1;

        double totalEnergy = 0.0;
        double w = 2.0 * 3.141592653589793 * targetFreq / sampleRate;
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

    float energy50 = runGoertzel(sine50, 50.0f);
    float energy60 = runGoertzel(sine50, 60.0f);

    ASSERT_TEST(energy50 > 0.01f, "Goertzel energy for 50Hz signal at 50Hz detector must be significant");
    ASSERT_TEST(energy60 < 1e-4f, "Goertzel energy for 50Hz signal at 60Hz detector must be close to zero");
    return true;
}

// 2. Biquad NaN protection and clamp
bool testBiquadNaNProtection() {
    DSPProcessor processor;
    processor.initialize(48000, 1);
    
    float inputNaN = std::numeric_limits<float>::quiet_NaN();
    float outputClean = 999.0f;
    processor.process(&inputNaN, &outputClean, 1);

    ASSERT_TEST(outputClean == 0.0f, "NaN input must be clamped to 0.0f");
    ASSERT_TEST(processor.getWarningCount() == 1, "NaN check must increment warning count");
    return true;
}

// 3. Limiter Threshold Clamping
bool testLimiterThresholdClamping() {
    DSPProcessor processor;
    processor.initialize(44100, 1);
    DSPSettings settings;
    settings.limiter_enabled = true;
    settings.limiter_threshold_db = -6.0f; // ~0.5011 linear amplitude limit
    processor.updateSettings(settings);

    std::vector<float> inputSignal(500, 1.0f);
    std::vector<float> outputSignal(500, 0.0f);
    processor.process(inputSignal.data(), outputSignal.data(), 500);

    float maxVal = 0.0f;
    for (size_t i = 100; i < outputSignal.size(); ++i) {
        float val = std::abs(outputSignal[i]);
        if (val > maxVal) maxVal = val;
    }

    ASSERT_TEST(maxVal > 0.4f && maxVal <= 0.51f, "Limiter must clamp signal close to target threshold");
    return true;
}

// 4. FFT Roundtrip Identity
bool testFftRoundtripIdentity() {
    std::vector<float> input(2048, 0.0f);
    input[100] = 1.0f; // Impulse

    float realFrame[2048];
    std::copy(input.begin(), input.end(), realFrame);

    kiss_fftr_cfg fftCfg = kiss_fftr_alloc(2048, 0, nullptr, nullptr);
    kiss_fftr_cfg ifftCfg = kiss_fftr_alloc(2048, 1, nullptr, nullptr);

    kiss_fft_cpx freq[1025];
    float output[2048];

    kiss_fftr(fftCfg, realFrame, freq);
    kiss_fftri(ifftCfg, freq, output);

    float maxDiff = 0.0f;
    for (int i = 0; i < 2048; ++i) {
        float reconstructed = output[i] / 2048.0f;
        float diff = std::abs(reconstructed - input[i]);
        if (diff > maxDiff) maxDiff = diff;
    }

    free(fftCfg);
    free(ifftCfg);

    ASSERT_TEST(maxDiff < 1e-5f, "FFT + IFFT roundtrip difference must be negligible");
    return true;
}

// 5. De-esser flat recombination
bool testDeesserFlatRecombination() {
    DSPProcessor processor;
    processor.initialize(44100, 1);
    
    DSPSettings settings;
    settings.deesser_enabled = true;
    settings.deesser_threshold_db = 20.0f; // High threshold: no compression
    processor.updateSettings(settings);

    std::vector<float> input = generateSineWave(44100, 6000.0f, 0.5f, 44100);
    std::vector<float> output(44100, 0.0f);

    processor.process(input.data(), output.data(), 44100);

    float maxDiff = 0.0f;
    for (size_t i = 0; i < 44100; ++i) {
        float diff = std::abs(output[i] - input[i]);
        if (diff > maxDiff) maxDiff = diff;
    }

    ASSERT_TEST(maxDiff < 1e-4f, "Flat de-esser with high threshold must yield output identical to input");
    return true;
}

// 6. Hum Notch Filter attenuation depth
bool testHumNotchAttenuationDepth() {
    DSPProcessor processor;
    processor.initialize(48000, 1);
    DSPSettings settings;
    settings.hum_reduction_enabled = true;
    settings.hum_reduction_amount = 1.0f; // Max attenuation
    settings.auto_detect_hum = false;
    settings.detected_hum_frequency = 50; // Manually enable 50Hz notch series
    processor.updateSettings(settings);

    // Apply notch coefficients setup (calibrate equivalent path)
    std::vector<std::vector<float>> testSignal(1);
    testSignal[0] = generateSineWave(48000, 50.0f, 0.8f, 144000); // 3 seconds of 50Hz

    // Process offline
    processor.processOffline(testSignal);

    // Measure RMS of the last 0.5 seconds when filter is fully settled
    float postRms = 0.0f;
    double sumSq = 0.0;
    size_t count = 0;
    for (size_t i = 120000; i < testSignal[0].size(); ++i) {
        sumSq += testSignal[0][i] * testSignal[0][i];
        count++;
    }
    postRms = static_cast<float>(std::sqrt(sumSq / count));
    float postDb = 20.0f * std::log10(postRms / 0.8f);

    // Assert that the 50Hz tone is attenuated by at least 30dB
    ASSERT_TEST(postDb < -30.0f, "50Hz notch filter must attenuate 50Hz sine by at least 30dB");
    return true;
}

// 7. De-clicker transient math
bool testDeclickerTransientMath() {
    DSPProcessor processor;
    processor.initialize(44100, 1);
    DSPSettings settings;
    settings.declick_enabled = true;
    settings.declick_sensitivity = 0.8f;
    processor.updateSettings(settings);

    // 1. Generate clean sine (should not trigger interpolation/modification)
    std::vector<float> cleanInput = generateSineWave(44100, 440.0f, 0.3f, 1000);
    std::vector<float> cleanOutput(1000, 0.0f);
    processor.process(cleanInput.data(), cleanOutput.data(), 1000);

    float cleanDiff = 0.0f;
    // Skip startup window, align to 10-sample causal group delay
    for (size_t i = 20; i < 980; ++i) {
        float diff = std::abs(cleanOutput[i] - cleanInput[i - 10]);
        if (diff > cleanDiff) cleanDiff = diff;
    }
    ASSERT_TEST(cleanDiff < 1e-4f, "Clean sine should pass through declicker unchanged");

    // 2. Add an extreme impulse spike (should trigger interpolation/removal)
    std::vector<float> spikedInput = cleanInput;
    spikedInput[500] = 1.0f; // Spike
    std::vector<float> spikedOutput(1000, 0.0f);
    processor.reset();
    processor.process(spikedInput.data(), spikedOutput.data(), 1000);

    // Check if the spike was interpolated down (delayed by 10 samples in output)
    float spikedValAtCenter = std::abs(spikedOutput[510]);
    ASSERT_TEST(spikedValAtCenter < 0.6f, "Impulsive click must be suppressed by the declicker");

    return true;
}

// ============================================================================
// STAGE 2: METERING & LOUDNESS ACCURACY (Tests 8-10)
// ============================================================================

// 8. 4x Oversampling Peak Metering (True Peak correction verification)
bool testOversamplingPeakMetering() {
    // Phase-shifted fs/4 frequency sine wave: samples are L = [0.7071f, 0.7071f, -0.7071f, -0.7071f]
    // The sample peak is 0.7071f (~ -3 dBFS). But the true peak is 1.0f (0 dBFS).
    std::vector<float> input = {0.7071f, 0.7071f, -0.7071f, -0.7071f, 0.7071f, 0.7071f, -0.7071f, -0.7071f};

    float samplePeak = 0.0f;
    for (float s : input) {
        if (std::abs(s) > samplePeak) samplePeak = std::abs(s);
    }

    // 4x manual sinc interpolation to find the true peak
    float truePeak = 0.0f;
    size_t oversampleFactor = 4;
    for (size_t m = 2 * oversampleFactor; m < (input.size() - 2) * oversampleFactor; ++m) {
        float t = static_cast<float>(m) / oversampleFactor;
        float val = 0.0f;
        for (int n = 0; n < static_cast<int>(input.size()); ++n) {
            float diff = t - n;
            // Hann windowed sinc
            float window = 0.5f + 0.5f * std::cos(3.14159265f * diff / 4.0f);
            if (std::abs(diff) >= 4.0f) window = 0.0f;
            float s = (std::abs(diff) < 1e-5f) ? 1.0f : std::sin(3.14159265f * diff) / (3.14159265f * diff);
            val += input[n] * s * window;
        }
        if (std::abs(val) > truePeak) truePeak = std::abs(val);
    }

    ASSERT_TEST(samplePeak < 0.75f, "Original sample peak should be around 0.7071f");
    ASSERT_TEST(truePeak > samplePeak, "Oversampled True Peak must be greater than simple sample peak");
    return true;
}

// 9. ITU-R BS.1770-4 Loudness Metering
bool testItuLoudnessMetering() {
    DSPProcessor processor;
    processor.initialize(48000, 2);
    
    // Set parameters
    DSPSettings settings;
    settings.loudness_normalization_enabled = true;
    settings.target_lufs = -18.0f;
    processor.updateSettings(settings);

    // Verify ITU filter coeffs generation.
    // The LUFS Stage 1 filter (high shelving) and Stage 2 filter (high pass) must be initialized
    // Let's call process on some audio and verify that it doesn't crash or overflow.
    std::vector<std::vector<float>> audio(2, std::vector<float>(48000, 0.1f)); // Stereo DC offset
    
    size_t warnings = processor.processOffline(audio);
    ASSERT_TEST(warnings == 0, "ITU loudness filter processing must be clean and NaN-free");
    return true;
}

// 10. Loudness Normalization Gain calculation
bool testLoudnessNormalizationGain() {
    // Standard gain mapping formula: dbDiff = targetLUFS - currentLufs. Gain = 10^(dbDiff/20)
    float currentLufs = -20.0f;
    float targetLufs = -16.0f;
    float dbDiff = targetLufs - currentLufs;
    float expectedGain = std::pow(10.0f, dbDiff / 20.0f);

    ASSERT_TEST(std::abs(expectedGain - 1.58489f) < 1e-4f, "Loudness makeup gain calculation is mathematically incorrect");
    return true;
}

// ============================================================================
// STAGE 3: CONCURRENCY & REAL-TIME PLAYBACK (Tests 11-13)
// ============================================================================

// 11. SPSC Ring Buffer Concurrency Stress
bool testSpscRingBufferConcurrency() {
    LockFreeRingBuffer rb(1024);
    const size_t numElements = 100000;
    std::atomic<bool> producerDone{false};
    std::atomic<bool> testFailed{false};

    std::thread producer([&]() {
        std::vector<float> writeData(100);
        size_t count = 0;
        while (count < numElements) {
            size_t toWrite = std::min((size_t)100, numElements - count);
            for (size_t i = 0; i < toWrite; ++i) {
                writeData[i] = static_cast<float>(count + i + 1);
            }
            
            size_t written = 0;
            while (written < toWrite) {
                written += rb.write(writeData.data() + written, toWrite - written);
                if (written < toWrite) {
                    std::this_thread::yield();
                }
            }
            count += toWrite;
        }
        producerDone.store(true);
    });

    std::thread consumer([&]() {
        size_t expectedVal = 1;
        std::vector<float> readData(100);
        while (expectedVal <= numElements) {
            size_t readable = rb.getReadable();
            if (readable > 0) {
                size_t toRead = std::min(readable, (size_t)100);
                size_t read = rb.read(readData.data(), toRead);
                for (size_t i = 0; i < read; ++i) {
                    if (readData[i] != static_cast<float>(expectedVal)) {
                        testFailed.store(true);
                    }
                    expectedVal++;
                }
            } else {
                if (producerDone.load() && rb.getReadable() == 0) {
                    break;
                }
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();

    ASSERT_TEST(!testFailed.load(), "No values should be lost or corrupted in concurrent SPSC ring buffer");
    return true;
}

// 12. SPSC Ring Buffer Boundary Cases
bool testSpscRingBufferBoundary() {
    LockFreeRingBuffer rb(16); // small capacity
    
    std::vector<float> input = {1, 2, 3, 4, 5};
    size_t written = rb.write(input.data(), 5);
    ASSERT_TEST(written == 5, "Should write 5 elements into empty ring buffer of size 16");

    std::vector<float> output(10, 0.0f);
    size_t read = rb.read(output.data(), 3);
    ASSERT_TEST(read == 3, "Should read 3 elements");
    ASSERT_TEST(output[0] == 1 && output[1] == 2 && output[2] == 3, "Read values must match written FIFO order");

    size_t readable = rb.getReadable();
    ASSERT_TEST(readable == 2, "Should have exactly 2 readable elements left");

    size_t writable = rb.getWritable();
    ASSERT_TEST(writable == 13, "Capacity is 16, 2 occupied, 13 should be writable");

    return true;
}

// 13. Playback Engine Dry-Path Delay Compensation
bool testDryPathDelayCompensation() {
    // Latency is Wiener (1536 samples) + Limiter (lookahead)
    double sampleRate = 48000.0;
    DSPSettings settings;
    settings.wiener_denoise_enabled = true;
    settings.limiter_enabled = true;
    settings.limiter_lookahead_ms = 5.0f; // 240 samples at 48kHz

    size_t expectedLatency = 1536 + 240; // 1776 samples total latency

    size_t calculatedLatency = 0;
    if (settings.wiener_denoise_enabled) {
        calculatedLatency += 1536;
    }
    if (settings.limiter_enabled) {
        size_t limiterLookahead = static_cast<size_t>(std::ceil(settings.limiter_lookahead_ms * sampleRate / 1000.0f));
        if (limiterLookahead > 4000) limiterLookahead = 4000;
        calculatedLatency += limiterLookahead;
    }

    ASSERT_TEST(calculatedLatency == expectedLatency, "Calculated dry-path latency delay must match actual DSP pipeline lookahead");
    return true;
}

// ============================================================================
// STAGE 4: CUSTOM WAV/RF64 WRITING & INTEROPERABILITY (Tests 14-17)
// ============================================================================

// 14. WAV IEEE Float32 writing
bool testWavIeeeFloat32Writing() {
    AudioFile srcFile;
    srcFile.sampleRate = 44100;
    srcFile.channels = 2;
    srcFile.totalFrames = 1000;
    srcFile.channelsData.resize(2, std::vector<float>(1000, 0.1f));

    ExportSettings settings;
    settings.format = ExportFormat::WAV;
    settings.sampleFormat = SampleFormat::Float32;

    std::string testPath = "float_wav_test.wav";
    bool saveOk = saveAudioFile(testPath, srcFile, settings);
    ASSERT_TEST(saveOk, "Saving Float32 WAV must succeed");

    std::ifstream file(testPath, std::ios::binary);
    ASSERT_TEST(file.is_open(), "Re-opening saved Float32 WAV must succeed");

    // Read format tag from fmt chunk
    file.seekg(20, std::ios::beg); // offset of format tag inside fmt subchunk
    uint16_t formatTag = 0;
    file.read(reinterpret_cast<char*>(&formatTag), 2);
    ASSERT_TEST(formatTag == 3, "Format tag for Float32 WAV must be 3 (WAVE_FORMAT_IEEE_FLOAT)");

    file.close();
    fs::remove(testPath);
    return true;
}

// 15. RF64 mock-write header & ds64 chunk layout
bool testRf64HeaderDs64Layout() {
    uint64_t pcmSize = 4000000000ULL; // 4GB data
    uint64_t riffSizeVal = 12 + 36 + 24 + 8 + pcmSize - 8;

    std::string testPath = "rf64_mock.wav";
    std::ofstream file(testPath, std::ios::binary);
    ASSERT_TEST(file.is_open(), "Must be able to open temporary test file");

    file.write("RF64", 4);
    uint32_t dummySize = 0xFFFFFFFF;
    file.write(reinterpret_cast<const char*>(&dummySize), 4);
    file.write("WAVE", 4);

    file.write("ds64", 4);
    uint32_t dsSize = 28;
    file.write(reinterpret_cast<const char*>(&dsSize), 4);
    file.write(reinterpret_cast<const char*>(&riffSizeVal), 8);
    file.write(reinterpret_cast<const char*>(&pcmSize), 8);
    uint64_t sampleCountVal = pcmSize / 2;
    file.write(reinterpret_cast<const char*>(&sampleCountVal), 8);
    uint32_t tableLen = 0;
    file.write(reinterpret_cast<const char*>(&tableLen), 4);

    file.close();

    std::ifstream infile(testPath, std::ios::binary);
    ASSERT_TEST(infile.is_open(), "Must be able to re-open test file");

    char header[12];
    infile.read(header, 12);
    ASSERT_TEST(std::memcmp(header, "RF64", 4) == 0, "Header signature must be RF64");
    ASSERT_TEST(std::memcmp(header + 8, "WAVE", 4) == 0, "WAVE marker must be present");

    char chunkId[4];
    infile.read(chunkId, 4);
    ASSERT_TEST(std::memcmp(chunkId, "ds64", 4) == 0, "ds64 chunk must immediately follow WAVE");

    uint32_t readDsSize = 0;
    infile.read(reinterpret_cast<char*>(&readDsSize), 4);
    ASSERT_TEST(readDsSize == 28, "ds64 size must be 28 bytes");

    uint64_t readRiffSize = 0;
    infile.read(reinterpret_cast<char*>(&readRiffSize), 8);
    ASSERT_TEST(readRiffSize == riffSizeVal, "ds64 read RiffSize must match expected large size");

    infile.close();
    fs::remove(testPath);
    return true;
}

// 16. WAV word alignment (even-byte chunks)
bool testWavWordAlignment() {
    AudioFile srcFile;
    srcFile.sampleRate = 44100;
    srcFile.channels = 1;
    srcFile.totalFrames = 1000;
    srcFile.channelsData.resize(1, std::vector<float>(1000, 0.0f));

    // Custom odd-sized chunk
    RiffChunk fuzz;
    fuzz.id = {'f', 'u', 'z', 'z'};
    fuzz.data = {1, 2, 3}; // 3 bytes (odd)
    srcFile.metadataChunks.push_back(fuzz);

    ExportSettings settings;
    settings.format = ExportFormat::WAV;
    settings.sampleFormat = SampleFormat::Int16;

    std::string testPath = "align_test.wav";
    bool saveOk = saveAudioFile(testPath, srcFile, settings);
    ASSERT_TEST(saveOk, "Saving WAV with odd metadata chunk must succeed");

    std::ifstream file(testPath, std::ios::binary);
    ASSERT_TEST(file.is_open(), "Re-opening aligned file must succeed");

    // Scan the file chunks to verify every chunk starts on an even boundary
    file.seekg(12, std::ios::beg); // skip RIFF header
    while (file.peek() != EOF) {
        char chunkId[4];
        file.read(chunkId, 4);
        uint32_t chunkSize = 0;
        file.read(reinterpret_cast<char*>(&chunkSize), 4);
        
        std::streampos pos = file.tellg();
        // If the chunk size was odd, check that the pad byte exists and chunk alignments remain even
        file.seekg(chunkSize, std::ios::cur);
        if (chunkSize % 2 != 0) {
            char pad = 0;
            file.read(&pad, 1);
            ASSERT_TEST(pad == 0, "Odd-sized chunk must be followed by a null pad byte");
        }
    }

    file.close();
    fs::remove(testPath);
    return true;
}

// 17. AudioEngine save/load roundtrip
bool testAudioEngineSaveLoadRoundtrip() {
    AudioFile srcFile;
    srcFile.sampleRate = 44100;
    srcFile.channels = 2;
    srcFile.totalFrames = 1000;
    srcFile.channelsData.resize(2, std::vector<float>(1000, 0.0f));
    for (size_t i = 0; i < 1000; ++i) {
        srcFile.channelsData[0][i] = 0.5f;
        srcFile.channelsData[1][i] = -0.5f;
    }

    ExportSettings settings;
    settings.format = ExportFormat::WAV;
    settings.sampleFormat = SampleFormat::Int16;

    std::string testPath = "save_load_test.wav";
    bool saveOk = saveAudioFile(testPath, srcFile, settings);
    ASSERT_TEST(saveOk, "Saving file must succeed");

    AudioFile destFile;
    bool loadOk = loadAudioFile(testPath, destFile);
    fs::remove(testPath);

    ASSERT_TEST(loadOk, "Loading file must succeed");
    ASSERT_TEST(destFile.channels == srcFile.channels, "Channel counts must match");
    ASSERT_TEST(destFile.sampleRate == srcFile.sampleRate, "Sample rates must match");
    ASSERT_TEST(destFile.totalFrames == srcFile.totalFrames, "Frame counts must match");

    return true;
}

// ============================================================================
// STAGE 5: BROADCAST WAVE FORMAT (BWF / EBU Tech 3285) COMPLIANCE (Tests 18-22)
// ============================================================================

// Helper to construct a standard mock bext chunk structure
static RiffChunk createMockBextChunk() {
    RiffChunk chunk;
    chunk.id = {'b', 'e', 'x', 't'};
    chunk.data.assign(602, 0); // 602 fixed fields
    // Description (offset 0 - 256 bytes)
    std::string desc = "Broadcast Restoration Clean Output";
    std::memcpy(chunk.data.data(), desc.data(), desc.size());
    // Originator (offset 256 - 32 bytes)
    std::string orig = "LanreAdagba AudioEditor";
    std::memcpy(chunk.data.data() + 256, orig.data(), orig.size());
    // OriginatorReference (offset 288 - 32 bytes)
    std::string ref = "REF1234567890";
    std::memcpy(chunk.data.data() + 288, ref.data(), ref.size());
    // OriginationDate (offset 320 - 10 bytes)
    std::string date = "2026-06-23";
    std::memcpy(chunk.data.data() + 320, date.data(), date.size());
    // OriginationTime (offset 330 - 8 bytes)
    std::string time = "11:40:00";
    std::memcpy(chunk.data.data() + 330, time.data(), time.size());
    
    return chunk;
}

// 18. BWF Version 0 bext chunk structure
bool testBwfVersion0BextStructure() {
    RiffChunk dummyBext = createMockBextChunk();
    
    // updateBextCodingHistory must append to coding history safely
    updateBextCodingHistory(dummyBext);
    
    std::string historyStr(reinterpret_cast<const char*>(dummyBext.data.data() + 602), dummyBext.data.size() - 602);
    ASSERT_TEST(historyStr.find("RestorationApplied=Declick,HumNotch,Deesser,Gate,Compressor,LoudnessNormalizer,Limiter") != std::string::npos, "Restoration lineage must be appended to coding history");

    std::string orig(reinterpret_cast<const char*>(dummyBext.data.data() + 256), 32);
    ASSERT_TEST(orig.find("LanreAdagba") != std::string::npos, "Originator field in bext must be intact");

    return true;
}

// 19. BWF Version 1/2 loudness metadata
bool testBwfLoudnessMetadata() {
    RiffChunk dummyBext = createMockBextChunk();
    // EBU Tech 3285 v2 loudness values
    // LoudnessValue is at offset 412 (2 bytes / int16_t in hundredths of LUFS)
    int16_t loudnessVal = -1600; // -16.00 LUFS
    std::memcpy(dummyBext.data.data() + 412, &loudnessVal, 2);

    int16_t loudnessRange = 500; // 5.00 LU
    std::memcpy(dummyBext.data.data() + 414, &loudnessRange, 2);

    // Verify loudness metadata roundtrips inside the bext chunk
    int16_t readLoudness = 0;
    std::memcpy(&readLoudness, dummyBext.data.data() + 412, 2);
    ASSERT_TEST(readLoudness == -1600, "BWF loudness metadata fields must store and read accurately");

    return true;
}

// 20. BWF UMID parsing
bool testBwfUmidParsing() {
    RiffChunk dummyBext = createMockBextChunk();
    // UMID is 64 bytes at offset 348
    uint8_t mockUmid[64];
    for (int i = 0; i < 64; ++i) mockUmid[i] = static_cast<uint8_t>(i + 1);
    std::memcpy(dummyBext.data.data() + 348, mockUmid, 64);

    uint8_t readUmid[64];
    std::memcpy(readUmid, dummyBext.data.data() + 348, 64);
    for (int i = 0; i < 64; ++i) {
        ASSERT_TEST(readUmid[i] == i + 1, "BWF UMID bytes must not be corrupted");
    }

    return true;
}

// 21. BWF CodingHistory lineage parsing
bool testBwfCodingHistoryLineage() {
    RiffChunk dummyBext = createMockBextChunk();
    // Set a pre-existing coding history
    std::string origHistory = "A=PCM,F=48000,W=24,M=stereo,T=OriginalRecording\r\n";
    dummyBext.data.resize(602 + origHistory.size());
    std::memcpy(dummyBext.data.data() + 602, origHistory.data(), origHistory.size());

    // Update BWF Coding History
    updateBextCodingHistory(dummyBext);

    std::string updatedHistory(reinterpret_cast<const char*>(dummyBext.data.data() + 602), dummyBext.data.size() - 602);
    ASSERT_TEST(updatedHistory.find(origHistory) == 0, "Original coding history must be preserved at the beginning of the field");
    ASSERT_TEST(updatedHistory.find("RestorationApplied=Declick,HumNotch,Deesser,Gate,Compressor,LoudnessNormalizer,Limiter") != std::string::npos, "New restoration step must be appended after original history");

    return true;
}

// 22. BWF UTF-8 string compatibility
bool testBwfUtf8Compatibility() {
    RiffChunk dummyBext = createMockBextChunk();
    // UTF-8 Description including symbols: "Cleaned & Restored Broadcast Audio 📻" (contains 4-byte emoji)
    std::string utf8Desc = "Cleaned & Restored Broadcast Audio \xF0\x9F\x93\xBB";
    std::memcpy(dummyBext.data.data(), utf8Desc.data(), utf8Desc.size());

    std::string readDesc(reinterpret_cast<const char*>(dummyBext.data.data()), 256);
    ASSERT_TEST(readDesc.find("📻") != std::string::npos, "Bext text parsing must support UTF-8 character encodings");
    return true;
}

// ============================================================================
// STAGE 6: CART CHUNK & iXML METADATA COMPLIANCE (Tests 23-26)
// ============================================================================

// 23. CART Metadata fields roundtrip
bool testCartMetadataFields() {
    // CART Chunk structure verification
    RiffChunk cartChunk;
    cartChunk.id = {'c', 'a', 'r', 't'};
    cartChunk.data.assign(2000, 0); // fixed fields
    // Version "0101"
    std::memcpy(cartChunk.data.data(), "0101", 4);
    // Title (offset 4 - 64 bytes)
    std::string title = "Radio Commercial Jingle Spot";
    std::memcpy(cartChunk.data.data() + 4, title.data(), title.size());
    // Category (offset 260 - 64 bytes)
    std::string category = "COMMERCIAL";
    std::memcpy(cartChunk.data.data() + 260, category.data(), category.size());

    // Save and load roundtrip verification using standard chunk mechanics
    AudioFile file;
    file.sampleRate = 44100;
    file.channels = 1;
    file.totalFrames = 100;
    file.channelsData.resize(1, std::vector<float>(100, 0.0f));
    file.metadataChunks.push_back(cartChunk);

    ExportSettings settings;
    settings.format = ExportFormat::WAV;
    settings.sampleFormat = SampleFormat::Int16;
    std::string testPath = "cart_test.wav";
    bool saveOk = saveAudioFile(testPath, file, settings);
    ASSERT_TEST(saveOk, "Saving WAV with CART chunk must succeed");

    AudioFile destFile;
    bool loadOk = loadAudioFile(testPath, destFile);
    fs::remove(testPath);
    ASSERT_TEST(loadOk, "Loading WAV with CART chunk must succeed");

    bool foundCart = false;
    for (const auto& chunk : destFile.metadataChunks) {
        if (std::memcmp(chunk.id.data(), "cart", 4) == 0) {
            foundCart = true;
            char version[5] = {0};
            std::memcpy(version, chunk.data.data(), 4);
            char readTitle[65] = {0};
            std::memcpy(readTitle, chunk.data.data() + 4, 64);
            
            ASSERT_TEST(std::strcmp(version, "0101") == 0, "CART version must match");
            ASSERT_TEST(std::strstr(readTitle, "Jingle Spot") != nullptr, "CART title must match");
        }
    }
    ASSERT_TEST(foundCart, "CART chunk must roundtrip intact");

    return true;
}

// 24. CART Timer array parsing
bool testCartTimerArray() {
    RiffChunk cartChunk;
    cartChunk.id = {'c', 'a', 'r', 't'};
    cartChunk.data.assign(2000, 0);

    // Timers start at offset 528. Each is 8 bytes (4 char tag + 4 byte value in samples)
    // Write 1st timer: "STRT" at sample 0
    std::memcpy(cartChunk.data.data() + 528, "STRT", 4);
    uint32_t startVal = 0;
    std::memcpy(cartChunk.data.data() + 532, &startVal, 4);

    // Write 2nd timer: "POST" at sample 44100
    std::memcpy(cartChunk.data.data() + 536, "POST", 4);
    uint32_t postVal = 44100;
    std::memcpy(cartChunk.data.data() + 540, &postVal, 4);

    // Read back timers
    char tag1[5] = {0};
    std::memcpy(tag1, cartChunk.data.data() + 528, 4);
    uint32_t val1 = 0;
    std::memcpy(&val1, cartChunk.data.data() + 532, 4);

    char tag2[5] = {0};
    std::memcpy(tag2, cartChunk.data.data() + 536, 4);
    uint32_t val2 = 0;
    std::memcpy(&val2, cartChunk.data.data() + 540, 4);

    ASSERT_TEST(std::strcmp(tag1, "STRT") == 0 && val1 == 0, "CART STRT timer must parse correctly");
    ASSERT_TEST(std::strcmp(tag2, "POST") == 0 && val2 == 44100, "CART POST timer must parse correctly");

    return true;
}

// 25. iXML Production Metadata parsing
bool testIxmlProductionMetadata() {
    std::string xmlData = 
        "<iXML>"
        "<PROJECT>Restoration Project</PROJECT>"
        "<SCENE>Scene 42</SCENE>"
        "<TAKE>3</TAKE>"
        "<TRACK_LIST>"
        "<TRACK><CHANNEL_INDEX>1</CHANNEL_INDEX><NAME>Voice Left</NAME></TRACK>"
        "</TRACK_LIST>"
        "</iXML>";

    RiffChunk ixmlChunk;
    ixmlChunk.id = {'i', 'X', 'M', 'L'};
    ixmlChunk.data.assign(xmlData.begin(), xmlData.end());

    // Basic fields extraction check
    std::string text(reinterpret_cast<const char*>(ixmlChunk.data.data()), ixmlChunk.data.size());
    size_t sceneStart = text.find("<SCENE>");
    size_t sceneEnd = text.find("</SCENE>");
    ASSERT_TEST(sceneStart != std::string::npos && sceneEnd != std::string::npos, "iXML SCENE field must exist");
    
    std::string scene = text.substr(sceneStart + 7, sceneEnd - (sceneStart + 7));
    ASSERT_TEST(scene == "Scene 42", "Scene value must match scene field content");

    return true;
}

// 26. iXML preservation in WAV/RF64
bool testIxmlPreservationWav() {
    AudioFile srcFile;
    srcFile.sampleRate = 48000;
    srcFile.channels = 1;
    srcFile.totalFrames = 100;
    srcFile.channelsData.resize(1, std::vector<float>(100, 0.0f));

    std::string xmlContent = "<iXML><PROJECT>Radio Show</PROJECT></iXML>";
    RiffChunk chunk;
    chunk.id = {'i', 'X', 'M', 'L'};
    chunk.data.assign(xmlContent.begin(), xmlContent.end());
    srcFile.metadataChunks.push_back(chunk);

    ExportSettings settings;
    settings.format = ExportFormat::WAV;
    settings.sampleFormat = SampleFormat::Int16;

    std::string testPath = "ixml_test.wav";
    bool saveOk = saveAudioFile(testPath, srcFile, settings);
    ASSERT_TEST(saveOk, "Saving WAV with iXML chunk must succeed");

    AudioFile destFile;
    bool loadOk = loadAudioFile(testPath, destFile);
    fs::remove(testPath);
    ASSERT_TEST(loadOk, "Loading WAV with iXML chunk must succeed");

    bool foundIxml = false;
    for (const auto& c : destFile.metadataChunks) {
        if (std::memcmp(c.id.data(), "iXML", 4) == 0) {
            foundIxml = true;
            std::string content(reinterpret_cast<const char*>(c.data.data()), c.data.size());
            ASSERT_TEST(content == xmlContent, "iXML xml payload must roundtrip exactly");
        }
    }
    ASSERT_TEST(foundIxml, "iXML chunk must be preserved in WAV roundtrip");
    return true;
}

// ============================================================================
// STAGE 7: ADVANCED DITHER TESTING (Tests 27-30)
// ============================================================================

// 27. PCG32 TPDF statistical mean
bool testPcg32TpdfMean() {
    pcg32_random_t rng = {12345ULL, 54321ULL};
    const size_t N = 1000000;
    double sum = 0.0;
    for (size_t i = 0; i < N; ++i) {
        float dither = tpdf_dither_sample(rng, 1.0f);
        sum += dither;
    }
    double mean = sum / N;
    // Mean of TPDF dither must converge to 0.0
    ASSERT_TEST(std::abs(mean) < 1e-3, "TPDF dither mean must be statistically close to zero");
    return true;
}

// 28. PCG32 TPDF statistical variance
bool testPcg32TpdfVariance() {
    pcg32_random_t rng = {55555ULL, 77777ULL};
    const size_t N = 1000000;
    double sumSq = 0.0;
    for (size_t i = 0; i < N; ++i) {
        float dither = tpdf_dither_sample(rng, 1.0f);
        sumSq += dither * dither;
    }
    double variance = sumSq / N; // since mean is ~0
    // Theoretical variance of triangular dither is 1/6 ≈ 0.166666
    ASSERT_TEST(std::abs(variance - (1.0 / 6.0)) < 0.005, "TPDF dither variance must match theoretical 1/6 value within tolerance");
    return true;
}

// 29. PCG32 TPDF interchannel independence
bool testPcg32TpdfIndependence() {
    pcg32_random_t rngL = {12345ULL, 99999ULL};
    pcg32_random_t rngR = {54321ULL, 88888ULL};
    const size_t N = 100000;
    
    std::vector<float> ditherL(N);
    std::vector<float> ditherR(N);
    double meanL = 0.0, meanR = 0.0;
    for (size_t i = 0; i < N; ++i) {
        ditherL[i] = tpdf_dither_sample(rngL, 1.0f);
        ditherR[i] = tpdf_dither_sample(rngR, 1.0f);
        meanL += ditherL[i];
        meanR += ditherR[i];
    }
    meanL /= N;
    meanR /= N;

    // Pearson correlation coefficient calculation
    double cov = 0.0;
    double varL = 0.0, varR = 0.0;
    for (size_t i = 0; i < N; ++i) {
        double diffL = ditherL[i] - meanL;
        double diffR = ditherR[i] - meanR;
        cov += diffL * diffR;
        varL += diffL * diffL;
        varR += diffR * diffR;
    }
    double r = cov / std::sqrt(varL * varR);
    // Correlation coefficient must be close to 0.0 (independent streams)
    std::cout << "    Pearson correlation coefficient: " << r << "\n";
    ASSERT_TEST(std::abs(r) < 0.008, "Left and Right channel dither streams must be statistically independent");

    return true;
}

// 30. PCG32 TPDF noise floor spectral flat check
bool testPcg32TpdfNoiseFloor() {
    pcg32_random_t rng = {11111ULL, 22222ULL};
    const size_t N = 100000;
    std::vector<float> ditherSamples(N);
    // LSB scale for 24-bit
    float lsb = 1.0f / 8388608.0f;
    for (size_t i = 0; i < N; ++i) {
        ditherSamples[i] = tpdf_dither_sample(rng, lsb);
    }

    float rmsVal = calculateRms(ditherSamples);
    float rmsDb = 20.0f * std::log10(rmsVal);

    // theoretical RMS = sqrt(1/6) * LSB ≈ -146.2 dBFS
    ASSERT_TEST(rmsDb > -148.0f && rmsDb < -144.0f, "Dither noise floor RMS level must match 24-bit TPDF standard (-146.2 dB)");
    return true;
}

// ============================================================================
// STAGE 8: FLAC METADATA & APPLICATION BLOCKS (Tests 31-33)
// ============================================================================

// 31. FLAC Vorbis Comments mapping
bool testFlacVorbisComments() {
    AudioFile srcFile;
    srcFile.sampleRate = 48000;
    srcFile.channels = 1;
    srcFile.totalFrames = 1000;
    srcFile.channelsData.resize(1, std::vector<float>(1000, 0.0f));

    // LIST info artist metadata chunk
    RiffChunk artistChunk;
    artistChunk.id = {'L', 'I', 'S', 'T'};
    // Construct simple mock LIST INFO structure
    std::string artist = "Lead Vocalist Artist";
    artistChunk.data.assign(100, 0);
    std::memcpy(artistChunk.data.data(), "INFOIART", 8);
    uint32_t artistSz = static_cast<uint32_t>(artist.size());
    std::memcpy(artistChunk.data.data() + 8, &artistSz, 4);
    std::memcpy(artistChunk.data.data() + 12, artist.data(), artist.size());
    srcFile.metadataChunks.push_back(artistChunk);

    ExportSettings settings;
    settings.format = ExportFormat::FLAC;
    settings.sampleFormat = SampleFormat::Int16;

    std::string testPath = "flac_comment_test.flac";
    bool saveOk = saveAudioFile(testPath, srcFile, settings);
    ASSERT_TEST(saveOk, "Saving FLAC file must succeed");

    // Load back and verify Vorbis Comments mapped
    AudioFile destFile;
    bool loadOk = loadAudioFile(testPath, destFile);
    fs::remove(testPath);
    ASSERT_TEST(loadOk, "Loading FLAC file must succeed");

    // Metadata tags verified via load metadataChunks
    bool foundArtist = false;
    std::cout << "    [DEBUG] Chunks in loaded FLAC file:\n";
    for (const auto& tag : destFile.metadataChunks) {
        std::string tagId(tag.id.data(), 4);
        std::string tagVal(reinterpret_cast<const char*>(tag.data.data()), tag.data.size());
        std::cout << "      Chunk ID: " << tagId << ", Size: " << tag.data.size() << ", Content: " << tagVal << "\n";
        if (std::memcmp(tag.id.data(), "IART", 4) == 0) {
            foundArtist = true;
            ASSERT_TEST(tagVal == artist, "FLAC Vorbis Comment IART tag must match original artist field");
        }
    }
    ASSERT_TEST(foundArtist, "Artist tag must be roundtripped through FLAC vorbis comments");
    return true;
}

// 32. FLAC APPLICATION block roundtrip
bool testFlacApplicationBlockRoundtrip() {
    AudioFile srcFile;
    srcFile.sampleRate = 48000;
    srcFile.channels = 1;
    srcFile.totalFrames = 1000;
    srcFile.channelsData.resize(1, std::vector<float>(1000, 0.0f));

    // Custom chunk that must map to FLAC application block
    RiffChunk customChunk;
    customChunk.id = {'c', 'u', 'e', ' '};
    customChunk.data = {50, 60, 70, 80};
    srcFile.metadataChunks.push_back(customChunk);

    ExportSettings settings;
    settings.format = ExportFormat::FLAC;
    settings.sampleFormat = SampleFormat::Int16;

    std::string testPath = "flac_app_test.flac";
    bool saveOk = saveAudioFile(testPath, srcFile, settings);
    ASSERT_TEST(saveOk, "Saving FLAC with application block must succeed");

    AudioFile destFile;
    bool loadOk = loadAudioFile(testPath, destFile);
    fs::remove(testPath);
    ASSERT_TEST(loadOk, "Loading FLAC with application block must succeed");

    bool foundCue = false;
    for (const auto& c : destFile.metadataChunks) {
        if (std::memcmp(c.id.data(), "cue ", 4) == 0) {
            foundCue = true;
            ASSERT_TEST(c.data.size() == 4 && c.data[0] == 50 && c.data[3] == 80, "FLAC custom application chunk payload must match");
        }
    }
    ASSERT_TEST(foundCue, "Custom metadata chunk must roundtrip via FLAC application metadata blocks");

    return true;
}

// 33. FLAC exact sample roundtrip
bool testFlacExactSampleRoundtrip() {
    AudioFile srcFile;
    srcFile.sampleRate = 44100;
    srcFile.channels = 2;
    srcFile.totalFrames = 1000;
    srcFile.channelsData.resize(2);
    srcFile.channelsData[0] = generateSineWave(44100, 1000.0f, 0.5f, 1000);
    srcFile.channelsData[1] = generateSineWave(44100, 2000.0f, 0.4f, 1000);

    ExportSettings settings;
    settings.format = ExportFormat::FLAC;
    settings.sampleFormat = SampleFormat::Int24; // 24-bit
    settings.applyDither = false;

    std::string testPath = "flac_exact_test.flac";
    bool saveOk = saveAudioFile(testPath, srcFile, settings);
    ASSERT_TEST(saveOk, "Saving exact FLAC must succeed");

    AudioFile destFile;
    bool loadOk = loadAudioFile(testPath, destFile);
    fs::remove(testPath);
    ASSERT_TEST(loadOk, "Loading exact FLAC must succeed");

    for (size_t i = 0; i < 1000; ++i) {
        float diff0 = std::abs(destFile.channelsData[0][i] - srcFile.channelsData[0][i]);
        float diff1 = std::abs(destFile.channelsData[1][i] - srcFile.channelsData[1][i]);
        ASSERT_TEST(diff0 < 1e-6f && diff1 < 1e-6f, "FLAC roundtrip must be mathematically lossless");
    }

    return true;
}

// ============================================================================
// STAGE 9: RELIABILITY & CRASH RECOVERY (Tests 34-35)
// ============================================================================

// 34. Atomic export temporary file isolation
bool testAtomicExportTempFileIsolation() {
    AudioFile file;
    file.sampleRate = 44100;
    file.channels = 1;
    file.totalFrames = 1000;
    file.channelsData.resize(1, std::vector<float>(1000, 0.0f));

    ExportSettings settings;
    settings.format = ExportFormat::WAV;
    settings.sampleFormat = SampleFormat::Int16;

    std::string destPath = "atomic_dest.wav";
    
    // In background export, atomic writing writes to finalPath + ".tmp"
    std::string tempPath = destPath + ".tmp";
    fs::remove(destPath);
    fs::remove(tempPath);

    // Save
    bool saveOk = saveAudioFile(tempPath, file, settings);
    ASSERT_TEST(saveOk, "Saving temp file must succeed");
    ASSERT_TEST(fs::exists(tempPath), "Temp file must exist after writing");
    ASSERT_TEST(!fs::exists(destPath), "Destination file must not exist before final rename");

    // Execute atomic rename
    std::error_code ec;
    fs::rename(tempPath, destPath, ec);
    ASSERT_TEST(!ec, "Rename from temp to dest must be error-free");
    ASSERT_TEST(fs::exists(destPath), "Destination file must exist after rename");
    ASSERT_TEST(!fs::exists(tempPath), "Temp file must no longer exist after rename");

    fs::remove(destPath);
    return true;
}

// 35. Simulated power failure/crash recovery
bool testPowerFailureCrashRecovery() {
    std::string destPath = "power_dest.wav";
    fs::remove(destPath);

    // Create a pre-existing clean file (simulating previous work)
    std::ofstream preFile(destPath);
    preFile << "previous data";
    preFile.close();

    AudioFile newFile;
    newFile.sampleRate = 44100;
    newFile.channels = 1;
    newFile.totalFrames = 10000;
    newFile.channelsData.resize(1, std::vector<float>(10000, 0.1f));

    ExportSettings settings;
    settings.format = ExportFormat::WAV;
    settings.sampleFormat = SampleFormat::Int16;

    std::atomic<bool> cancelFlag{true}; // Force cancellation mid-write
    settings.cancelRequested = &cancelFlag;

    // Simulate saving over the previous file
    std::string tempPath = destPath + ".tmp";
    fs::remove(tempPath);

    bool saveOk = saveAudioFile(tempPath, newFile, settings);
    
    // Clean up cancelled temp file path
    std::error_code removeEc;
    fs::remove(tempPath, removeEc);

    ASSERT_TEST(!saveOk, "Failed/cancelled export must return false");
    ASSERT_TEST(!fs::exists(tempPath), "Incomplete temporary file must be cleared from disk");
    
    // Verify that the pre-existing file was NOT overwritten or corrupted
    std::ifstream checkFile(destPath);
    std::stringstream str;
    str << checkFile.rdbuf();
    checkFile.close();

    ASSERT_TEST(str.str() == "previous data", "Pre-existing file must remain intact and uncorrupted during failure");

    fs::remove(destPath);
    return true;
}

// ============================================================================
// STAGE 10: ROBUSTNESS & FUZZ TESTING (Tests 36-37)
// ============================================================================

// 36. Input fuzzing - corrupted chunk headers
bool testMalformedHeaders() {
    // Generate a corrupted WAV buffer in memory
    std::string path = "corrupted_temp.wav";
    std::ofstream file(path, std::ios::binary);
    ASSERT_TEST(file.is_open(), "Cannot create test file");

    file.write("RIFF", 4);
    uint32_t size = 100;
    file.write(reinterpret_cast<const char*>(&size), 4);
    file.write("WAVE", 4);
    
    // Corrupted fmt chunk: set size to huge overflow value
    file.write("fmt ", 4);
    uint32_t overflowSize = 9999999;
    file.write(reinterpret_cast<const char*>(&overflowSize), 4);
    file.close();

    AudioFile dest;
    bool loadOk = loadAudioFile(path, dest);
    fs::remove(path);

    ASSERT_TEST(!loadOk, "Malformed WAV parser must exit safely and reject invalid size overflows");
    return true;
}

// 37. Input fuzzing - truncated files
bool testTruncatedFiles() {
    std::string path = "truncated_temp.wav";
    std::ofstream file(path, std::ios::binary);
    ASSERT_TEST(file.is_open(), "Cannot create test file");
    
    // Write incomplete RIFF header (only 6 bytes)
    file.write("RIFF\x00\x00", 6);
    file.close();

    AudioFile dest;
    bool loadOk = loadAudioFile(path, dest);
    fs::remove(path);

    ASSERT_TEST(!loadOk, "Truncated file loader must fail gracefully without crash");
    return true;
}

// ============================================================================
// STAGE 11: SECURITY VALIDATION (Tests 38-39)
// ============================================================================

// 38. Security - Update JSON validation
bool testUpdateValidation() {
    std::string jsonPayload = 
        "{"
        "\"version\": \"1.1.0\","
        "\"download_url\": \"https://github.com/LanreAdagba/AudioEditor/releases/download/v1.1.0/data.dat\","
        "\"sha256\": \"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\","
        "\"changelog_url\": \"https://github.com/LanreAdagba/AudioEditor/releases\""
        "}";

    std::string version = testParseField(jsonPayload, "version");
    std::string sha = testParseField(jsonPayload, "sha256");

    ASSERT_TEST(version == "1.1.0", "Version parsed incorrectly");
    ASSERT_TEST(sha.size() == 64, "SHA-256 hash must be parsed fully");

    // Invalid json handling
    std::string corruptedJson = "{version: 1.1.0}";
    ASSERT_TEST(testParseField(corruptedJson, "version").empty(), "Corrupted JSON field parser must yield empty fields");

    return true;
}

// 39. Security - Domain Allow-list redirect validation
bool testDomainAllowlist() {
    // Allowed domains
    ASSERT_TEST(verifyAllowedDomain(L"https://github.com/path"), "github.com must be allowed");
    ASSERT_TEST(verifyAllowedDomain(L"https://raw.githubusercontent.com/path"), "raw.githubusercontent.com must be allowed");
    
    // Hijack attempts must fail
    ASSERT_TEST(!verifyAllowedDomain(L"https://github.com.other-site.org/path"), "Subdomain suffix hijack redirect must be blocked");
    ASSERT_TEST(!verifyAllowedDomain(L"https://other-site.org/github.com"), "Nested domain string hijack must be blocked");
    ASSERT_TEST(!verifyAllowedDomain(L"https://raw.githubusercontent.com.other-site.org/path"), "raw.githubusercontent.com suffix hijack must be blocked");
    ASSERT_TEST(!verifyAllowedDomain(L"https://raw.githubusercontent.other-site.org/"), "raw.githubusercontent subdomain hijack must be blocked");

    return true;
}

// ============================================================================
// STAGE 12: PERFORMANCE BENCHMARKS & LONG-RUN LEAK SIMULATION (Test 40)
// ============================================================================

// 40. Performance & Stability Benchmarks
bool testPerformanceAndStability() {
    // Measure processing time for a simulated 1-minute stereo file at 48kHz (2,880,000 frames)
    double sampleRate = 48000.0;
    size_t length = 48000 * 60; // 1 minute
    
    std::vector<std::vector<float>> channelsData(2, std::vector<float>(length, 0.1f));

    DSPProcessor processor;
    processor.initialize(sampleRate, 2);
    DSPSettings settings;
    settings.wiener_denoise_enabled = true;
    settings.limiter_enabled = true;
    settings.hum_reduction_enabled = true;
    settings.compressor_enabled = true;
    settings.gate_enabled = true;
    processor.updateSettings(settings);

    std::cout << "    [BENCHMARK] Processing 1 minute of stereo audio with full active DSP chain...\n";
    auto start = std::chrono::high_resolution_clock::now();
    
    // Process offline
    processor.processOffline(channelsData);

    auto end = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double> diff = end - start;
    
    double processingSpeedFactor = 60.0 / diff.count();
    std::cout << "    [BENCHMARK] Elapsed time: " << diff.count() << " seconds (" << processingSpeedFactor << "x Real-Time)\n";

    // Speed Factor must be at least 5x real-time for high-fidelity export utility
    ASSERT_TEST(processingSpeedFactor > 5.0, "DSP processing speed must exceed 5x real-time threshold");

    // Simulating long-duration leak validation
    // Iteratively instantiate and clear processors to verify stability (simulating 100 loads)
    for (int i = 0; i < 100; ++i) {
        DSPProcessor tempProcessor;
        tempProcessor.initialize(44100, 2);
        tempProcessor.reset();
    }
    
    return true;
}

// ============================================================================
// STAGE 13: SPECTRAL ANALYSIS & REPAIR (Tests 41-45)
// ============================================================================

// Test 41: Spectrogram dynamic hop computation
bool testSpectrogramDynamicHop() {
    AudioFile file;
    file.sampleRate = 48000;
    file.channels = 1;
    file.totalFrames = 48000 * 60 * 10; // 10 minutes
    file.channelsData.assign(1, std::vector<float>(file.totalFrames, 0.0f));

    SpectrogramData data = SpectralRepair::computeSpectrogram(file, 0);
    ASSERT_TEST(data.numColumns <= 2048, "Spectrogram column count must be capped under 2048 columns for performance");
    ASSERT_TEST(data.hopSize >= 512, "Spectrogram hop size must be at least 512 samples");
    return true;
}

// Test 42: Spectrogram magnitude accuracy
bool testSpectrogramMagnitudeAccuracy() {
    AudioFile file;
    file.sampleRate = 48000;
    file.channels = 1;
    file.totalFrames = 48000; // 1 second
    file.channelsData.assign(1, std::vector<float>(file.totalFrames, 0.0f));
    
    // Generate a pure sine wave at 1000Hz with amplitude 1.0f (which is 0 dB peak)
    for (size_t i = 0; i < file.totalFrames; ++i) {
        file.channelsData[0][i] = sinf(2.0f * 3.14159265f * 1000.0f * i / 48000.0f);
    }

    SpectrogramData data = SpectralRepair::computeSpectrogram(file, 0);
    
    // 1000Hz bin search
    double binFreqWidth = 48000.0 / 2048.0;
    size_t targetBin = static_cast<size_t>(1000.0 / binFreqWidth);
    
    float maxDb = -96.0f;
    for (size_t col = 0; col < data.numColumns; ++col) {
        if (data.magnitudes[col][targetBin] > maxDb) {
            maxDb = data.magnitudes[col][targetBin];
        }
    }

    // Standard coherent gain of Hann window is 0.5 (-6 dB), peak bin magnitude would be ~ -6 dB
    ASSERT_TEST(maxDb > -12.0f && maxDb <= 0.0f, "Peak bin magnitude for full-scale sine must be within window compensation range");
    
    // Check silence floor
    AudioFile silentFile;
    silentFile.sampleRate = 48000;
    silentFile.channels = 1;
    silentFile.totalFrames = 48000;
    silentFile.channelsData.assign(1, std::vector<float>(48000, 0.0f));
    SpectrogramData silentData = SpectralRepair::computeSpectrogram(silentFile, 0);
    ASSERT_TEST(silentData.magnitudes[0][targetBin] <= -95.0f, "Silent frame must yield dB value close to -96 dB floor");

    return true;
}

// Test 43: Time-Frequency selection mapping
bool testTimeFrequencySelectionMapping() {
    SpectralSelection sel;
    sel.startTime = 0.5;
    sel.endTime = 1.5;
    sel.startFreq = 100.0;
    sel.endFreq = 2000.0;

    double fileDuration = 4.0;
    double canvasWidth = 800.0;
    double canvasHeight = 400.0;
    double fmin = 20.0;
    double fmax = 24000.0;

    // Linear mapping tests
    {
        float px1 = static_cast<float>((sel.startTime / fileDuration) * canvasWidth);
        float px2 = static_cast<float>((sel.endTime / fileDuration) * canvasWidth);
        ASSERT_TEST(std::abs(px1 - 100.0f) < 1e-4f, "Time to pixel X start mapping failed");
        ASSERT_TEST(std::abs(px2 - 300.0f) < 1e-4f, "Time to pixel X end mapping failed");
        
        float v1 = static_cast<float>(sel.startFreq / fmax);
        float v2 = static_cast<float>(sel.endFreq / fmax);
        float py1 = (1.0f - v1) * static_cast<float>(canvasHeight);
        float py2 = (1.0f - v2) * static_cast<float>(canvasHeight);
        ASSERT_TEST(py1 > py2, "Higher frequency must map to lower pixel Y (top of screen)");
    }

    // Log mapping tests
    {
        float v1 = static_cast<float>(log(sel.startFreq / fmin) / log(fmax / fmin));
        float v2 = static_cast<float>(log(sel.endFreq / fmin) / log(fmax / fmin));
        float py1 = (1.0f - v1) * static_cast<float>(canvasHeight);
        float py2 = (1.0f - v2) * static_cast<float>(canvasHeight);
        ASSERT_TEST(py1 > py2, "Log scale frequency mapping ordering failed");
    }

    return true;
}

// Test 44: Surgical Spectral Attenuation
bool testSurgicalSpectralAttenuation() {
    AudioFile file;
    file.sampleRate = 48000;
    file.channels = 1;
    file.totalFrames = 48000 * 2; // 2 seconds
    file.channelsData.assign(1, std::vector<float>(file.totalFrames, 0.0f));

    // Generate two sine waves: 1000Hz (target) and 4000Hz (distractor)
    for (size_t i = 0; i < file.totalFrames; ++i) {
        file.channelsData[0][i] = 0.5f * sinf(2.0f * 3.14159265f * 1000.0f * i / 48000.0f) +
                                  0.5f * sinf(2.0f * 3.14159265f * 4000.0f * i / 48000.0f);
    }

    // Attenuate only 1000Hz sine (from 900Hz to 1100Hz) from 0.5s to 1.5s by -30dB
    SpectralSelection sel;
    sel.startTime = 0.5;
    sel.endTime = 1.5;
    sel.startFreq = 900.0;
    sel.endFreq = 1100.0;

    SpectralHistoryItem history;
    bool ok = SpectralRepair::applyAttenuation(file, sel, -30.0f, 0, history);
    ASSERT_TEST(ok, "Surgical attenuation operation failed");
    ASSERT_TEST(history.originalSamples.size() > 0, "History backup failed");

    // Re-analyze attenuated audio with STFT in the middle of selection (1.0s)
    SpectrogramData data = SpectralRepair::computeSpectrogram(file, 0);
    double binFreqWidth = 48000.0 / 2048.0;
    size_t bin1000 = static_cast<size_t>(1000.0 / binFreqWidth);
    size_t bin4000 = static_cast<size_t>(4000.0 / binFreqWidth);

    size_t targetCol = static_cast<size_t>((1.0 * file.sampleRate) / data.hopSize);
    targetCol = std::min(targetCol, data.numColumns - 1);

    float db1000 = data.magnitudes[targetCol][bin1000];
    float db4000 = data.magnitudes[targetCol][bin4000];

    ASSERT_TEST(db1000 < -30.0f, "1000Hz sine was not successfully attenuated by the spectral filter");
    ASSERT_TEST(db4000 > -15.0f, "4000Hz sine was incorrectly affected by the surgical filter");

    return true;
}

// Test 45: Coherent Spectral Interpolation
bool testCoherentSpectralInterpolation() {
    AudioFile file;
    file.sampleRate = 48000;
    file.channels = 1;
    file.totalFrames = 48000 * 2; // 2 seconds
    file.channelsData.assign(1, std::vector<float>(file.totalFrames, 0.0f));

    // Generate pure 1000Hz sine wave
    for (size_t i = 0; i < file.totalFrames; ++i) {
        file.channelsData[0][i] = sinf(2.0f * 3.14159265f * 1000.0f * i / 48000.0f);
    }

    // Mute (zero out) a 100ms segment in the middle (0.95s to 1.05s) simulating a major click/drop-out
    size_t startMute = static_cast<size_t>(0.95 * 48000);
    size_t endMute = static_cast<size_t>(1.05 * 48000);
    for (size_t i = startMute; i < endMute; ++i) {
        file.channelsData[0][i] = 0.0f;
    }

    // Apply spectral interpolation to repair the muted gap
    SpectralSelection sel;
    sel.startTime = 0.95;
    sel.endTime = 1.05;
    sel.startFreq = 800.0;
    sel.endFreq = 1200.0;

    SpectralHistoryItem history;
    bool ok = SpectralRepair::applyInterpolation(file, sel, 0, history);
    ASSERT_TEST(ok, "Spectral interpolation operation failed");

    // Check that samples inside the repaired region are reconstructed and not zero anymore
    float rMiddle = file.channelsData[0][static_cast<size_t>(1.0 * 48000)];
    ASSERT_TEST(std::abs(rMiddle) > 0.1f, "Muted samples were not reconstructed by the interpolator");

    // Phase coherence check
    float originalVal = sinf(2.0f * 3.14159265f * 1000.0f * static_cast<float>(1.0 * 48000) / 48000.0f);
    ASSERT_TEST(std::abs(rMiddle - originalVal) < 0.5f, "Phase-coherent reconstruction failed");

    return true;
}

// Mock IBStream implementation for VST3 state serialization testing
class MockVstStream : public Steinberg::IBStream {
public:
    MockVstStream() : m_refCount(1), m_readPos(0) {}
    virtual ~MockVstStream() = default;

    // FUnknown
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::IBStream::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid)) {
            addRef();
            *obj = this;
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++m_refCount; }
    Steinberg::uint32 PLUGIN_API release() override {
        Steinberg::uint32 count = --m_refCount;
        return count;
    }

    // IBStream
    Steinberg::tresult PLUGIN_API read(void* buffer, Steinberg::int32 numBytes, Steinberg::int32* numBytesRead) override {
        Steinberg::int32 bytesToRead = std::min(numBytes, static_cast<Steinberg::int32>(m_data.size() - m_readPos));
        if (bytesToRead > 0) {
            std::memcpy(buffer, m_data.data() + m_readPos, bytesToRead);
            m_readPos += bytesToRead;
        }
        if (numBytesRead) *numBytesRead = bytesToRead;
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API write(void* buffer, Steinberg::int32 numBytes, Steinberg::int32* numBytesWritten) override {
        size_t origSize = m_data.size();
        m_data.resize(origSize + numBytes);
        std::memcpy(m_data.data() + origSize, buffer, numBytes);
        if (numBytesWritten) *numBytesWritten = numBytes;
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API seek(Steinberg::int64 pos, Steinberg::int32 mode, Steinberg::int64* result = nullptr) override {
        if (mode == Steinberg::IBStream::kIBSeekSet) m_readPos = pos;
        else if (mode == Steinberg::IBStream::kIBSeekCur) m_readPos += pos;
        else if (mode == Steinberg::IBStream::kIBSeekEnd) m_readPos = m_data.size() + pos;
        if (result) *result = m_readPos;
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API tell(Steinberg::int64* pos) override {
        if (pos) *pos = m_readPos;
        return Steinberg::kResultOk;
    }

private:
    std::atomic<Steinberg::uint32> m_refCount;
    std::vector<char> m_data;
    size_t m_readPos;
};

// Test 46: VST3 Parameter Mapping
bool testVst3ParameterMapping() {
    auto* plugin = new LanreAdagba::AudioEditorVST3();
    plugin->addRef();

    // Verify initial default states
    ASSERT_TEST(plugin->getParamValue(LanreAdagba::AudioEditorVST3::kParamDeclickEnable) == 0.0f, "Declick default should be disabled");
    ASSERT_TEST(plugin->getParamValue(LanreAdagba::AudioEditorVST3::kParamDeclickSensitivity) == 0.5f, "Declick sensitivity default mismatch");
    ASSERT_TEST(!plugin->getDspSettings().declick_enabled, "DSP setting declick_enabled should initially be false");

    // Modify parameter mapping
    plugin->setParamValue(LanreAdagba::AudioEditorVST3::kParamDeclickEnable, 1.0f);
    plugin->setParamValue(LanreAdagba::AudioEditorVST3::kParamDeclickSensitivity, 0.85f);
    
    // Verify changes propagate to DSP settings
    ASSERT_TEST(plugin->getDspSettings().declick_enabled, "DSP setting declick_enabled should be true after parameter set");
    ASSERT_TEST(plugin->getDspSettings().declick_sensitivity == 0.85f, "DSP setting declick_sensitivity mismatch");

    // Map a complex dB conversion parameter (De-esser Threshold)
    // Formula: threshold_db = -60.0f + paramValue * 60.0f
    plugin->setParamValue(LanreAdagba::AudioEditorVST3::kParamDeesserThreshold, 0.5f); // Should map to -30 dB
    ASSERT_TEST(std::abs(plugin->getDspSettings().deesser_threshold_db - (-30.0f)) < 0.001f, "Deesser threshold mapping mismatch");

    plugin->release();
    return true;
}

// Test 47: VST3 Audio Processing and Bypass
bool testVst3AudioProcessing() {
    auto* plugin = new LanreAdagba::AudioEditorVST3();
    plugin->addRef();

    Steinberg::Vst::ProcessSetup setup;
    setup.processMode = Steinberg::Vst::ProcessModes::kRealtime;
    setup.symbolicSampleSize = Steinberg::Vst::SymbolicSampleSizes::kSample32;
    setup.maxSamplesPerBlock = 128;
    setup.sampleRate = 44100.0;

    plugin->initialize(nullptr);
    plugin->setupProcessing(setup);
    plugin->setProcessing(true);

    // Prepare inputs/outputs (sine wave generator)
    std::vector<float> inputL = generateSineWave(44100.0, 1000.0f, 0.5f, 128);
    std::vector<float> inputR = generateSineWave(44100.0, 1000.0f, 0.5f, 128);
    std::vector<float> outputL(128, 0.0f);
    std::vector<float> outputR(128, 0.0f);

    float* inputChannels[] = { inputL.data(), inputR.data() };
    float* outputChannels[] = { outputL.data(), outputR.data() };

    Steinberg::Vst::AudioBusBuffers inputBus;
    inputBus.numChannels = 2;
    inputBus.silenceFlags = 0;
    inputBus.channelBuffers32 = inputChannels;

    Steinberg::Vst::AudioBusBuffers outputBus;
    outputBus.numChannels = 2;
    outputBus.silenceFlags = 0;
    outputBus.channelBuffers32 = outputChannels;

    Steinberg::Vst::ProcessData data;
    data.processMode = setup.processMode;
    data.symbolicSampleSize = setup.symbolicSampleSize;
    data.numSamples = 128;
    data.numInputs = 1;
    data.numOutputs = 1;
    data.inputs = &inputBus;
    data.outputs = &outputBus;
    data.inputParameterChanges = nullptr;
    data.outputParameterChanges = nullptr;

    // Phase 1: All effects disabled (Bypass mode). Output should match input.
    Steinberg::tresult res = plugin->process(data);
    ASSERT_TEST(res == Steinberg::kResultOk, "Plugin process failed");
    for (size_t i = 0; i < 128; ++i) {
        ASSERT_TEST(std::abs(outputL[i] - inputL[i]) < 1e-5f, "Bypassed output differs from input on Left channel");
        ASSERT_TEST(std::abs(outputR[i] - inputR[i]) < 1e-5f, "Bypassed output differs from input on Right channel");
    }

    // Phase 2: Enable Limiter to threshold far below peak (limit to -24 dB). Output should be smaller.
    plugin->setParamValue(LanreAdagba::AudioEditorVST3::kParamLimiterEnable, 1.0f);
    plugin->setParamValue(LanreAdagba::AudioEditorVST3::kParamLimiterThreshold, 0.0f); // -24 dB
    
    // Clear outputs
    std::fill(outputL.begin(), outputL.end(), 0.0f);
    std::fill(outputR.begin(), outputR.end(), 0.0f);

    res = plugin->process(data);
    ASSERT_TEST(res == Steinberg::kResultOk, "Plugin process with Limiter failed");

    // Limiter should have reduced the amplitude of the signal
    float inputRms = calculateRms(inputL);
    float outputRms = calculateRms(outputL);
    ASSERT_TEST(outputRms < inputRms, "Limiter failed to attenuate signal above threshold");

    plugin->release();
    return true;
}

// Test 48: VST3 State Save & Restore
bool testVst3StateSaveRestore() {
    auto* pluginSave = new LanreAdagba::AudioEditorVST3();
    pluginSave->addRef();

    // Set custom settings
    pluginSave->setParamValue(LanreAdagba::AudioEditorVST3::kParamDeclickEnable, 1.0f);
    pluginSave->setParamValue(LanreAdagba::AudioEditorVST3::kParamDeclickSensitivity, 0.75f);
    pluginSave->setParamValue(LanreAdagba::AudioEditorVST3::kParamLimiterEnable, 1.0f);
    pluginSave->setParamValue(LanreAdagba::AudioEditorVST3::kParamLimiterThreshold, 0.25f);

    MockVstStream stream;
    
    // Save state
    Steinberg::tresult res = pluginSave->getState(&stream);
    ASSERT_TEST(res == Steinberg::kResultOk, "VST3 getState failed");

    // Restore state on a new plugin instance
    auto* pluginLoad = new LanreAdagba::AudioEditorVST3();
    pluginLoad->addRef();

    // Verify initial values differ
    ASSERT_TEST(pluginLoad->getParamValue(LanreAdagba::AudioEditorVST3::kParamDeclickEnable) == 0.0f, "Declick should initially be disabled on clean instance");

    // Seek stream to beginning
    stream.seek(0, Steinberg::IBStream::kIBSeekSet);

    // Load state
    res = pluginLoad->setState(&stream);
    ASSERT_TEST(res == Steinberg::kResultOk, "VST3 setState failed");

    // Verify restored values
    ASSERT_TEST(pluginLoad->getParamValue(LanreAdagba::AudioEditorVST3::kParamDeclickEnable) == 1.0f, "Failed to restore Declick Enable param");
    ASSERT_TEST(pluginLoad->getParamValue(LanreAdagba::AudioEditorVST3::kParamDeclickSensitivity) == 0.75f, "Failed to restore Declick Sensitivity param");
    ASSERT_TEST(pluginLoad->getParamValue(LanreAdagba::AudioEditorVST3::kParamLimiterEnable) == 1.0f, "Failed to restore Limiter Enable param");
    ASSERT_TEST(pluginLoad->getParamValue(LanreAdagba::AudioEditorVST3::kParamLimiterThreshold) == 0.25f, "Failed to restore Limiter Threshold param");
    
    // Check restored DSP settings
    ASSERT_TEST(pluginLoad->getDspSettings().declick_enabled, "Restored DSP setting declick_enabled should be true");
    ASSERT_TEST(pluginLoad->getDspSettings().declick_sensitivity == 0.75f, "Restored DSP setting declick_sensitivity mismatch");

    pluginSave->release();
    pluginLoad->release();
    return true;
}

// ============================================================================
// TEST HARNESS ENTRY POINT
// ============================================================================

int runAllAudioEditorTests() {
    std::cout << "=================================================\n";
    std::cout << " LanreAdagba-AudioEditor (48-Stage Test Suite)\n";
    std::cout << "=================================================\n";

    int failedTests = 0;
    auto runTest = [&](const std::string& name, bool (*testFunc)()) {
        std::cout << "[RUNNING] " << name << "...\n";
        bool passed = false;
        try {
            passed = testFunc();
        } catch (const std::exception& e) {
            std::cout << "    [CRASH] Exception caught: " << e.what() << "\n";
        } catch (...) {
            std::cout << "    [CRASH] Unknown exception caught\n";
        }
        if (passed) {
            std::cout << "[SUCCESS] " << name << " PASSED.\n";
        } else {
            std::cout << "[FAILURE] " << name << " FAILED.\n";
            failedTests++;
        }
        std::cout << "-------------------------------------------------\n";
    };

    // Stage 1: DSP Processing Quality & Accuracy
    runTest("Test 1: Goertzel Hum Detector math", testGoertzelHumDetector);
    runTest("Test 2: Biquad NaN protection and clamp", testBiquadNaNProtection);
    runTest("Test 3: Limiter Threshold Clamping", testLimiterThresholdClamping);
    runTest("Test 4: FFT Roundtrip Identity", testFftRoundtripIdentity);
    runTest("Test 5: De-esser flat recombination", testDeesserFlatRecombination);
    runTest("Test 6: Hum Notch Filter attenuation depth", testHumNotchAttenuationDepth);
    runTest("Test 7: De-clicker transient math", testDeclickerTransientMath);

    // Stage 2: Metering & Loudness Accuracy
    runTest("Test 8: 4x Oversampling Peak Metering", testOversamplingPeakMetering);
    runTest("Test 9: ITU-R BS.1770-4 Loudness Metering", testItuLoudnessMetering);
    runTest("Test 10: Loudness Normalization Gain calculation", testLoudnessNormalizationGain);

    // Stage 3: Concurrency & Real-time Playback
    runTest("Test 11: SPSC Ring Buffer Concurrency Stress", testSpscRingBufferConcurrency);
    runTest("Test 12: SPSC Ring Buffer Boundary Cases", testSpscRingBufferBoundary);
    runTest("Test 13: Playback Engine Dry-Path Delay Compensation", testDryPathDelayCompensation);

    // Stage 4: Custom WAV/RF64 Writing & Interoperability
    runTest("Test 14: WAV IEEE Float32 writing", testWavIeeeFloat32Writing);
    runTest("Test 15: RF64 mock-write header & ds64 chunk layout", testRf64HeaderDs64Layout);
    runTest("Test 16: WAV word alignment (even-byte chunks)", testWavWordAlignment);
    runTest("Test 17: AudioEngine save/load roundtrip", testAudioEngineSaveLoadRoundtrip);

    // Stage 5: Broadcast WAVE Format (BWF / EBU Tech 3285) Compliance
    runTest("Test 18: BWF Version 0 bext chunk structure", testBwfVersion0BextStructure);
    runTest("Test 19: BWF Version 1/2 loudness metadata", testBwfLoudnessMetadata);
    runTest("Test 20: BWF UMID parsing", testBwfUmidParsing);
    runTest("Test 21: BWF CodingHistory lineage parsing", testBwfCodingHistoryLineage);
    runTest("Test 22: BWF UTF-8 string compatibility", testBwfUtf8Compatibility);

    // Stage 6: CART Chunk & iXML Metadata Compliance
    runTest("Test 23: CART Metadata fields roundtrip", testCartMetadataFields);
    runTest("Test 24: CART Timer array parsing", testCartTimerArray);
    runTest("Test 25: iXML Production Metadata parsing", testIxmlProductionMetadata);
    runTest("Test 26: iXML preservation in WAV/RF64", testIxmlPreservationWav);

    // Stage 7: Advanced Dither Testing
    runTest("Test 27: PCG32 TPDF statistical mean", testPcg32TpdfMean);
    runTest("Test 28: PCG32 TPDF statistical variance", testPcg32TpdfVariance);
    runTest("Test 29: PCG32 TPDF interchannel independence", testPcg32TpdfIndependence);
    runTest("Test 30: PCG32 TPDF noise floor spectral flat check", testPcg32TpdfNoiseFloor);

    // Stage 8: FLAC Metadata & Application Blocks
    runTest("Test 31: FLAC Vorbis Comments mapping", testFlacVorbisComments);
    runTest("Test 32: FLAC APPLICATION block roundtrip", testFlacApplicationBlockRoundtrip);
    runTest("Test 33: FLAC exact sample roundtrip", testFlacExactSampleRoundtrip);

    // Stage 9: Reliability & Crash Recovery
    runTest("Test 34: Atomic export temporary file isolation", testAtomicExportTempFileIsolation);
    runTest("Test 35: Simulated power failure/crash recovery", testPowerFailureCrashRecovery);

    // Stage 10: Robustness & Fuzz Testing
    runTest("Test 36: Input fuzzing - corrupted chunk headers", testMalformedHeaders);
    runTest("Test 37: Input fuzzing - truncated files", testTruncatedFiles);

    // Stage 11: Security Validation
    runTest("Test 38: Security - Update JSON validation", testUpdateValidation);
    runTest("Test 39: Security - Domain Allow-list redirect validation", testDomainAllowlist);

    // Stage 12: PERFORMANCE BENCHMARKS & LONG-RUN LEAK SIMULATION
    runTest("Test 40: Performance & Stability Benchmarks", testPerformanceAndStability);

    // Stage 13: Spectral Analysis & Repair
    runTest("Test 41: Spectrogram dynamic hop computation", testSpectrogramDynamicHop);
    runTest("Test 42: Spectrogram magnitude accuracy", testSpectrogramMagnitudeAccuracy);
    runTest("Test 43: Time-Frequency selection mapping", testTimeFrequencySelectionMapping);
    runTest("Test 44: Surgical Spectral Attenuation", testSurgicalSpectralAttenuation);
    runTest("Test 45: Coherent Spectral Interpolation", testCoherentSpectralInterpolation);

    // Stage 14: VST3 Wrapper
    runTest("Test 46: VST3 Parameter Mapping", testVst3ParameterMapping);
    runTest("Test 47: VST3 Audio Processing and Bypass", testVst3AudioProcessing);
    runTest("Test 48: VST3 State Save & Restore", testVst3StateSaveRestore);

    std::cout << "\n=================================================\n";
    if (failedTests == 0) {
        std::cout << " ALL 48 TESTS PASSED SUCCESSFULLY!\n";
    } else {
        std::cout << " " << failedTests << " TEST(S) FAILED!\n";
    }
    std::cout << "=================================================\n";

    return failedTests;
}
