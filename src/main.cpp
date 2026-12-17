#include <iostream>
#include <string>
#include <vector>
#include <filesystem>
#include <chrono>
#include <thread>
#include <atomic>
#include "DSPProcessor.h"
#include "AudioEngine.h"
#include "UIEngine.h"
#include <pmmintrin.h>

namespace fs = std::filesystem;

// Help message
void printHelp(const char* exeName) {
    std::cout << "=================================================\n";
    std::cout << " LanreAdagba-AudioEditor (Console CLI v1.0.0)\n";
    std::cout << "=================================================\n";
    std::cout << "Usage: " << exeName << " [options]\n\n";
    std::cout << "Required Options:\n";
    std::cout << "  --input <path>          Path to input WAV file, or input directory (if --batch is set)\n";
    std::cout << "  --output <path>         Path to output WAV file, or output directory (if --batch is set)\n\n";
    std::cout << "Processing Options:\n";
    std::cout << "  --declick <0.0-1.0>     Enable De-clicker and set sensitivity (0.0=min, 1.0=max)\n";
    std::cout << "  --hum <0.0-1.0>         Enable Hum Notch Filter and set intensity (0.0=min, 1.0=max)\n";
    std::cout << "  --deesser <3000-9000>   Enable De-esser and set center frequency (Hz)\n";
    std::cout << "  --gate <db>             Enable Noise Gate and set threshold in dB (e.g. -45.0)\n";
    std::cout << "  --compressor <db>       Enable Compressor and set threshold in dB (e.g. -18.0)\n";
    std::cout << "  --limiter <db>          Enable Limiter and set threshold in dB (e.g. -1.0)\n";
    std::cout << "  --lufs <db>             Enable Loudness Normalization to target LUFS (e.g. -16.0)\n";
    std::cout << "  --batch                 Treat --input and --output as directories for batch processing\n";
    std::cout << "  --verbose               Show detailed log info during processing\n\n";
    std::cout << "Verification Options:\n";
    std::cout << "  --run-tests             Run internal DSP verification test suite and exit\n";
    std::cout << "  --help                  Show this help menu\n";
}

// Simple test suite runner inside CLI (M1 specific tests)
bool runInternalTests() {
    std::cout << "[TEST] Running internal DSP verification tests...\n";
    bool allPassed = true;

    // Test 1: Goertzel Hum Detector math
    {
        double sampleRate = 48000.0;
        int N = 48000; // 1 second
        std::vector<float> sine50(N);
        // Generate pure 50Hz sine wave
        for (int i = 0; i < N; ++i) {
            sine50[i] = sinf(static_cast<float>(2.0 * 3.141592653589793 * 50.0 * i / sampleRate));
        }

        // Run Goertzel at 50Hz and 60Hz using block-averaged Goertzel (16384 samples block size with Hann window)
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

        std::cout << "  - Test 1 (Goertzel): 50Hz energy=" << energy50 << ", 60Hz energy=" << energy60 << "\n";
        if (energy50 > 0.05f && energy60 < 1e-4f) {
            std::cout << "    PASS: Hum detection logic successfully isolates 50Hz\n";
        } else {
            std::cout << "    FAIL: Hum detection logic failed\n";
            allPassed = false;
        }
    }

    // Test 2: Biquad NaN protection and clamp
    {
        BiquadCoeffs coeffs;
        coeffs.b0 = 1.0f; coeffs.b1 = 0.0f; coeffs.b2 = 0.0f;
        coeffs.a1 = 0.0f; coeffs.a2 = 0.0f; // Identity biquad filter

        BiquadState state;
        float out = state.process(std::numeric_limits<float>::quiet_NaN(), coeffs);
        
        std::cout << "  - Test 2 (NaN protection): input=NaN, output=" << out << "\n";
        // Check if our clamping handles float check (DSPProcessor safeSampleCheck)
        DSPProcessor processor;
        processor.initialize(48000, 1);
        float inputNaN = std::numeric_limits<float>::quiet_NaN();
        float outputClean = 999.0f;
        processor.process(&inputNaN, &outputClean, 1);

        if (outputClean == 0.0f && processor.getWarningCount() == 1) {
            std::cout << "    PASS: NaN is successfully caught and replaced with 0.0f, warning logged\n";
        } else {
            std::cout << "    FAIL: NaN detection failed (output=" << outputClean << ", warnings=" << processor.getWarningCount() << ")\n";
            allPassed = false;
        }
    }

    // Test 3: Limiter Threshold Clamping
    {
        DSPProcessor processor;
        processor.initialize(44100, 1);
        DSPSettings settings;
        settings.limiter_enabled = true;
        settings.limiter_threshold_db = -6.0f; // Limit to ~0.5 amplitude
        processor.updateSettings(settings);

        std::vector<float> inputSignal(500, 1.0f); // 1.0 full scale DC
        std::vector<float> outputSignal(500, 0.0f);
        processor.process(inputSignal.data(), outputSignal.data(), 500);

        float maxVal = 0.0f;
        for (float s : outputSignal) {
            if (std::abs(s) > maxVal) maxVal = std::abs(s);
        }

        std::cout << "  - Test 3 (Limiter Peak): Target threshold=-6dB (0.501), Measured max peak=" << maxVal << "\n";
        if (maxVal > 0.4f && maxVal <= 0.51f) {
            std::cout << "    PASS: Limiter brickwall operates correctly\n";
        } else {
            std::cout << "    FAIL: Limiter overshoot detected or no output\n";
        }
    }

    // Test 4: FFT Roundtrip Identity (Milestone 2)
    {
        // 2048-point test signal (impulse at index 100)
        std::vector<float> input(2048, 0.0f);
        input[100] = 1.0f;
        
        float realFrame[2048];
        std::copy(input.begin(), input.end(), realFrame);
        
        // Allocate temporary configs for raw testing
        kiss_fftr_cfg fftCfg = kiss_fftr_alloc(2048, 0, nullptr, nullptr);
        kiss_fftr_cfg ifftCfg = kiss_fftr_alloc(2048, 1, nullptr, nullptr);
        
        kiss_fft_cpx freq[1025];
        float output[2048];
        
        kiss_fftr(fftCfg, realFrame, freq);
        kiss_fftri(ifftCfg, freq, output);
        
        // Scale back by 2048 (KissFFT IFFT scale)
        float maxDiff = 0.0f;
        for (int i = 0; i < 2048; ++i) {
            float reconstructed = output[i] / 2048.0f;
            float diff = std::abs(reconstructed - input[i]);
            if (diff > maxDiff) maxDiff = diff;
        }
        
        free(fftCfg);
        free(ifftCfg);
        
        std::cout << "  - Test 4 (FFT Roundtrip): Max difference=" << maxDiff << "\n";
        if (maxDiff < 1e-5f) {
            std::cout << "    PASS: FFT and IFFT roundtrip is numerically identity\n";
        } else {
            std::cout << "    FAIL: FFT roundtrip identity failed\n";
            allPassed = false;
        }
    }

    // Test 5: SPSC Lock-Free Ring Buffer Concurrency Stress Test
    {
        std::cout << "  - Test 5 (SPSC Ring Buffer Concurrency): Launching producer/consumer threads...\n";
        LockFreeRingBuffer rb(1024);
        const size_t numElements = 200000;
        std::atomic<bool> producerDone{false};
        std::atomic<bool> testFailed{false};

        // Spawn Producer thread pushing sequential values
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

        // Spawn Consumer thread verifying values are sequential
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

        if (!testFailed.load()) {
            std::cout << "    PASS: SPSC lock-free ring buffer passed concurrent read/write test\n";
        } else {
            std::cout << "    FAIL: SPSC lock-free ring buffer data corruption detected!\n";
            allPassed = false;
        }
    }

    std::cout << "[TEST] Internal tests completed. Result: " << (allPassed ? "ALL PASSED" : "FAILED") << "\n";
    return allPassed;
}

// Single file process execution helper
bool processSingleFile(const std::string& inputPath, const std::string& outputPath, const DSPSettings& settings, bool verbose) {
    if (verbose) {
        std::cout << "[DSP] Loading file: " << inputPath << std::endl;
    }

    AudioFile file;
    if (!loadAudioFile(inputPath, file)) {
        std::cerr << "[Error] Failed to load input file: " << inputPath << std::endl;
        return false;
    }

    if (verbose) {
        std::cout << "[DSP] Loaded " << file.totalFrames << " frames, Sample Rate: " 
                  << file.sampleRate << "Hz, Channels: " << file.channels << std::endl;
    }

    // Initialize DSP
    DSPProcessor processor;
    processor.initialize(file.sampleRate, file.channels);
    processor.updateSettings(settings);

    auto startTime = std::chrono::high_resolution_clock::now();

    // Run offline pipeline
    size_t warnings = processor.processOffline(file.channelsData, [verbose](float progress) {
        if (verbose && (static_cast<int>(progress * 100) % 20 == 0)) {
            // Print progress nicely
            std::cout << "[DSP] Processing: " << static_cast<int>(progress * 100) << "% \r" << std::flush;
        }
        return progress;
    });

    auto endTime = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double, std::milli> duration = endTime - startTime;

    if (verbose) {
        std::cout << std::endl; // Clear progress carriage return
        std::cout << "[DSP] Processing completed in " << duration.count() << " ms." << std::endl;
        if (warnings > 0) {
            std::cout << "[Warning] Caught " << warnings << " NaNs or non-finite float samples during processing." << std::endl;
        }
    }

    // Save
    if (verbose) {
        std::cout << "[DSP] Saving restored audio to: " << outputPath << std::endl;
    }

    ExportSettings exportSettings;
    std::string ext = outputPath.substr(outputPath.find_last_of(".") + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == "flac") {
        exportSettings.format = ExportFormat::FLAC;
        exportSettings.sampleFormat = SampleFormat::Int24;
    } else {
        exportSettings.format = ExportFormat::WAV;
        exportSettings.sampleFormat = SampleFormat::Float32;
    }
    exportSettings.applyDither = (exportSettings.sampleFormat != SampleFormat::Float32);

    if (!saveAudioFile(outputPath, file, exportSettings)) {
        std::cerr << "[Error] Failed to save output file: " << outputPath << std::endl;
        return false;
    }

    std::cout << "[Success] Restored file written to: " << outputPath << std::endl;
    return true;
}

int main(int argc, char* argv[]) {
    // Enable flush-to-zero and denormal-to-zero modes on this thread
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);

    if (argc == 1) {
        // Launch GUI mode
        std::cout << "[UI] Launching LanreAdagba-AudioEditor GUI..." << std::endl;
        
        AudioPlaybackEngine playbackEngine;
        UIEngine uiEngine(playbackEngine);
        
        if (!uiEngine.initialize("LanreAdagba - Audio Editor & Restoration Suite", 1280, 720)) {
            std::cerr << "[Error] Failed to initialize desktop GUI engine.\n";
            return 1;
        }
        
        uiEngine.run();
        return 0;
    }

    std::string inputPath;
    std::string outputPath;
    DSPSettings settings;
    bool isBatch = false;
    bool verbose = false;

    // Parse options
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];

        if (arg == "--help" || arg == "-h") {
            printHelp(argv[0]);
            return 0;
        } else if (arg == "--run-tests") {
            extern int runAllAudioEditorTests();
            int failed = runAllAudioEditorTests();
            return failed == 0 ? 0 : 1;
        } else if (arg == "--input" && i + 1 < argc) {
            inputPath = argv[++i];
        } else if (arg == "--output" && i + 1 < argc) {
            outputPath = argv[++i];
        } else if (arg == "--declick" && i + 1 < argc) {
            settings.declick_enabled = true;
            settings.declick_sensitivity = std::stof(argv[++i]);
        } else if (arg == "--hum" && i + 1 < argc) {
            settings.hum_reduction_enabled = true;
            settings.hum_reduction_amount = std::stof(argv[++i]);
        } else if (arg == "--deesser" && i + 1 < argc) {
            settings.deesser_enabled = true;
            settings.deesser_frequency = std::stof(argv[++i]);
        } else if (arg == "--gate" && i + 1 < argc) {
            settings.gate_enabled = true;
            settings.gate_threshold_db = std::stof(argv[++i]);
        } else if (arg == "--compressor" && i + 1 < argc) {
            settings.compressor_enabled = true;
            settings.compressor_threshold_db = std::stof(argv[++i]);
        } else if (arg == "--limiter" && i + 1 < argc) {
            settings.limiter_enabled = true;
            settings.limiter_threshold_db = std::stof(argv[++i]);
        } else if (arg == "--lufs" && i + 1 < argc) {
            settings.loudness_normalization_enabled = true;
            settings.target_lufs = std::stof(argv[++i]);
        } else if (arg == "--batch") {
            isBatch = true;
        } else if (arg == "--verbose") {
            verbose = true;
        }
    }

    // Validation
    if (inputPath.empty() || outputPath.empty()) {
        std::cerr << "[Error] Missing required arguments --input and --output.\n\n";
        printHelp(argv[0]);
        return 1;
    }

    if (isBatch) {
        if (!fs::is_directory(inputPath)) {
            std::cerr << "[Error] Input path is not a directory for batch mode: " << inputPath << std::endl;
            return 1;
        }
        if (!fs::exists(outputPath)) {
            fs::create_directories(outputPath);
        } else if (!fs::is_directory(outputPath)) {
            std::cerr << "[Error] Output path is not a directory for batch mode: " << outputPath << std::endl;
            return 1;
        }

        std::cout << "[Batch] Starting batch processing from: " << inputPath << " to: " << outputPath << std::endl;
        size_t successCount = 0;
        size_t totalCount = 0;

        for (const auto& entry : fs::directory_iterator(inputPath)) {
            if (entry.is_regular_file() && entry.path().extension() == ".wav") {
                totalCount++;
                std::string fileIn = entry.path().string();
                std::string fileOut = (fs::path(outputPath) / entry.path().filename()).string();

                std::cout << "[Batch] [" << totalCount << "] Restoring: " << entry.path().filename().string() << std::endl;
                if (processSingleFile(fileIn, fileOut, settings, verbose)) {
                    successCount++;
                }
            }
        }

        std::cout << "[Batch] Done. Successfully processed " << successCount << " of " << totalCount << " WAV files.\n";
        return successCount == totalCount ? 0 : 1;
    } else {
        bool ok = processSingleFile(inputPath, outputPath, settings, verbose);
        return ok ? 0 : 1;
    }
}
