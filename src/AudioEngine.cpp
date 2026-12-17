#pragma warning(push, 0)
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio/miniaudio.h"
#pragma warning(pop)

#include "AudioEngine.h"
#include <iostream>
#include <sstream>
#include <algorithm>
#include <cmath>
#include <chrono>

// --- Static callback routers for miniaudio ---

static void maPlaybackCallback(ma_device* pDevice, void* pOutput, const void* pInput, ma_uint32 frameCount) {
    AudioPlaybackEngine* engine = static_cast<AudioPlaybackEngine*>(pDevice->pUserData);
    if (engine) {
        engine->audioCallback(pOutput, pInput, frameCount);
    }
}

static void maNotificationCallback(const ma_device_notification* pNotification) {
    if (pNotification && pNotification->pDevice) {
        AudioPlaybackEngine* engine = static_cast<AudioPlaybackEngine*>(pNotification->pDevice->pUserData);
        if (engine) {
            engine->deviceNotification(pNotification);
        }
    }
}

// --- Hex Serialization Helpers for Device IDs ---

static std::string deviceIdToHex(const ma_device_id& id) {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&id);
    std::string hex;
    hex.reserve(sizeof(ma_device_id) * 2);
    const char hexChars[] = "0123456789ABCDEF";
    for (size_t i = 0; i < sizeof(ma_device_id); ++i) {
        hex.push_back(hexChars[(bytes[i] >> 4) & 0x0F]);
        hex.push_back(hexChars[bytes[i] & 0x0F]);
    }
    return hex;
}

static bool hexToDeviceId(const std::string& hex, ma_device_id& id) {
    if (hex.length() != sizeof(ma_device_id) * 2) return false;
    uint8_t* bytes = reinterpret_cast<uint8_t*>(&id);
    for (size_t i = 0; i < sizeof(ma_device_id); ++i) {
        char c1 = hex[i * 2];
        char c2 = hex[i * 2 + 1];
        auto hexVal = [](char c) -> uint8_t {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return 0;
        };
        bytes[i] = (hexVal(c1) << 4) | hexVal(c2);
    }
    return true;
}

#include <fstream>
#include <cstring>
#include <random>
#include <filesystem>
#include <FLAC/stream_encoder.h>
#include <FLAC/metadata.h>

// --- Helper structures for PCG32 generator ---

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

// --- RIFF Metadata Chunk Helpers ---

static void parseWavMetadata(const std::string& filepath, std::vector<RiffChunk>& chunks) {
    std::ifstream file(filepath, std::ios::binary);
    if (!file.is_open()) return;

    char header[12];
    if (!file.read(header, 12)) return;

    if ((std::memcmp(header, "RIFF", 4) != 0 && std::memcmp(header, "RF64", 4) != 0) || std::memcmp(header + 8, "WAVE", 4) != 0) {
        return;
    }

    chunks.clear();

    while (file) {
        char chunkId[4];
        if (!file.read(chunkId, 4)) break;

        uint32_t chunkSize;
        if (!file.read(reinterpret_cast<char*>(&chunkSize), 4)) break;

        std::streampos nextChunkPos = file.tellg() + static_cast<std::streamoff>(chunkSize);
        if (chunkSize % 2 != 0) {
            nextChunkPos += 1;
        }

        if (std::memcmp(chunkId, "fmt ", 4) != 0 && 
            std::memcmp(chunkId, "data", 4) != 0 && 
            std::memcmp(chunkId, "fact", 4) != 0 && 
            std::memcmp(chunkId, "ds64", 4) != 0) {
            RiffChunk chunk;
            std::memcpy(chunk.id.data(), chunkId, 4);
            chunk.data.resize(chunkSize);
            if (chunkSize > 0) {
                file.read(reinterpret_cast<char*>(chunk.data.data()), chunkSize);
            }
            chunks.push_back(std::move(chunk));
        }

        file.seekg(nextChunkPos);
    }
}

static void parseFlacMetadata(const std::string& filepath, std::vector<RiffChunk>& chunks) {
    FLAC__Metadata_SimpleIterator* iterator = FLAC__metadata_simple_iterator_new();
    if (!iterator) return;

    if (!FLAC__metadata_simple_iterator_init(iterator, filepath.c_str(), true, false)) {
        FLAC__metadata_simple_iterator_delete(iterator);
        return;
    }

    chunks.clear();

    do {
        FLAC__MetadataType type = FLAC__metadata_simple_iterator_get_block_type(iterator);
        if (type == FLAC__METADATA_TYPE_APPLICATION) {
            FLAC__StreamMetadata* block = FLAC__metadata_simple_iterator_get_block(iterator);
            if (block) {
                RiffChunk chunk;
                std::memcpy(chunk.id.data(), block->data.application.id, 4);
                unsigned int len = block->length >= 4 ? block->length - 4 : 0;
                chunk.data.resize(len);
                if (len > 0 && block->data.application.data) {
                    std::memcpy(chunk.data.data(), block->data.application.data, len);
                }
                chunks.push_back(std::move(chunk));
                FLAC__metadata_object_delete(block);
            }
        } else if (type == FLAC__METADATA_TYPE_VORBIS_COMMENT) {
            FLAC__StreamMetadata* block = FLAC__metadata_simple_iterator_get_block(iterator);
            if (block) {
                for (unsigned int i = 0; i < block->data.vorbis_comment.num_comments; ++i) {
                    FLAC__StreamMetadata_VorbisComment_Entry entry = block->data.vorbis_comment.comments[i];
                    std::string commentStr(reinterpret_cast<const char*>(entry.entry), entry.length);
                    size_t eq = commentStr.find('=');
                    if (eq != std::string::npos) {
                        std::string key = commentStr.substr(0, eq);
                        std::string val = commentStr.substr(eq + 1);
                        std::string riffTag;
                        if (key == "ARTIST") riffTag = "IART";
                        else if (key == "TITLE") riffTag = "INAM";
                        else if (key == "DATE") riffTag = "ICRD";
                        else if (key == "COMMENT") riffTag = "ICMT";

                        if (!riffTag.empty()) {
                            RiffChunk chunk;
                            std::memcpy(chunk.id.data(), riffTag.c_str(), 4);
                            chunk.data.assign(val.begin(), val.end());
                            chunks.push_back(std::move(chunk));
                        }
                    }
                }
                FLAC__metadata_object_delete(block);
            }
        }
    } while (FLAC__metadata_simple_iterator_next(iterator));

    FLAC__metadata_simple_iterator_delete(iterator);
}

static void parseListInfoChunk(const std::vector<uint8_t>& chunkData, std::vector<std::pair<std::string, std::string>>& tags) {
    if (chunkData.size() < 4) return;
    if (std::memcmp(chunkData.data(), "INFO", 4) != 0) return;

    size_t offset = 4;
    while (offset + 8 <= chunkData.size()) {
        char subId[4];
        std::memcpy(subId, chunkData.data() + offset, 4);
        uint32_t subSize;
        std::memcpy(&subSize, chunkData.data() + offset + 4, 4);

        if (offset + 8 + subSize > chunkData.size()) break;

        std::string val(reinterpret_cast<const char*>(chunkData.data() + offset + 8), subSize);
        while (!val.empty() && (val.back() == '\0' || val.back() == ' ' || val.back() == '\r' || val.back() == '\n')) {
            val.pop_back();
        }

        std::string key = std::string(subId, 4);
        if (key == "INAM") tags.push_back({ "TITLE", val });
        else if (key == "IART") tags.push_back({ "ARTIST", val });
        else if (key == "ICOP") tags.push_back({ "COPYRIGHT", val });
        else if (key == "ICRD") tags.push_back({ "DATE", val });
        else if (key == "IGNR") tags.push_back({ "GENRE", val });
        else if (key == "ICMT") tags.push_back({ "COMMENT", val });

        offset += 8 + subSize;
        if (subSize % 2 != 0) {
            offset += 1;
        }
    }
}

static void parseBextChunk(const std::vector<uint8_t>& chunkData, std::vector<std::pair<std::string, std::string>>& tags) {
    if (chunkData.size() < 602) return;

    std::string desc(reinterpret_cast<const char*>(chunkData.data()), 256);
    while (!desc.empty() && (desc.back() == '\0' || desc.back() == ' ')) desc.pop_back();
    if (!desc.empty()) tags.push_back({ "DESCRIPTION", desc });

    std::string originator(reinterpret_cast<const char*>(chunkData.data() + 256), 32);
    while (!originator.empty() && (originator.back() == '\0' || originator.back() == ' ')) originator.pop_back();
    if (!originator.empty()) tags.push_back({ "ARTIST", originator });

    std::string date(reinterpret_cast<const char*>(chunkData.data() + 256 + 32 + 32), 10);
    while (!date.empty() && (date.back() == '\0' || date.back() == ' ')) date.pop_back();
    if (!date.empty()) tags.push_back({ "DATE", date });

    if (chunkData.size() > 602) {
        std::string history(reinterpret_cast<const char*>(chunkData.data() + 602), chunkData.size() - 602);
        while (!history.empty() && (history.back() == '\0' || history.back() == ' ')) history.pop_back();
        if (!history.empty()) tags.push_back({ "COMMENT", history });
    }
}

void updateBextCodingHistory(RiffChunk& chunk) {
    if (std::memcmp(chunk.id.data(), "bext", 4) != 0) return;
    if (chunk.data.size() < 602) return; // 602-byte safety bounds check

    std::string history;
    if (chunk.data.size() > 602) {
        history = std::string(reinterpret_cast<const char*>(chunk.data.data() + 602), chunk.data.size() - 602);
    }

    std::string newStep = "RestorationApplied=Declick,HumNotch,Deesser,Gate,Compressor,LoudnessNormalizer,Limiter\r\n";
    history += newStep;

    chunk.data.resize(602 + history.size());
    std::memcpy(chunk.data.data() + 602, history.data(), history.size());
}

// --- Sample Rate Conversion Helper ---

static bool resampleAudioFileInMemory(const AudioFile& input, AudioFile& output, unsigned int targetRate) {
    if (input.sampleRate == targetRate) {
        output = input;
        return true;
    }

    output.sampleRate = targetRate;
    output.channels = input.channels;
    output.metadataChunks = input.metadataChunks;

    ma_resampler_config config = ma_resampler_config_init(
        ma_format_f32,
        input.channels,
        input.sampleRate,
        targetRate,
        ma_resample_algorithm_linear
    );

    ma_resampler resampler;
    ma_result result = ma_resampler_init(&config, NULL, &resampler);
    if (result != MA_SUCCESS) {
        std::cerr << "[Resampler] Failed to initialize resampler (Error: " << result << ")" << std::endl;
        return false;
    }

    size_t inFrames = input.totalFrames;
    std::vector<float> inInterleaved(inFrames * input.channels);
    for (size_t frame = 0; frame < inFrames; ++frame) {
        for (unsigned int ch = 0; ch < input.channels; ++ch) {
            inInterleaved[frame * input.channels + ch] = input.channelsData[ch][frame];
        }
    }

    ma_uint64 outFrames = 0;
    ma_resampler_get_expected_output_frame_count(&resampler, inFrames, &outFrames);
    std::vector<float> outInterleaved(outFrames * input.channels);

    ma_uint64 framesIn = inFrames;
    ma_uint64 framesOut = outFrames;
    result = ma_resampler_process_pcm_frames(&resampler, inInterleaved.data(), &framesIn, outInterleaved.data(), &framesOut);
    ma_resampler_uninit(&resampler, NULL);

    if (result != MA_SUCCESS) {
        std::cerr << "[Resampler] Processing failed (Error: " << result << ")" << std::endl;
        return false;
    }

    output.totalFrames = static_cast<size_t>(framesOut);
    output.channelsData.assign(input.channels, std::vector<float>(output.totalFrames));
    for (size_t frame = 0; frame < output.totalFrames; ++frame) {
        for (unsigned int ch = 0; ch < input.channels; ++ch) {
            output.channelsData[ch][frame] = outInterleaved[frame * input.channels + ch];
        }
    }

    return true;
}

// --- Custom WAV/RF64 Writer ---

static bool saveWavFileCustom(const std::string& filepath, const AudioFile& audioFile, const ExportSettings& settings) {
    unsigned int channels = audioFile.channels;
    size_t totalFrames = audioFile.totalFrames;
    unsigned int sampleRate = settings.sampleRate > 0 ? settings.sampleRate : audioFile.sampleRate;

    unsigned int bytesPerSample = 2;
    if (settings.sampleFormat == SampleFormat::Int24) bytesPerSample = 3;
    else if (settings.sampleFormat == SampleFormat::Float32) bytesPerSample = 4;

    uint64_t pcmDataSize = static_cast<uint64_t>(totalFrames) * channels * bytesPerSample;

    // Apply coding history updates to bext chunk if present
    std::vector<RiffChunk> processedChunks = audioFile.metadataChunks;
    for (auto& chunk : processedChunks) {
        if (std::memcmp(chunk.id.data(), "bext", 4) == 0) {
            updateBextCodingHistory(chunk);
        }
    }

    uint64_t metadataSize = 0;
    for (const auto& chunk : processedChunks) {
        metadataSize += 8 + chunk.data.size() + (chunk.data.size() % 2);
    }

    uint64_t sizeEstimate = 12 + 24 + 8 + pcmDataSize + metadataSize;
    if (settings.sampleFormat == SampleFormat::Float32) {
        sizeEstimate += 12; // fact chunk
    }

    bool useRF64 = (sizeEstimate > 3800000000ULL);

    std::ofstream file(filepath, std::ios::binary);
    if (!file.is_open()) return false;

    if (useRF64) {
        file.write("RF64", 4);
        uint32_t dummySize = 0xFFFFFFFF;
        file.write(reinterpret_cast<const char*>(&dummySize), 4);
        file.write("WAVE", 4);

        file.write("ds64", 4);
        uint32_t dsSize = 28;
        file.write(reinterpret_cast<const char*>(&dsSize), 4);

        uint64_t riffSizeVal = 12 + 36 + 24 + 8 + pcmDataSize + metadataSize - 8;
        if (settings.sampleFormat == SampleFormat::Float32) {
            riffSizeVal += 12;
        }

        uint64_t dataSizeVal = pcmDataSize;
        uint64_t sampleCountVal = totalFrames * channels;
        uint32_t tableLen = 0;

        file.write(reinterpret_cast<const char*>(&riffSizeVal), 8);
        file.write(reinterpret_cast<const char*>(&dataSizeVal), 8);
        file.write(reinterpret_cast<const char*>(&sampleCountVal), 8);
        file.write(reinterpret_cast<const char*>(&tableLen), 4);
    } else {
        file.write("RIFF", 4);
        uint32_t dummySize = 0;
        file.write(reinterpret_cast<const char*>(&dummySize), 4);
        file.write("WAVE", 4);
    }

    file.write("fmt ", 4);
    uint32_t fmtSize = 16;
    file.write(reinterpret_cast<const char*>(&fmtSize), 4);

    uint16_t formatTag = 1; // WAVE_FORMAT_PCM
    if (settings.sampleFormat == SampleFormat::Float32) {
        formatTag = 3; // WAVE_FORMAT_IEEE_FLOAT
    }

    uint16_t numChannels = static_cast<uint16_t>(channels);
    uint32_t sRate = sampleRate;
    uint32_t byteRate = sRate * channels * bytesPerSample;
    uint16_t blockAlign = static_cast<uint16_t>(channels * bytesPerSample);
    uint16_t bitsPerSample = static_cast<uint16_t>(bytesPerSample * 8);

    file.write(reinterpret_cast<const char*>(&formatTag), 2);
    file.write(reinterpret_cast<const char*>(&numChannels), 2);
    file.write(reinterpret_cast<const char*>(&sRate), 4);
    file.write(reinterpret_cast<const char*>(&byteRate), 4);
    file.write(reinterpret_cast<const char*>(&blockAlign), 2);
    file.write(reinterpret_cast<const char*>(&bitsPerSample), 2);

    if (settings.sampleFormat == SampleFormat::Float32 || useRF64) {
        file.write("fact", 4);
        uint32_t factSize = 4;
        file.write(reinterpret_cast<const char*>(&factSize), 4);
        uint32_t sampleCountVal = static_cast<uint32_t>(totalFrames);
        file.write(reinterpret_cast<const char*>(&sampleCountVal), 4);
    }

    for (const auto& chunk : processedChunks) {
        file.write(chunk.id.data(), 4);
        uint32_t size = static_cast<uint32_t>(chunk.data.size());
        file.write(reinterpret_cast<const char*>(&size), 4);
        if (size > 0) {
            file.write(reinterpret_cast<const char*>(chunk.data.data()), size);
        }
        if (size % 2 != 0) {
            char pad = 0;
            file.write(&pad, 1);
        }
    }

    file.write("data", 4);
    if (useRF64) {
        uint32_t dummySize = 0xFFFFFFFF;
        file.write(reinterpret_cast<const char*>(&dummySize), 4);
    } else {
        uint32_t dummySize = 0;
        file.write(reinterpret_cast<const char*>(&dummySize), 4);
    }

    std::vector<pcg32_random_t> rngs(channels);
    std::random_device rd;
    for (unsigned int ch = 0; ch < channels; ++ch) {
        rngs[ch].state = (static_cast<uint64_t>(rd()) << 32) | rd();
        rngs[ch].inc = (static_cast<uint64_t>(rd()) << 32) | rd();
    }

    const size_t blockSize = 4096;
    std::vector<float> blockBuffer(blockSize * channels);
    std::vector<uint8_t> writeBuffer(blockSize * channels * bytesPerSample);

    size_t framesWritten = 0;
    while (framesWritten < totalFrames) {
        if (settings.cancelRequested && settings.cancelRequested->load()) {
            file.close();
            return false;
        }

        size_t toWrite = std::min(blockSize, totalFrames - framesWritten);

        for (size_t frame = 0; frame < toWrite; ++frame) {
            size_t srcFrame = framesWritten + frame;
            for (unsigned int ch = 0; ch < channels; ++ch) {
                float sample = audioFile.channelsData[ch][srcFrame];
                size_t destIdx = frame * channels + ch;

                if (settings.sampleFormat == SampleFormat::Int16) {
                    float scaled = sample * 32768.0f;
                    if (settings.applyDither) {
                        scaled += tpdf_dither_sample(rngs[ch], 1.0f);
                    }
                    int32_t val = static_cast<int32_t>(std::floor(scaled + 0.5f));
                    if (val > 32767) val = 32767;
                    if (val < -32768) val = -32768;
                    int16_t sample16 = static_cast<int16_t>(val);
                    std::memcpy(&writeBuffer[destIdx * 2], &sample16, 2);
                } else if (settings.sampleFormat == SampleFormat::Int24) {
                    float scaled = sample * 8388608.0f;
                    if (settings.applyDither) {
                        scaled += tpdf_dither_sample(rngs[ch], 1.0f);
                    }
                    int32_t val = static_cast<int32_t>(std::floor(scaled + 0.5f));
                    if (val > 8388607) val = 8388607;
                    if (val < -8388608) val = -8388608;

                    uint8_t b1 = static_cast<uint8_t>(val & 0xFF);
                    uint8_t b2 = static_cast<uint8_t>((val >> 8) & 0xFF);
                    uint8_t b3 = static_cast<uint8_t>((val >> 16) & 0xFF);
                    writeBuffer[destIdx * 3] = b1;
                    writeBuffer[destIdx * 3 + 1] = b2;
                    writeBuffer[destIdx * 3 + 2] = b3;
                } else {
                    if (sample > 1.0f) sample = 1.0f;
                    if (sample < -1.0f) sample = -1.0f;
                    std::memcpy(&writeBuffer[destIdx * 4], &sample, 4);
                }
            }
        }

        file.write(reinterpret_cast<const char*>(writeBuffer.data()), toWrite * channels * bytesPerSample);
        framesWritten += toWrite;

        if (settings.progressCallback) {
            settings.progressCallback(static_cast<float>(framesWritten) / totalFrames);
        }
    }

    if (!useRF64) {
        std::streampos endPos = file.tellp();
        uint32_t riffSizeVal = static_cast<uint32_t>(endPos) - 8;
        file.seekp(4, std::ios::beg);
        file.write(reinterpret_cast<const char*>(&riffSizeVal), 4);

        uint32_t dataHeaderOffset = 12 + 24;
        if (settings.sampleFormat == SampleFormat::Float32) {
            dataHeaderOffset += 12;
        }
        dataHeaderOffset += static_cast<uint32_t>(metadataSize);

        file.seekp(dataHeaderOffset + 4, std::ios::beg);
        uint32_t dataSizeVal = static_cast<uint32_t>(pcmDataSize);
        file.write(reinterpret_cast<const char*>(&dataSizeVal), 4);
    }

    file.close();
    return true;
}

// --- Custom FLAC Writer ---

static bool saveFlacFileCustom(const std::string& filepath, const AudioFile& audioFile, const ExportSettings& settings) {
    unsigned int channels = audioFile.channels;
    size_t totalFrames = audioFile.totalFrames;
    unsigned int sampleRate = settings.sampleRate > 0 ? settings.sampleRate : audioFile.sampleRate;
    unsigned int bitsPerSample = settings.sampleFormat == SampleFormat::Int24 ? 24 : 16;

    FLAC__StreamEncoder* encoder = FLAC__stream_encoder_new();
    if (!encoder) return false;

    FLAC__stream_encoder_set_channels(encoder, channels);
    FLAC__stream_encoder_set_bits_per_sample(encoder, bitsPerSample);
    FLAC__stream_encoder_set_sample_rate(encoder, sampleRate);
    FLAC__stream_encoder_set_compression_level(encoder, 5);

    // Apply coding history updates to bext chunks
    std::vector<RiffChunk> processedChunks = audioFile.metadataChunks;
    for (auto& chunk : processedChunks) {
        if (std::memcmp(chunk.id.data(), "bext", 4) == 0) {
            updateBextCodingHistory(chunk);
        }
    }

    std::vector<FLAC__StreamMetadata*> flacMetadata;

    // Vorbis Comment tags mapping
    FLAC__StreamMetadata* vorbisComment = FLAC__metadata_object_new(FLAC__METADATA_TYPE_VORBIS_COMMENT);
    if (vorbisComment) {
        std::vector<std::pair<std::string, std::string>> tags;
        for (const auto& chunk : processedChunks) {
            if (std::memcmp(chunk.id.data(), "LIST", 4) == 0) {
                parseListInfoChunk(chunk.data, tags);
            } else if (std::memcmp(chunk.id.data(), "bext", 4) == 0) {
                parseBextChunk(chunk.data, tags);
            }
        }

        for (const auto& tag : tags) {
            FLAC__StreamMetadata_VorbisComment_Entry entry;
            if (FLAC__metadata_object_vorbiscomment_entry_from_name_value_pair(&entry, tag.first.c_str(), tag.second.c_str())) {
                FLAC__metadata_object_vorbiscomment_append_comment(vorbisComment, entry, true);
            }
        }

        FLAC__StreamMetadata_VorbisComment_Entry entry;
        if (FLAC__metadata_object_vorbiscomment_entry_from_name_value_pair(&entry, "COMMENT", "RestorationApplied=Declick,HumNotch,Deesser,Gate,Compressor,LoudnessNormalizer,Limiter")) {
            FLAC__metadata_object_vorbiscomment_append_comment(vorbisComment, entry, true);
        }

        flacMetadata.push_back(vorbisComment);
    }

    // Preserve unknown blocks inside FLAC APPLICATION blocks
    for (const auto& chunk : processedChunks) {
        if (std::memcmp(chunk.id.data(), "LIST", 4) != 0 && std::memcmp(chunk.id.data(), "bext", 4) != 0) {
            FLAC__StreamMetadata* appBlock = FLAC__metadata_object_new(FLAC__METADATA_TYPE_APPLICATION);
            if (appBlock) {
                std::memcpy(appBlock->data.application.id, chunk.id.data(), 4);
                FLAC__metadata_object_application_set_data(appBlock, const_cast<FLAC__byte*>(chunk.data.data()), static_cast<unsigned int>(chunk.data.size()), true);
                flacMetadata.push_back(appBlock);
            }
        }
    }

    if (!flacMetadata.empty()) {
        FLAC__stream_encoder_set_metadata(encoder, flacMetadata.data(), static_cast<unsigned int>(flacMetadata.size()));
    }

    FLAC__StreamEncoderInitStatus initStatus = FLAC__stream_encoder_init_file(encoder, filepath.c_str(), nullptr, nullptr);
    if (initStatus != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
        for (auto* block : flacMetadata) {
            FLAC__metadata_object_delete(block);
        }
        FLAC__stream_encoder_delete(encoder);
        return false;
    }

    std::vector<pcg32_random_t> rngs(channels);
    std::random_device rd;
    for (unsigned int ch = 0; ch < channels; ++ch) {
        rngs[ch].state = (static_cast<uint64_t>(rd()) << 32) | rd();
        rngs[ch].inc = (static_cast<uint64_t>(rd()) << 32) | rd();
    }

    const size_t blockSize = 4096;
    std::vector<FLAC__int32> flacBuffer(blockSize * channels);

    size_t framesWritten = 0;
    bool processOk = true;

    while (framesWritten < totalFrames) {
        if (settings.cancelRequested && settings.cancelRequested->load()) {
            processOk = false;
            break;
        }

        size_t toWrite = std::min(blockSize, totalFrames - framesWritten);

        for (size_t frame = 0; frame < toWrite; ++frame) {
            size_t srcFrame = framesWritten + frame;
            for (unsigned int ch = 0; ch < channels; ++ch) {
                float sample = audioFile.channelsData[ch][srcFrame];
                float scaled = sample * (bitsPerSample == 16 ? 32768.0f : 8388608.0f);
                if (settings.applyDither) {
                    scaled += tpdf_dither_sample(rngs[ch], 1.0f);
                }
                int32_t val = static_cast<int32_t>(std::floor(scaled + 0.5f));
                if (bitsPerSample == 16) {
                    if (val > 32767) val = 32767;
                    if (val < -32768) val = -32768;
                } else {
                    if (val > 8388607) val = 8388607;
                    if (val < -8388608) val = -8388608;
                }
                flacBuffer[frame * channels + ch] = val;
            }
        }

        FLAC__bool ok = FLAC__stream_encoder_process_interleaved(encoder, flacBuffer.data(), static_cast<unsigned int>(toWrite));
        if (!ok) {
            processOk = false;
            break;
        }

        framesWritten += toWrite;

        if (settings.progressCallback) {
            settings.progressCallback(static_cast<float>(framesWritten) / totalFrames);
        }
    }

    FLAC__stream_encoder_finish(encoder);
    for (auto* block : flacMetadata) {
        FLAC__metadata_object_delete(block);
    }
    FLAC__stream_encoder_delete(encoder);

    return processOk;
}

// --- Post-Write Export Verification Stage ---

static bool verifyExportedFile(const std::string& filepath, const AudioFile& sourceFile, const ExportSettings& settings) {
    std::ifstream file(filepath, std::ios::binary);
    if (!file.is_open()) return false;

    std::string ext = filepath.substr(filepath.find_last_of(".") + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (ext == "flac") {
        file.close();

        FLAC__StreamMetadata* streamInfo = FLAC__metadata_object_new(FLAC__METADATA_TYPE_STREAMINFO);
        if (!streamInfo) return false;
        if (!FLAC__metadata_get_streaminfo(filepath.c_str(), streamInfo)) {
            FLAC__metadata_object_delete(streamInfo);
            return false;
        }

        unsigned int flacChannels = streamInfo->data.stream_info.channels;
        unsigned int flacSampleRate = streamInfo->data.stream_info.sample_rate;
        uint64_t flacTotalSamples = streamInfo->data.stream_info.total_samples;

        FLAC__metadata_object_delete(streamInfo);

        if (flacChannels != sourceFile.channels) return false;

        unsigned int expectedRate = settings.sampleRate > 0 ? settings.sampleRate : sourceFile.sampleRate;
        if (flacSampleRate != expectedRate) return false;

        size_t expectedFrames = sourceFile.totalFrames;
        if (settings.sampleRate > 0 && settings.sampleRate != sourceFile.sampleRate) {
            ma_resampler_config config = ma_resampler_config_init(
                ma_format_f32, sourceFile.channels, sourceFile.sampleRate, settings.sampleRate, ma_resample_algorithm_linear
            );
            ma_resampler resampler;
            if (ma_resampler_init(&config, NULL, &resampler) == MA_SUCCESS) {
                ma_uint64 expFrames = 0;
                ma_resampler_get_expected_output_frame_count(&resampler, sourceFile.totalFrames, &expFrames);
                expectedFrames = static_cast<size_t>(expFrames);
                ma_resampler_uninit(&resampler, NULL);
            }
        }

        if (flacTotalSamples != expectedFrames) return false;

        return true;
    } else {
        char header[12];
        if (!file.read(header, 12)) return false;

        bool isRF64 = std::memcmp(header, "RF64", 4) == 0;
        if (std::memcmp(header, "RIFF", 4) != 0 && !isRF64) return false;
        if (std::memcmp(header + 8, "WAVE", 4) != 0) return false;

        bool hasFmt = false;
        bool hasData = false;
        bool hasDs64 = false;
        uint32_t channelsVal = 0;
        uint32_t sampleRateVal = 0;
        uint64_t dataSizeVal = 0;

        while (file) {
            char chunkId[4];
            if (!file.read(chunkId, 4)) break;

            uint32_t chunkSize;
            if (!file.read(reinterpret_cast<char*>(&chunkSize), 4)) break;

            std::streampos nextChunkPos = file.tellg() + static_cast<std::streamoff>(chunkSize);
            if (chunkSize % 2 != 0) nextChunkPos += 1;

            if (std::memcmp(chunkId, "ds64", 4) == 0) {
                hasDs64 = true;
                if (chunkSize >= 24) {
                    uint64_t riffSize64, dataSize64, sampleCount64;
                    file.read(reinterpret_cast<char*>(&riffSize64), 8);
                    file.read(reinterpret_cast<char*>(&dataSize64), 8);
                    file.read(reinterpret_cast<char*>(&sampleCount64), 8);
                    dataSizeVal = dataSize64;
                }
            } else if (std::memcmp(chunkId, "fmt ", 4) == 0) {
                hasFmt = true;
                if (chunkSize >= 16) {
                    uint16_t formatTag, numCh;
                    uint32_t sRate;
                    file.read(reinterpret_cast<char*>(&formatTag), 2);
                    file.read(reinterpret_cast<char*>(&numCh), 2);
                    file.read(reinterpret_cast<char*>(&sRate), 4);
                    channelsVal = numCh;
                    sampleRateVal = sRate;
                }
            } else if (std::memcmp(chunkId, "data", 4) == 0) {
                hasData = true;
                if (!isRF64) {
                    dataSizeVal = chunkSize;
                }
            }

            file.seekg(nextChunkPos);
        }
        file.close();

        if (isRF64 && !hasDs64) return false;
        if (!hasFmt || !hasData) return false;

        if (channelsVal != sourceFile.channels) return false;

        unsigned int expectedRate = settings.sampleRate > 0 ? settings.sampleRate : sourceFile.sampleRate;
        if (sampleRateVal != expectedRate) return false;

        size_t expectedFrames = sourceFile.totalFrames;
        if (settings.sampleRate > 0 && settings.sampleRate != sourceFile.sampleRate) {
            ma_resampler_config config = ma_resampler_config_init(
                ma_format_f32, sourceFile.channels, sourceFile.sampleRate, settings.sampleRate, ma_resample_algorithm_linear
            );
            ma_resampler resampler;
            if (ma_resampler_init(&config, NULL, &resampler) == MA_SUCCESS) {
                ma_uint64 expFrames = 0;
                ma_resampler_get_expected_output_frame_count(&resampler, sourceFile.totalFrames, &expFrames);
                expectedFrames = static_cast<size_t>(expFrames);
                ma_resampler_uninit(&resampler, NULL);
            }
        }

        unsigned int bytesPerSample = 2;
        if (settings.sampleFormat == SampleFormat::Int24) bytesPerSample = 3;
        else if (settings.sampleFormat == SampleFormat::Float32) bytesPerSample = 4;

        uint64_t expectedDataSize = static_cast<uint64_t>(expectedFrames) * channelsVal * bytesPerSample;
        if (dataSizeVal != expectedDataSize) return false;

        return true;
    }
}

// --- Implementation of Public loading/saving APIs ---

bool loadAudioFile(const std::string& filepath, AudioFile& audioFile) {
    ma_decoder decoder;
    ma_result result = ma_decoder_init_file(filepath.c_str(), NULL, &decoder);
    if (result != MA_SUCCESS) {
        std::cerr << "[AudioEngine] Failed to open file: " << filepath << " (Error: " << result << ")" << std::endl;
        return false;
    }

    audioFile.sampleRate = decoder.outputSampleRate;
    audioFile.channels = decoder.outputChannels;

    if (audioFile.channels > 8) {
        std::cerr << "[AudioEngine] Unsupported channel count: " << audioFile.channels << " (Max 8)" << std::endl;
        ma_decoder_uninit(&decoder);
        return false;
    }

    std::vector<float> interleavedBuffer;
    float tempBuffer[8192];
    ma_uint64 totalFramesRead = 0;

    while (true) {
        ma_uint64 framesRead = 0;
        result = ma_decoder_read_pcm_frames(&decoder, tempBuffer, 1024, &framesRead);
        if (result != MA_SUCCESS || framesRead == 0) {
            break;
        }
        size_t samplesRead = static_cast<size_t>(framesRead * decoder.outputChannels);
        interleavedBuffer.insert(interleavedBuffer.end(), tempBuffer, tempBuffer + samplesRead);
        totalFramesRead += framesRead;
    }

    audioFile.totalFrames = static_cast<size_t>(totalFramesRead);

    audioFile.channelsData.assign(audioFile.channels, std::vector<float>(audioFile.totalFrames, 0.0f));
    for (size_t frame = 0; frame < audioFile.totalFrames; ++frame) {
        for (unsigned int ch = 0; ch < audioFile.channels; ++ch) {
            audioFile.channelsData[ch][frame] = interleavedBuffer[frame * audioFile.channels + ch];
        }
    }

    ma_decoder_uninit(&decoder);

    std::string ext = filepath.substr(filepath.find_last_of(".") + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (ext == "flac") {
        parseFlacMetadata(filepath, audioFile.metadataChunks);
    } else {
        parseWavMetadata(filepath, audioFile.metadataChunks);
    }

    return true;
}

bool saveAudioFile(const std::string& filepath, const AudioFile& audioFile, const ExportSettings& settings) {
    if (audioFile.channelsData.empty() || audioFile.totalFrames == 0) {
        std::cerr << "[AudioEngine] Cannot save empty audio file" << std::endl;
        return false;
    }

    // 1. Resample in memory if output rate is different
    unsigned int targetRate = settings.sampleRate > 0 ? settings.sampleRate : audioFile.sampleRate;
    AudioFile processedFile;
    if (audioFile.sampleRate != targetRate) {
        if (!resampleAudioFileInMemory(audioFile, processedFile, targetRate)) {
            return false;
        }
    } else {
        processedFile = audioFile;
    }

    // 2. Export based on format
    bool success = false;
    if (settings.format == ExportFormat::FLAC) {
        success = saveFlacFileCustom(filepath, processedFile, settings);
    } else {
        success = saveWavFileCustom(filepath, processedFile, settings);
    }

    // 3. Post-write lightweight verification
    if (success) {
        if (settings.cancelRequested && settings.cancelRequested->load()) {
            success = false;
        } else {
            success = verifyExportedFile(filepath, processedFile, settings);
        }
    }

    if (!success) {
        std::error_code removeEc;
        std::filesystem::remove(filepath, removeEc);
    }

    return success;
}

// --- AudioPlaybackEngine Implementation ---

AudioPlaybackEngine::AudioPlaybackEngine() {
    m_ringBuffer = std::make_unique<LockFreeRingBuffer>(131072); // ~1.36 seconds of stereo audio at 48kHz
    m_dryDelayBuffer.resize(4096 * 2, 0.0f); // Pre-allocated circular dry delay buffer (4096 stereo frames)
    
    // Set FTZ/DAZ modes on constructor thread
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);

    // Initialize playback device immediately to default
    initDevice();

    // Start background buffer refill thread
    m_runRefillThread.store(true);
    m_refillThread = std::thread(&AudioPlaybackEngine::refillBufferLoop, this);
}

AudioPlaybackEngine::~AudioPlaybackEngine() {
    stop();

    m_runRefillThread.store(false);
    if (m_refillThread.joinable()) {
        m_refillThread.join();
    }

    uninitDevice();
    uninitResampler();
}

std::vector<AudioPlaybackEngine::DeviceInfo> AudioPlaybackEngine::getPlaybackDevices() {
    std::vector<DeviceInfo> devices;
    
    ma_context context;
    ma_result result = ma_context_init(NULL, 0, NULL, &context);
    if (result != MA_SUCCESS) {
        std::cerr << "[AudioEngine] Failed to initialize context for device query" << std::endl;
        return devices;
    }

    ma_device_info* pPlaybackInfos;
    ma_uint32 playbackCount;
    ma_device_info* pCaptureInfos;
    ma_uint32 captureCount;

    result = ma_context_get_devices(&context, &pPlaybackInfos, &playbackCount, &pCaptureInfos, &captureCount);
    if (result == MA_SUCCESS) {
        // Add default device first
        DeviceInfo defaultDev;
        defaultDev.name = "Default System Device";
        defaultDev.id = ""; // Empty string represents default
        defaultDev.isDefault = true;
        devices.push_back(defaultDev);

        for (ma_uint32 i = 0; i < playbackCount; ++i) {
            DeviceInfo dev;
            dev.name = pPlaybackInfos[i].name;
            dev.id = deviceIdToHex(pPlaybackInfos[i].id);
            dev.isDefault = (pPlaybackInfos[i].isDefault != 0);
            devices.push_back(dev);
        }
    }

    ma_context_uninit(&context);
    return devices;
}

bool AudioPlaybackEngine::setPlaybackDevice(const std::string& deviceId) {
    std::lock_guard<std::mutex> lock(m_playbackMutex);
    
    bool wasPlaying = m_isPlaying.load();
    stop();

    m_activeDeviceId = deviceId;
    
    uninitDevice();
    bool success = initDevice();

    if (success && wasPlaying) {
        play();
    }

    return success;
}

bool AudioPlaybackEngine::initDevice() {
    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2; // Always request stereo playback
    config.sampleRate = 0;        // Open default device rate (WASAPI shared mode)
    config.dataCallback = maPlaybackCallback;
    config.notificationCallback = maNotificationCallback;
    config.pUserData = this;

    ma_device_id devId;
    if (!m_activeDeviceId.empty() && hexToDeviceId(m_activeDeviceId, devId)) {
        config.playback.pDeviceID = &devId;
    } else {
        config.playback.pDeviceID = NULL;
    }

    ma_device* pDevice = new ma_device();
    ma_result result = ma_device_init(NULL, &config, pDevice);
    if (result != MA_SUCCESS) {
        std::cerr << "[AudioEngine] Failed to initialize playback device: " << result << std::endl;
        delete pDevice;
        return false;
    }

    m_device = pDevice;
    m_deviceSampleRate.store(pDevice->sampleRate);
    m_deviceChannels.store(pDevice->playback.channels);

    // Initialize resampler if device is open and file is loaded
    if (m_fileLoaded.load()) {
        initResampler(m_fileSampleRate, pDevice->sampleRate);
    }

    return true;
}

void AudioPlaybackEngine::uninitDevice() {
    if (m_device) {
        ma_device* pDevice = static_cast<ma_device*>(m_device);
        ma_device_uninit(pDevice);
        delete pDevice;
        m_device = nullptr;
    }
}

bool AudioPlaybackEngine::initResampler(unsigned int inputRate, unsigned int outputRate) {
    uninitResampler();

    if (inputRate == outputRate) {
        // No resampling needed
        m_resamplerInitialized.store(false);
        return true;
    }

    ma_resampler_config config = ma_resampler_config_init(
        ma_format_f32,
        2, // Stereo always
        inputRate,
        outputRate,
        ma_resample_algorithm_linear
    );

    ma_resampler* pResampler = new ma_resampler();
    ma_result result = ma_resampler_init(&config, NULL, pResampler);
    if (result != MA_SUCCESS) {
        std::cerr << "[AudioEngine] Failed to initialize resampler: " << result << std::endl;
        delete pResampler;
        return false;
    }

    m_resampler = pResampler;
    m_resamplerInitialized.store(true);
    return true;
}

void AudioPlaybackEngine::uninitResampler() {
    if (m_resampler) {
        ma_resampler* pResampler = static_cast<ma_resampler*>(m_resampler);
        ma_resampler_uninit(pResampler, NULL);
        delete pResampler;
        m_resampler = nullptr;
        m_resamplerInitialized.store(false);
    }
}

bool AudioPlaybackEngine::loadFile(const std::string& filepath) {
    stop();

    std::lock_guard<std::mutex> lock(m_playbackMutex);

    m_fileLoaded.store(false);
    if (!loadAudioFile(filepath, m_audioFile)) {
        return false;
    }

    m_fileSampleRate = m_audioFile.sampleRate;
    m_fileChannels = m_audioFile.channels;
    m_totalFrames.store(m_audioFile.totalFrames);
    m_currentPlayFrame.store(0);
    m_readFrame.store(0);
    m_ringBuffer->clear();
    std::fill(m_dryDelayBuffer.begin(), m_dryDelayBuffer.end(), 0.0f);
    m_dryDelayWriteIdx = 0;

    // Initialize resampler to match loaded file to hardware rate
    unsigned int outRate = m_deviceSampleRate.load();
    initResampler(m_fileSampleRate, outRate);

    // Initialize DSP Processor at the hardware playback rate
    m_dsp.initialize(outRate, 2);

    m_fileLoaded.store(true);
    std::cout << "[AudioEngine] Successfully loaded file. Rate: " << m_fileSampleRate << "Hz, Channels: " << m_fileChannels 
              << ", Frames: " << m_totalFrames.load() << std::endl;
    return true;
}

void AudioPlaybackEngine::unloadFile() {
    stop();
    std::lock_guard<std::mutex> lock(m_playbackMutex);
    m_fileLoaded.store(false);
    m_totalFrames.store(0);
    m_currentPlayFrame.store(0);
    m_readFrame.store(0);
    m_audioFile.channelsData.clear();
    m_audioFile.totalFrames = 0;
    m_ringBuffer->clear();
    uninitResampler();
}

void AudioPlaybackEngine::play() {
    if (!m_fileLoaded.load() || !m_device) return;

    if (!m_isPlaying.load()) {
        ma_device* pDevice = static_cast<ma_device*>(m_device);
        ma_result result = ma_device_start(pDevice);
        if (result == MA_SUCCESS) {
            m_isPlaying.store(true);
        } else {
            std::cerr << "[AudioEngine] Failed to start playback device: " << result << std::endl;
        }
    }
}

void AudioPlaybackEngine::pause() {
    if (m_isPlaying.load() && m_device) {
        ma_device* pDevice = static_cast<ma_device*>(m_device);
        ma_device_stop(pDevice);
        m_isPlaying.store(false);
    }
}

void AudioPlaybackEngine::stop() {
    if (m_device) {
        ma_device* pDevice = static_cast<ma_device*>(m_device);
        ma_device_stop(pDevice);
    }
    m_isPlaying.store(false);
    seekToFrame(0);
}

void AudioPlaybackEngine::seekToFrame(size_t frameIndex) {
    std::lock_guard<std::mutex> lock(m_playbackMutex);

    if (!m_fileLoaded.load()) return;

    size_t total = m_totalFrames.load();
    if (frameIndex > total) {
        frameIndex = total;
    }

    bool wasPlaying = m_isPlaying.load();
    m_isPlaying.store(false); // Stop the refill thread and callback from advancing

    if (m_device) {
        ma_device_stop(static_cast<ma_device*>(m_device));
    }

    // Safely clear ring buffer and delay line
    m_ringBuffer->clear();
    std::fill(m_dryDelayBuffer.begin(), m_dryDelayBuffer.end(), 0.0f);
    m_dryDelayWriteIdx = 0;

    // Reset DSP state to prevent interpolation glitches or artifacts
    m_dsp.reset();

    m_readFrame.store(frameIndex);
    m_currentPlayFrame.store(frameIndex);

    if (wasPlaying) {
        m_isPlaying.store(true);
        if (m_device) {
            ma_device_start(static_cast<ma_device*>(m_device));
        }
    }
}


double AudioPlaybackEngine::getDuration() const {
    if (m_fileLoaded.load()) {
        return static_cast<double>(m_totalFrames.load()) / m_fileSampleRate;
    }
    return 0.0;
}

double AudioPlaybackEngine::getCurrentTime() const {
    if (m_fileLoaded.load()) {
        return static_cast<double>(m_currentPlayFrame.load()) / m_fileSampleRate;
    }
    return 0.0;
}

void AudioPlaybackEngine::setVolume(float volume) {
    m_volume.store(std::clamp(volume, 0.0f, 2.0f));
}

void AudioPlaybackEngine::setBypassDSP(bool bypass) {
    m_bypassDSP.store(bypass);
}

void AudioPlaybackEngine::setLooping(bool loop) {
    m_loop.store(loop);
}

// --- Real-time Audio Callback ---

void AudioPlaybackEngine::audioCallback(void* pOutput, const void* pInput, unsigned int frameCount) {
    (void)pInput;
    float* floatOut = static_cast<float*>(pOutput);

    if (!m_isPlaying.load() || !m_fileLoaded.load()) {
        std::fill(floatOut, floatOut + frameCount * 2, 0.0f);
        return;
    }

    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);

    std::vector<float> resampledBuffer(frameCount * 2, 0.0f);

    if (m_resamplerInitialized.load() && m_resampler) {
        ma_resampler* pResampler = static_cast<ma_resampler*>(m_resampler);
        
        // 1. Query required input frame count
        ma_uint64 requiredInputFrames = 0;
        ma_resampler_get_required_input_frame_count(pResampler, frameCount, &requiredInputFrames);

        // 2. Read from SPSC ring buffer (stereo)
        std::vector<float> inputBuffer(requiredInputFrames * 2, 0.0f);
        size_t floatsRead = m_ringBuffer->read(inputBuffer.data(), inputBuffer.size());
        size_t framesRead = floatsRead / 2;

        // 3. Handle underrun or EOF
        if (framesRead < requiredInputFrames) {
            size_t currentPlay = m_currentPlayFrame.load();
            size_t total = m_totalFrames.load();
            if (currentPlay >= total && m_ringBuffer->getReadable() == 0) {
                if (!m_loop.load()) {
                    m_isPlaying.store(false);
                    std::fill(floatOut, floatOut + frameCount * 2, 0.0f);
                    return;
                }
            }
            // Pad remaining frames with silence
        }

        // 4. Process resampling
        ma_uint64 consumedInput = requiredInputFrames;
        ma_uint64 generatedOutput = frameCount;
        ma_resampler_process_pcm_frames(pResampler, inputBuffer.data(), &consumedInput, resampledBuffer.data(), &generatedOutput);

        m_currentPlayFrame.fetch_add(consumedInput);
    } else {
        // No resampling needed (file rate == device rate)
        size_t floatsRead = m_ringBuffer->read(resampledBuffer.data(), frameCount * 2);
        size_t framesRead = floatsRead / 2;

        if (framesRead < frameCount) {
            size_t currentPlay = m_currentPlayFrame.load();
            size_t total = m_totalFrames.load();
            if (currentPlay >= total && m_ringBuffer->getReadable() == 0) {
                if (!m_loop.load()) {
                    m_isPlaying.store(false);
                    std::fill(floatOut, floatOut + frameCount * 2, 0.0f);
                    return;
                }
            }
            // Pad with silence (already 0.0f initialized)
        }

        m_currentPlayFrame.fetch_add(framesRead);
    }

    // --- DSP Processing & A/B Bypass Dry Path Compensation ---
    const size_t D = 4096; // Delay buffer size in frames
    
    // Write resampled output to circular delay line
    for (unsigned int i = 0; i < frameCount; ++i) {
        m_dryDelayBuffer[m_dryDelayWriteIdx * 2 + 0] = resampledBuffer[i * 2 + 0];
        m_dryDelayBuffer[m_dryDelayWriteIdx * 2 + 1] = resampledBuffer[i * 2 + 1];
        m_dryDelayWriteIdx = (m_dryDelayWriteIdx + 1) % D;
    }

    if (m_bypassDSP.load()) {
        // DSP is bypassed. Fetch delayed dry path to match processed path latency
        size_t delaySamples = 0;
        double sr = m_deviceSampleRate.load();
        DSPSettings settings = m_dsp.getSettings();

        if (settings.wiener_denoise_enabled) {
            delaySamples += 1536; // FFT_SIZE - HOP_SIZE (2048 - 512)
        }
        if (settings.limiter_enabled) {
            size_t limiterLookahead = static_cast<size_t>(std::ceil(settings.limiter_lookahead_ms * sr / 1000.0f));
            if (limiterLookahead > 4000) {
                limiterLookahead = 4000;
            }
            delaySamples += limiterLookahead;
        }

        for (unsigned int i = 0; i < frameCount; ++i) {
            size_t readIdx = (m_dryDelayWriteIdx + D - frameCount + i - delaySamples) % D;
            resampledBuffer[i * 2 + 0] = m_dryDelayBuffer[readIdx * 2 + 0];
            resampledBuffer[i * 2 + 1] = m_dryDelayBuffer[readIdx * 2 + 1];
        }
    } else {
        // Process audio in-place through DSP chain (internally introduces lookahead delay)
        m_dsp.process(resampledBuffer.data(), resampledBuffer.data(), frameCount);
    }

    // Apply volume scaling
    float vol = m_volume.load();
    for (unsigned int i = 0; i < frameCount * 2; ++i) {
        floatOut[i] = resampledBuffer[i] * vol;
    }

    // Calculate level metrics for the current block
    float blockPeakL = 0.0f;
    float blockPeakR = 0.0f;
    float blockSumSqL = 0.0f;
    float blockSumSqR = 0.0f;

    for (unsigned int i = 0; i < frameCount; ++i) {
        float l = std::abs(floatOut[i * 2 + 0]);
        float r = std::abs(floatOut[i * 2 + 1]);
        
        if (l > blockPeakL) blockPeakL = l;
        if (r > blockPeakR) blockPeakR = r;

        blockSumSqL += l * l;
        blockSumSqR += r * r;
    }

    float blockRmsL = std::sqrt(blockSumSqL / frameCount);
    float blockRmsR = std::sqrt(blockSumSqR / frameCount);

    // Apply fast attack and slow release (decay) for smooth UI metering
    float currentPeakL = m_peakLeft.load();
    float currentPeakR = m_peakRight.load();
    float currentRmsL = m_rmsLeft.load();
    float currentRmsR = m_rmsRight.load();

    float releaseCoeff = 0.92f; // Smooth decay at ~10ms callback interval
    
    if (blockPeakL > currentPeakL) currentPeakL = blockPeakL;
    else currentPeakL = releaseCoeff * currentPeakL + (1.0f - releaseCoeff) * blockPeakL;

    if (blockPeakR > currentPeakR) currentPeakR = blockPeakR;
    else currentPeakR = releaseCoeff * currentPeakR + (1.0f - releaseCoeff) * blockPeakR;

    if (blockRmsL > currentRmsL) currentRmsL = blockRmsL;
    else currentRmsL = releaseCoeff * currentRmsL + (1.0f - releaseCoeff) * blockRmsL;

    if (blockRmsR > currentRmsR) currentRmsR = blockRmsR;
    else currentRmsR = releaseCoeff * currentRmsR + (1.0f - releaseCoeff) * blockRmsR;

    m_peakLeft.store(currentPeakL);
    m_peakRight.store(currentPeakR);
    m_rmsLeft.store(currentRmsL);
    m_rmsRight.store(currentRmsR);
}

LevelMetrics AudioPlaybackEngine::getLevelMetrics() const {
    LevelMetrics metrics;
    
    float pL = m_peakLeft.load();
    float pR = m_peakRight.load();
    float rL = m_rmsLeft.load();
    float rR = m_rmsRight.load();

    // If not actively playing, decay the levels to silence smoothly
    if (!m_isPlaying.load()) {
        pL = std::max(0.0f, pL * 0.85f);
        pR = std::max(0.0f, pR * 0.85f);
        rL = std::max(0.0f, rL * 0.85f);
        rR = std::max(0.0f, rR * 0.85f);
        
        const_cast<AudioPlaybackEngine*>(this)->m_peakLeft.store(pL);
        const_cast<AudioPlaybackEngine*>(this)->m_peakRight.store(pR);
        const_cast<AudioPlaybackEngine*>(this)->m_rmsLeft.store(rL);
        const_cast<AudioPlaybackEngine*>(this)->m_rmsRight.store(rR);
    }

    metrics.peakLeftDb  = 20.0f * log10f(std::max(pL, 1e-5f));
    metrics.peakRightDb = 20.0f * log10f(std::max(pR, 1e-5f));
    metrics.rmsLeftDb   = 20.0f * log10f(std::max(rL, 1e-5f));
    metrics.rmsRightDb  = 20.0f * log10f(std::max(rR, 1e-5f));

    return metrics;
}

void AudioPlaybackEngine::deviceNotification(const void* pNotification) {
    const ma_device_notification* notification = static_cast<const ma_device_notification*>(pNotification);
    if (notification->type == ma_device_notification_type_rerouted) {
        std::cout << "[AudioEngine] Device change/routing detected. Reconfiguring..." << std::endl;
        
        unsigned int newRate = notification->pDevice->sampleRate;
        unsigned int newChannels = notification->pDevice->playback.channels;
        
        m_deviceSampleRate.store(newRate);
        m_deviceChannels.store(newChannels);

        std::lock_guard<std::mutex> lock(m_playbackMutex);
        if (m_fileLoaded.load()) {
            initResampler(m_fileSampleRate, newRate);
            m_dsp.initialize(newRate, 2);
        }
    }
}

// --- Refill Buffer Thread Loop ---

void AudioPlaybackEngine::refillBufferLoop() {
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);

    while (m_runRefillThread.load()) {
        if (!m_isPlaying.load() || !m_fileLoaded.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        size_t writableFloats = m_ringBuffer->getWritable();
        size_t writableFrames = writableFloats / 2; // Always stereo inside the ring buffer

        if (writableFrames >= 1024) {
            size_t framesToRead = std::min(writableFrames, (size_t)1024);
            size_t total = m_totalFrames.load();
            size_t currentReadFrame = m_readFrame.load();

            if (currentReadFrame >= total) {
                if (m_loop.load()) {
                    m_readFrame.store(0);
                    currentReadFrame = 0;
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }
            }

            size_t framesAvailable = total - currentReadFrame;
            size_t readCount = std::min(framesToRead, framesAvailable);

            if (readCount > 0) {
                std::vector<float> tempInterleaved(readCount * 2);
                
                // Interleave into stereo
                if (m_fileChannels == 1) {
                    // Duplicate mono channel
                    for (size_t f = 0; f < readCount; ++f) {
                        float s = m_audioFile.channelsData[0][currentReadFrame + f];
                        tempInterleaved[f * 2 + 0] = s;
                        tempInterleaved[f * 2 + 1] = s;
                    }
                } else {
                    // Grab first two channels of multi-channel file
                    for (size_t f = 0; f < readCount; ++f) {
                        tempInterleaved[f * 2 + 0] = m_audioFile.channelsData[0][currentReadFrame + f];
                        tempInterleaved[f * 2 + 1] = m_audioFile.channelsData[1][currentReadFrame + f];
                    }
                }

                size_t floatsWritten = m_ringBuffer->write(tempInterleaved.data(), tempInterleaved.size());
                size_t framesWritten = floatsWritten / 2;
                m_readFrame.fetch_add(framesWritten);
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
}
