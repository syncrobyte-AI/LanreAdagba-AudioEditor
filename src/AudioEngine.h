#pragma once

#include <vector>
#include <string>
#include <memory>
#include <atomic>
#include <thread>
#include <mutex>
#include <array>
#include <functional>
#include "DSPProcessor.h"
#include "LockFreeRingBuffer.h"

enum class ExportFormat { WAV, FLAC };
enum class SampleFormat { Int16, Int24, Float32 };

struct ExportSettings {
    ExportFormat format = ExportFormat::WAV;
    SampleFormat sampleFormat = SampleFormat::Int16;
    unsigned int sampleRate = 0; // 0 = Original
    bool applyDither = false;
    bool applyLoudnessNorm = false;
    float targetLufs = -16.0f;
    std::atomic<bool>* cancelRequested = nullptr;
    std::function<void(float)> progressCallback = nullptr;
};

struct RiffChunk {
    std::array<char, 4> id; // raw chunk ID
    std::vector<uint8_t> data;
};

struct AudioFile {
    std::vector<std::vector<float>> channelsData; // De-interleaved float data
    unsigned int sampleRate = 48000;
    unsigned int channels = 2;
    size_t totalFrames = 0;
    std::vector<RiffChunk> metadataChunks; // Preserved metadata chunks
};

struct LevelMetrics {
    float peakLeftDb = -90.0f;
    float peakRightDb = -90.0f;
    float rmsLeftDb = -90.0f;
    float rmsRightDb = -90.0f;
};

// High-fidelity file loading and saving (WAV, FLAC, MP3 via miniaudio)
bool loadAudioFile(const std::string& filepath, AudioFile& audioFile);
bool saveAudioFile(const std::string& filepath, const AudioFile& audioFile, const ExportSettings& settings);

class AudioPlaybackEngine {
public:
    AudioPlaybackEngine();
    ~AudioPlaybackEngine();

    // Device Management
    struct DeviceInfo {
        std::string id;
        std::string name;
        bool isDefault = false;
    };
    std::vector<DeviceInfo> getPlaybackDevices();
    bool setPlaybackDevice(const std::string& deviceId);

    // File Management
    bool loadFile(const std::string& filepath);
    void unloadFile();
    bool hasFile() const { return m_fileLoaded.load(); }
    const AudioFile& getLoadedFile() const { return m_audioFile; }

    // Playback Control
    void play();
    void pause();
    void stop();
    void seekToFrame(size_t frameIndex);
    
    // Status Query
    bool isPlaying() const { return m_isPlaying.load(); }
    size_t getCurrentFrame() const { return m_currentPlayFrame.load(); }
    size_t getTotalFrames() const { return m_totalFrames.load(); }
    double getDuration() const;
    double getCurrentTime() const;

    // Real-time Settings
    void setVolume(float volume);
    float getVolume() const { return m_volume.load(); }
    
    void setBypassDSP(bool bypass);
    bool isDSPBypassed() const { return m_bypassDSP.load(); }

    void setLooping(bool loop);
    bool isLooping() const { return m_loop.load(); }

    // Real-time Metering
    LevelMetrics getLevelMetrics() const;

    // DSP Access
    DSPProcessor& getDSP() { return m_dsp; }

    // Miniaudio callback helper (must be public, but should only be called by the system)
    void audioCallback(void* pOutput, const void* pInput, unsigned int frameCount);
    void deviceNotification(const void* pNotification); // Parameter is cast to const ma_device_notification* inside cpp

private:
    void refillBufferLoop();
    bool initDevice();
    void uninitDevice();
    bool initResampler(unsigned int inputRate, unsigned int outputRate);
    void uninitResampler();

    // Audio file and state
    AudioFile m_audioFile;
    std::atomic<bool> m_fileLoaded{false};
    std::atomic<size_t> m_currentPlayFrame{0};
    std::atomic<size_t> m_readFrame{0};
    std::atomic<size_t> m_totalFrames{0};
    unsigned int m_fileSampleRate = 48000;
    unsigned int m_fileChannels = 2;

    // Playback state
    std::atomic<bool> m_isPlaying{false};
    std::atomic<bool> m_loop{false};
    std::atomic<float> m_volume{1.0f};
    std::atomic<bool> m_bypassDSP{false};

    // Threading for ring buffer refilling
    std::unique_ptr<LockFreeRingBuffer> m_ringBuffer;
    std::atomic<bool> m_runRefillThread{false};
    std::thread m_refillThread;
    std::mutex m_playbackMutex;

    // DSP Processor
    DSPProcessor m_dsp;

    // Real-time metrics
    std::atomic<float> m_peakLeft{0.0f};
    std::atomic<float> m_peakRight{0.0f};
    std::atomic<float> m_rmsLeft{0.0f};
    std::atomic<float> m_rmsRight{0.0f};

    // Miniaudio handles (stored as void* to keep miniaudio.h out of public header)
    void* m_device = nullptr;     // points to ma_device
    void* m_resampler = nullptr;  // points to ma_resampler
    std::atomic<bool> m_resamplerInitialized{false};
    std::atomic<unsigned int> m_deviceSampleRate{48000};
    std::atomic<unsigned int> m_deviceChannels{2};
    std::string m_activeDeviceId;

    // A/B Dry path delay buffer for delay compensation
    std::vector<float> m_dryDelayBuffer;
    size_t m_dryDelayWriteIdx = 0;
};
