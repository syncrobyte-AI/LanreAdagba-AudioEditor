#include "UILayout.h"
#include "AudioEngine.h"
#include "imgui.h"
#include <Windows.h>
#include <commdlg.h>
#include <vector>
#include <string>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iostream>
#include "SpectralRepair.h"
#include <d3d9.h>

struct SpectrogramVisualCache {
    SpectrogramData data;
    void* texture = nullptr; // LPDIRECT3DTEXTURE9
    bool dirty = true;
    size_t loadedFileTotalFrames = 0;
    
    // Selections
    bool hasSelection = false;
    SpectralSelection selection;
    
    // UI states
    float attenuationDb = -12.0f;
    bool isLogFrequency = true;
    float dbFloor = -80.0f;
    float dbCeiling = 0.0f;
    
    // History stack for Undo/Redo
    std::vector<SpectralHistoryItem> undoStack;
    std::vector<SpectralHistoryItem> redoStack;
};

static SpectrogramVisualCache s_specCache;

static uint32_t getMagmaColor(float db, float floorDb, float ceilDb) {
    float t = (db - floorDb) / (ceilDb - floorDb);
    t = std::max(0.0f, std::min(1.0f, t));
    
    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (t < 0.2f) {
        float alpha = t / 0.2f;
        r = 0.05f + alpha * 0.40f;
        g = 0.05f + alpha * 0.0f;
        b = 0.15f + alpha * 0.10f;
    } else if (t < 0.5f) {
        float alpha = (t - 0.2f) / 0.3f;
        r = 0.45f + alpha * 0.40f;
        g = 0.05f + alpha * 0.20f;
        b = 0.25f + alpha * 0.0f;
    } else if (t < 0.8f) {
        float alpha = (t - 0.5f) / 0.3f;
        r = 0.85f + alpha * 0.10f;
        g = 0.25f + alpha * 0.40f;
        b = 0.25f - alpha * 0.05f;
    } else {
        float alpha = (t - 0.8f) / 0.2f;
        r = 0.95f + alpha * 0.05f;
        g = 0.65f + alpha * 0.35f;
        b = 0.20f + alpha * 0.50f;
    }
    
    uint32_t R = static_cast<uint32_t>(r * 255.0f);
    uint32_t G = static_cast<uint32_t>(g * 255.0f);
    uint32_t B = static_cast<uint32_t>(b * 255.0f);
    
    return 0xFF000000 | (R << 16) | (G << 8) | B;
}

static void undoSpectralRepair(AudioFile& file) {
    if (s_specCache.undoStack.empty()) return;
    
    SpectralHistoryItem item = std::move(s_specCache.undoStack.back());
    s_specCache.undoStack.pop_back();
    
    SpectralHistoryItem redoItem;
    redoItem.channel = item.channel;
    redoItem.startFrame = item.startFrame;
    size_t len = item.originalSamples.size();
    redoItem.originalSamples.assign(
        file.channelsData[item.channel].begin() + item.startFrame,
        file.channelsData[item.channel].begin() + item.startFrame + len
    );
    s_specCache.redoStack.push_back(std::move(redoItem));
    
    for (size_t i = 0; i < len; ++i) {
        file.channelsData[item.channel][item.startFrame + i] = item.originalSamples[i];
    }
    
    s_specCache.dirty = true;
}

static void redoSpectralRepair(AudioFile& file) {
    if (s_specCache.redoStack.empty()) return;
    
    SpectralHistoryItem item = std::move(s_specCache.redoStack.back());
    s_specCache.redoStack.pop_back();
    
    SpectralHistoryItem undoItem;
    undoItem.channel = item.channel;
    undoItem.startFrame = item.startFrame;
    size_t len = item.originalSamples.size();
    undoItem.originalSamples.assign(
        file.channelsData[item.channel].begin() + item.startFrame,
        file.channelsData[item.channel].begin() + item.startFrame + len
    );
    s_specCache.undoStack.push_back(std::move(undoItem));
    
    for (size_t i = 0; i < len; ++i) {
        file.channelsData[item.channel][item.startFrame + i] = item.originalSamples[i];
    }
    
    s_specCache.dirty = true;
}

namespace fs = std::filesystem;

// --- Waveform Visual Cache ---

struct WaveformVisualCache {
    std::vector<std::pair<float, float>> peaks; // Min/Max peak values for each pixel column
    size_t totalFrames = 0;
    unsigned int sampleRate = 48000;
};
static WaveformVisualCache s_waveCache;

static void rebuildWaveformCache(const AudioFile& file) {
    s_waveCache.peaks.clear();
    s_waveCache.totalFrames = file.totalFrames;
    s_waveCache.sampleRate = file.sampleRate;

    if (file.totalFrames == 0) return;

    size_t numBins = 1024; // Visual resolution for drawing
    s_waveCache.peaks.resize(numBins);

    size_t framesPerBin = file.totalFrames / numBins;
    if (framesPerBin == 0) framesPerBin = 1;

    for (size_t bin = 0; bin < numBins; ++bin) {
        size_t start = bin * framesPerBin;
        size_t end = std::min(start + framesPerBin, file.totalFrames);
        float minVal = 0.0f;
        float maxVal = 0.0f;

        for (size_t i = start; i < end; ++i) {
            for (unsigned int ch = 0; ch < file.channels; ++ch) {
                float s = file.channelsData[ch][i];
                if (s < minVal) minVal = s;
                if (s > maxVal) maxVal = s;
            }
        }
        s_waveCache.peaks[bin] = {minVal, maxVal};
    }
}

// --- Native Win32 File Dialogs ---

static std::string openFileDialog() {
    char szFile[260] = { 0 };
    OPENFILENAMEA ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFile = szFile;
    ofn.nMaxFile = sizeof(szFile);
    ofn.lpstrFilter = "Audio Files (*.wav)\0*.wav\0All Files (*.*)\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFileTitle = NULL;
    ofn.nMaxFileTitle = 0;
    ofn.lpstrInitialDir = NULL;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

    if (GetOpenFileNameA(&ofn) == TRUE) {
        return szFile;
    }
    return "";
}

#include <thread>
#include <atomic>
#include <mutex>
#include <winhttp.h>
#include <shellapi.h>

namespace {
    // Export state
    struct ExportState {
        std::atomic<bool> active{false};
        std::atomic<float> progress{0.0f};
        std::atomic<bool> cancelRequested{false};
        std::atomic<bool> done{false};
        std::atomic<bool> success{false};
        std::atomic<bool> wasRF64{false};
        std::string errorMessage;
        std::string targetPath;
        ExportSettings settings;
        std::unique_ptr<std::jthread> workerThread;
        std::mutex mutex;
    };
    ExportState g_exportState;

    // Update state
    struct UpdateState {
        std::atomic<bool> done{false};
        std::atomic<bool> available{false};
        std::string version = "1.0.0";
        std::string downloadUrl;
        std::string sha256;
        std::string changelogUrl;
        std::unique_ptr<std::jthread> checkerThread;
    };
    UpdateState g_updateState;
}

static bool isDomainAllowed(const std::wstring& url) {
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

static std::wstring utf8ToWide(const std::string& str) {
    if (str.empty()) return L"";
    int sizeNeeded = MultiByteToWideChar(CP_UTF8, 0, &str[0], (int)str.size(), NULL, 0);
    std::wstring wstrTo(sizeNeeded, 0);
    MultiByteToWideChar(CP_UTF8, 0, &str[0], (int)str.size(), &wstrTo[0], sizeNeeded);
    return wstrTo;
}

static void openUrlInBrowser(const std::string& url) {
    std::wstring wurl = utf8ToWide(url);
    if (!isDomainAllowed(wurl)) {
        std::cerr << "[Security] Blocked non-allowed domain: " << url << std::endl;
        return;
    }
    HINSTANCE res = ShellExecuteW(NULL, L"open", wurl.c_str(), NULL, NULL, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(res) <= 32) {
        std::cerr << "[UI] ShellExecuteW failed to open URL: " << url << std::endl;
    }
}

static void runUpdateCheck(std::stop_token st) {
    g_updateState.done = false;
    g_updateState.available = false;
    
    HINTERNET hSession = NULL, hConnect = NULL, hRequest = NULL;
    BOOL bResults = FALSE;
    DWORD dwSize = 0;
    DWORD dwDownloaded = 0;
    LPSTR pszOutBuffer = NULL;
    std::string response;

    if (st.stop_requested()) return;

    hSession = WinHttpOpen(L"LanreAdagba-AudioEditor/1.0",
                           WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                           WINHTTP_NO_PROXY_NAME,
                           WINHTTP_NO_PROXY_BYPASS, 0);

    if (hSession) {
        if (st.stop_requested()) { WinHttpCloseHandle(hSession); return; }
        hConnect = WinHttpConnect(hSession, L"raw.githubusercontent.com",
                                  INTERNET_DEFAULT_HTTPS_PORT, 0);
    }

    if (hConnect) {
        if (st.stop_requested()) { WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return; }
        hRequest = WinHttpOpenRequest(hConnect, L"GET", L"/LanreAdagba/AudioEditor/main/version.json",
                                      NULL, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      WINHTTP_FLAG_SECURE);
    }

    if (hRequest) {
        if (st.stop_requested()) { WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return; }
        bResults = WinHttpSendRequest(hRequest,
                                      WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                      WINHTTP_NO_REQUEST_DATA, 0,
                                      0, 0);
    }

    if (bResults) {
        if (st.stop_requested()) { WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return; }
        bResults = WinHttpReceiveResponse(hRequest, NULL);
    }

    if (bResults) {
        do {
            if (st.stop_requested()) break;
            dwSize = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &dwSize)) {
                break;
            }
            if (dwSize == 0) {
                break;
            }

            pszOutBuffer = new char[dwSize + 1];
            if (!pszOutBuffer) {
                break;
            }

            ZeroMemory(pszOutBuffer, dwSize + 1);

            if (WinHttpReadData(hRequest, (LPVOID)pszOutBuffer, dwSize, &dwDownloaded)) {
                response.append(pszOutBuffer, dwDownloaded);
            }

            delete[] pszOutBuffer;
        } while (dwSize > 0);
    }

    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    if (hSession) WinHttpCloseHandle(hSession);

    if (st.stop_requested()) return;

    if (!response.empty()) {
        auto parseField = [](const std::string& json, const std::string& key) -> std::string {
            size_t pos = json.find("\"" + key + "\"");
            if (pos == std::string::npos) return "";
            pos = json.find(":", pos);
            if (pos == std::string::npos) return "";
            pos = json.find("\"", pos);
            if (pos == std::string::npos) return "";
            size_t endPos = json.find("\"", pos + 1);
            if (endPos == std::string::npos) return "";
            return json.substr(pos + 1, endPos - pos - 1);
        };

        g_updateState.version = parseField(response, "version");
        g_updateState.downloadUrl = parseField(response, "download_url");
        g_updateState.sha256 = parseField(response, "sha256");
        g_updateState.changelogUrl = parseField(response, "changelog_url");

        if (!g_updateState.version.empty() && g_updateState.version != "1.0.0") {
            g_updateState.available.store(true);
        }
    }
    g_updateState.done.store(true);
}

static void checkUpdateWinHTTP() {
    g_updateState.checkerThread = std::make_unique<std::jthread>(runUpdateCheck);
}

static std::string saveFileDialog(int& outFilterIndex) {
    char szFile[260] = { 0 };
    OPENFILENAMEA ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFile = szFile;
    ofn.nMaxFile = sizeof(szFile);
    ofn.lpstrFilter = "WAV Files (*.wav)\0*.wav\0FLAC Files (*.flac)\0*.flac\0";
    ofn.nFilterIndex = outFilterIndex;
    ofn.lpstrFileTitle = NULL;
    ofn.nMaxFileTitle = 0;
    ofn.lpstrInitialDir = NULL;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;

    if (GetSaveFileNameA(&ofn) == TRUE) {
        std::string res = szFile;
        outFilterIndex = ofn.nFilterIndex;
        if (ofn.nFilterIndex == 1) { // WAV
            if (res.length() < 4 || (res.substr(res.length() - 4) != ".wav" && res.substr(res.length() - 4) != ".WAV")) {
                res += ".wav";
            }
        } else if (ofn.nFilterIndex == 2) { // FLAC
            if (res.length() < 5 || (res.substr(res.length() - 5) != ".flac" && res.substr(res.length() - 5) != ".FLAC")) {
                res += ".flac";
            }
        }
        return res;
    }
    return "";
}

static void runBackgroundExport(std::stop_token st, AudioPlaybackEngine& engine, AudioFile audioFile, std::string finalPath, ExportSettings settings) {
    g_exportState.active = true;
    g_exportState.progress = 0.0f;
    g_exportState.done = false;
    g_exportState.success = false;
    g_exportState.wasRF64 = false;
    g_exportState.errorMessage = "";
    
    std::atomic<bool> cancelFlag{false};
    settings.cancelRequested = &cancelFlag;
    
    settings.progressCallback = [](float p) {
        g_exportState.progress = 0.5f + p * 0.5f;
    };
    
    g_exportState.progress = 0.05f;
    DSPProcessor tempDsp;
    tempDsp.initialize(audioFile.sampleRate, audioFile.channels);
    tempDsp.updateSettings(engine.getDSP().getSettings());
    
    if (settings.applyLoudnessNorm) {
        DSPSettings dspSettings = tempDsp.getSettings();
        dspSettings.loudness_normalization_enabled = true;
        dspSettings.target_lufs = settings.targetLufs;
        tempDsp.updateSettings(dspSettings);
    }
    
    auto dspProgressCallback = [](float p) {
        g_exportState.progress = 0.05f + p * 0.45f;
    };
    
    tempDsp.processOffline(audioFile.channelsData, dspProgressCallback, &cancelFlag);
    
    if (st.stop_requested()) {
        cancelFlag.store(true);
    }
    
    if (cancelFlag.load()) {
        g_exportState.active = false;
        g_exportState.done = true;
        g_exportState.success = false;
        g_exportState.errorMessage = "Export cancelled by user.";
        return;
    }
    
    std::error_code ec;
    fs::path targetPath(finalPath);
    fs::path tempPath = targetPath;
    tempPath.replace_extension(targetPath.extension().string() + ".tmp");
    
    bool saveOk = saveAudioFile(tempPath.string(), audioFile, settings);
    
    if (cancelFlag.load() || st.stop_requested()) {
        if (settings.format == ExportFormat::FLAC) {
            // Encoder resources are already cleaned up inside saveFlacFileCustom before it exits on cancel
        }
        std::error_code removeEc;
        fs::remove(tempPath, removeEc);
        
        g_exportState.active = false;
        g_exportState.done = true;
        g_exportState.success = false;
        g_exportState.errorMessage = "Export cancelled by user.";
        return;
    }
    
    if (saveOk) {
        unsigned int bytesPerSample = 2;
        if (settings.sampleFormat == SampleFormat::Int24) bytesPerSample = 3;
        else if (settings.sampleFormat == SampleFormat::Float32) bytesPerSample = 4;
        
        uint64_t pcmDataSize = static_cast<uint64_t>(audioFile.totalFrames) * audioFile.channels * bytesPerSample;
        uint64_t sizeEstimate = 12 + 24 + 8 + pcmDataSize;
        if (sizeEstimate > 3800000000ULL) {
            g_exportState.wasRF64 = true;
        }
        
        if (fs::exists(targetPath)) {
            fs::remove(targetPath, ec);
        }
        fs::rename(tempPath, targetPath, ec);
        
        if (ec) {
            g_exportState.success = false;
            g_exportState.errorMessage = "Failed to rename temp file: " + ec.message();
        } else {
            g_exportState.success = true;
        }
    } else {
        g_exportState.success = false;
        g_exportState.errorMessage = "File saving or verification failed.";
        std::error_code removeEc;
        fs::remove(tempPath, removeEc);
    }
    
    g_exportState.active = false;
    g_exportState.done = true;
}

// --- Preset Management Helpers ---

static bool savePresetFile(const std::string& name, const DSPSettings& s) {
    fs::create_directories("presets");
    std::ofstream out("presets/" + name + ".preset");
    if (!out.is_open()) return false;

    out << "hum_reduction_enabled=" << s.hum_reduction_enabled << "\n"
        << "hum_reduction_amount=" << s.hum_reduction_amount << "\n"
        << "auto_detect_hum=" << s.auto_detect_hum << "\n"
        << "declick_enabled=" << s.declick_enabled << "\n"
        << "declick_sensitivity=" << s.declick_sensitivity << "\n"
        << "wiener_denoise_enabled=" << s.wiener_denoise_enabled << "\n"
        << "wiener_reduction_amount=" << s.wiener_reduction_amount << "\n"
        << "deesser_enabled=" << s.deesser_enabled << "\n"
        << "deesser_frequency=" << s.deesser_frequency << "\n"
        << "deesser_threshold_db=" << s.deesser_threshold_db << "\n"
        << "gate_enabled=" << s.gate_enabled << "\n"
        << "gate_threshold_db=" << s.gate_threshold_db << "\n"
        << "gate_attack_ms=" << s.gate_attack_ms << "\n"
        << "gate_hold_ms=" << s.gate_hold_ms << "\n"
        << "gate_release_ms=" << s.gate_release_ms << "\n"
        << "compressor_enabled=" << s.compressor_enabled << "\n"
        << "compressor_threshold_db=" << s.compressor_threshold_db << "\n"
        << "compressor_ratio=" << s.compressor_ratio << "\n"
        << "compressor_knee_db=" << s.compressor_knee_db << "\n"
        << "compressor_attack_ms=" << s.compressor_attack_ms << "\n"
        << "compressor_release_ms=" << s.compressor_release_ms << "\n"
        << "loudness_normalization_enabled=" << s.loudness_normalization_enabled << "\n"
        << "target_lufs=" << s.target_lufs << "\n"
        << "limiter_enabled=" << s.limiter_enabled << "\n"
        << "limiter_threshold_db=" << s.limiter_threshold_db << "\n"
        << "limiter_release_ms=" << s.limiter_release_ms << "\n"
        << "limiter_lookahead_ms=" << s.limiter_lookahead_ms << "\n";
    return true;
}

static bool loadPresetFile(const std::string& name, DSPSettings& s) {
    std::ifstream in("presets/" + name + ".preset");
    if (!in.is_open()) return false;

    std::string line;
    while (std::getline(in, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        std::stringstream ss(val);

        if (key == "hum_reduction_enabled") ss >> s.hum_reduction_enabled;
        else if (key == "hum_reduction_amount") ss >> s.hum_reduction_amount;
        else if (key == "auto_detect_hum") ss >> s.auto_detect_hum;
        else if (key == "declick_enabled") ss >> s.declick_enabled;
        else if (key == "declick_sensitivity") ss >> s.declick_sensitivity;
        else if (key == "wiener_denoise_enabled") ss >> s.wiener_denoise_enabled;
        else if (key == "wiener_reduction_amount") ss >> s.wiener_reduction_amount;
        else if (key == "deesser_enabled") ss >> s.deesser_enabled;
        else if (key == "deesser_frequency") ss >> s.deesser_frequency;
        else if (key == "deesser_threshold_db") ss >> s.deesser_threshold_db;
        else if (key == "gate_enabled") ss >> s.gate_enabled;
        else if (key == "gate_threshold_db") ss >> s.gate_threshold_db;
        else if (key == "gate_attack_ms") ss >> s.gate_attack_ms;
        else if (key == "gate_hold_ms") ss >> s.gate_hold_ms;
        else if (key == "gate_release_ms") ss >> s.gate_release_ms;
        else if (key == "compressor_enabled") ss >> s.compressor_enabled;
        else if (key == "compressor_threshold_db") ss >> s.compressor_threshold_db;
        else if (key == "compressor_ratio") ss >> s.compressor_ratio;
        else if (key == "compressor_knee_db") ss >> s.compressor_knee_db;
        else if (key == "compressor_attack_ms") ss >> s.compressor_attack_ms;
        else if (key == "compressor_release_ms") ss >> s.compressor_release_ms;
        else if (key == "loudness_normalization_enabled") ss >> s.loudness_normalization_enabled;
        else if (key == "target_lufs") ss >> s.target_lufs;
        else if (key == "limiter_enabled") ss >> s.limiter_enabled;
        else if (key == "limiter_threshold_db") ss >> s.limiter_threshold_db;
        else if (key == "limiter_release_ms") ss >> s.limiter_release_ms;
        else if (key == "limiter_lookahead_ms") ss >> s.limiter_lookahead_ms;
    }
    return true;
}

static std::vector<std::string> getPresetList() {
    std::vector<std::string> list;
    if (!fs::exists("presets")) return list;
    for (const auto& entry : fs::directory_iterator("presets")) {
        if (entry.path().extension() == ".preset") {
            list.push_back(entry.path().stem().string());
        }
    }
    return list;
}

// --- Custom Charcoal Dark Theme Setup ---

void initUITheme() {
    ImGuiStyle& style = ImGui::GetStyle();
    ImVec4* colors = style.Colors;

    style.WindowPadding = ImVec2(12, 12);
    style.FramePadding = ImVec2(6, 4);
    style.CellPadding = ImVec2(6, 4);
    style.ItemSpacing = ImVec2(8, 6);
    style.ItemInnerSpacing = ImVec2(6, 4);
    style.ScrollbarSize = 15.0f;
    style.GrabMinSize = 10.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.TabBorderSize = 1.0f;

    style.WindowRounding = 6.0f;
    style.ChildRounding = 4.0f;
    style.FrameRounding = 4.0f;
    style.PopupRounding = 4.0f;
    style.ScrollbarRounding = 9.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 4.0f;

    // Palette definition
    ImVec4 bgDark         = ImVec4(0.07f, 0.08f, 0.09f, 1.00f); // Charcoal dark background (#121417)
    ImVec4 bgMedium       = ImVec4(0.10f, 0.11f, 0.12f, 1.00f); // Charcoal panels (#1A1D20)
    ImVec4 bgLight        = ImVec4(0.16f, 0.18f, 0.20f, 1.00f); // Slate borders (#2A2E33)
    ImVec4 accentCyan     = ImVec4(0.00f, 0.65f, 0.80f, 1.00f); // Sleek Cyan (#00A5CC)
    ImVec4 accentCyanHover= ImVec4(0.00f, 0.80f, 0.95f, 1.00f); // Radiant Cyan (#00CCF2)
    ImVec4 textOffWhite   = ImVec4(0.88f, 0.90f, 0.92f, 1.00f); 
    ImVec4 textMuted      = ImVec4(0.55f, 0.58f, 0.62f, 1.00f);

    colors[ImGuiCol_Text]                   = textOffWhite;
    colors[ImGuiCol_TextDisabled]           = textMuted;
    colors[ImGuiCol_WindowBg]               = bgDark;
    colors[ImGuiCol_ChildBg]                = bgMedium;
    colors[ImGuiCol_PopupBg]                = bgMedium;
    colors[ImGuiCol_Border]                 = bgLight;
    colors[ImGuiCol_BorderShadow]           = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_FrameBg]                = bgDark;
    colors[ImGuiCol_FrameBgHovered]         = bgLight;
    colors[ImGuiCol_FrameBgActive]          = bgMedium;
    colors[ImGuiCol_TitleBg]                = bgMedium;
    colors[ImGuiCol_TitleBgActive]          = bgMedium;
    colors[ImGuiCol_TitleBgCollapsed]       = bgDark;
    colors[ImGuiCol_MenuBarBg]              = bgMedium;
    colors[ImGuiCol_ScrollbarBg]            = bgDark;
    colors[ImGuiCol_ScrollbarGrab]          = bgLight;
    colors[ImGuiCol_ScrollbarGrabHovered]   = ImVec4(0.24f, 0.27f, 0.30f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabActive]    = accentCyanHover;
    colors[ImGuiCol_CheckMark]              = accentCyanHover;
    colors[ImGuiCol_SliderGrab]             = accentCyan;
    colors[ImGuiCol_SliderGrabActive]       = accentCyanHover;
    colors[ImGuiCol_Button]                 = bgLight;
    colors[ImGuiCol_ButtonHovered]          = accentCyan;
    colors[ImGuiCol_ButtonActive]           = accentCyanHover;
    colors[ImGuiCol_Header]                 = bgLight;
    colors[ImGuiCol_HeaderHovered]          = accentCyan;
    colors[ImGuiCol_HeaderActive]           = accentCyanHover;
    colors[ImGuiCol_Separator]              = bgLight;
    colors[ImGuiCol_SeparatorHovered]       = accentCyan;
    colors[ImGuiCol_SeparatorActive]        = accentCyanHover;
    colors[ImGuiCol_Tab]                    = bgMedium;
    colors[ImGuiCol_TabHovered]             = bgLight;
    colors[ImGuiCol_TabActive]              = bgLight;
    colors[ImGuiCol_TabUnfocused]           = bgMedium;
    colors[ImGuiCol_TabUnfocusedActive]     = bgMedium;
}

// --- Level Meter Widget helper ---

static void drawVerticalMeter(const char* label, float peakDb, float rmsDb, ImVec2 size) {
    ImGui::BeginGroup();
    ImGui::Text("%s", label);
    
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    ImVec2 pos = ImGui::GetCursorScreenPos();
    
    // Draw outer boundary
    drawList->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(20, 22, 24, 255));
    drawList->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(45, 50, 56, 255));
    
    // Map dB (-60 to 0) to [0.0, 1.0] range
    auto dbToPct = [](float db) {
        if (db < -60.0f) return 0.0f;
        if (db > 0.0f) return 1.0f;
        return (db + 60.0f) / 60.0f;
    };
    
    float peakPct = dbToPct(peakDb);
    float rmsPct = dbToPct(rmsDb);
    
    // Draw RMS Level Bar
    if (rmsPct > 0.01f) {
        float h = size.y * rmsPct;
        ImVec2 rMin = ImVec2(pos.x + 2, pos.y + size.y - h);
        ImVec2 rMax = ImVec2(pos.x + size.x - 2, pos.y + size.y);
        
        // Color transition: Cyan-Teal
        drawList->AddRectFilled(rMin, rMax, IM_COL32(0, 150, 170, 220));
    }
    
    // Draw Peak line
    if (peakPct > 0.01f) {
        float y = pos.y + size.y - (size.y * peakPct);
        drawList->AddLine(ImVec2(pos.x + 1, y), ImVec2(pos.x + size.x - 1, y), IM_COL32(0, 229, 255, 255), 2.0f);
    }
    
    ImGui::Dummy(size);
    ImGui::Text("%.1f", peakDb);
    ImGui::EndGroup();
}

// --- Main Layout Renderer ---

void renderUILayout(AudioPlaybackEngine& engine, void* d3dDevice) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    
    ImGuiWindowFlags wFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;
    
    ImGui::Begin("MainRESTWorkspace", nullptr, wFlags);

    // Rebuild waveform cache if a new file is loaded
    if (engine.hasFile() && s_waveCache.totalFrames != engine.getTotalFrames()) {
        rebuildWaveformCache(engine.getLoadedFile());
        s_specCache.undoStack.clear();
        s_specCache.redoStack.clear();
        s_specCache.hasSelection = false;
        s_specCache.dirty = true;
    }

    // --- 1. TOP HEADER PANEL (Transport Controls) ---
    ImGui::BeginChild("HeaderPanel", ImVec2(0, 80), true);
    
    ImGui::Columns(4, "HeaderColumns", false);
    ImGui::SetColumnWidth(0, 180);
    ImGui::SetColumnWidth(1, 260);
    ImGui::SetColumnWidth(2, 450);

    // Column 0: File Dialogs
    if (ImGui::Button("Open File (.wav)", ImVec2(150, 25))) {
        std::string filepath = openFileDialog();
        if (!filepath.empty()) {
            engine.loadFile(filepath);
        }
    }
    if (ImGui::Button("Export File", ImVec2(150, 25))) {
        if (engine.hasFile()) {
            ImGui::OpenPopup("Export Settings");
        }
    }
    
    ImGui::NextColumn();

    // Column 1: Transport
    if (ImGui::Button("Play", ImVec2(50, 30))) {
        engine.play();
    }
    ImGui::SameLine();
    if (ImGui::Button("Pause", ImVec2(50, 30))) {
        engine.pause();
    }
    ImGui::SameLine();
    if (ImGui::Button("Stop", ImVec2(50, 30))) {
        engine.stop();
    }
    ImGui::SameLine();
    
    bool loop = engine.isLooping();
    if (ImGui::Checkbox("Loop", &loop)) {
        engine.setLooping(loop);
    }

    ImGui::NextColumn();

    // Column 2: Status information
    if (engine.hasFile()) {
        ImGui::Text("File: %d Hz | %d Channels", s_waveCache.sampleRate, engine.getLoadedFile().channels);
        ImGui::Text("Time: %.2f / %.2f sec", engine.getCurrentTime(), engine.getDuration());
    } else {
        ImGui::Text("No audio file loaded.");
        ImGui::Text("Use Open File to load a WAV sample.");
    }

    ImGui::NextColumn();

    // Column 3: Volume & Bypass
    float vol = engine.getVolume();
    ImGui::SetNextItemWidth(120);
    if (ImGui::SliderFloat("Volume", &vol, 0.0f, 2.0f, "%.2f")) {
        engine.setVolume(vol);
    }
    
    bool bypass = engine.isDSPBypassed();
    if (ImGui::Checkbox("Bypass DSP (A/B)", &bypass)) {
        engine.setBypassDSP(bypass);
    }

    ImGui::Columns(1);
    ImGui::EndChild();

    // --- 2. LEFT SIDEBAR PANEL (DSP Settings) ---
    float widthLeft = ImGui::GetContentRegionAvail().x - 170; // Reserve space for meters on right
    ImGui::BeginChild("DSPSettingsPanel", ImVec2(widthLeft, ImGui::GetContentRegionAvail().y - 340), true);
    
    ImGui::TextColored(ImVec4(0, 0.8f, 0.95f, 1.0f), "DSP SIGNAL RESTORATION PIPELINE (8-STAGES)");
    ImGui::Separator();

    DSPSettings s = engine.getDSP().getSettings();
    bool changed = false;

    // Stage 1: De-clicker
    if (ImGui::CollapsingHeader("Stage 1: De-clicker")) {
        changed |= ImGui::Checkbox("Enable De-clicker", &s.declick_enabled);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(200);
        changed |= ImGui::SliderFloat("Sensitivity", &s.declick_sensitivity, 0.0f, 1.0f, "%.2f");
    }

    // Stage 2: Hum Notch
    if (ImGui::CollapsingHeader("Stage 2: Hum Notch Filter")) {
        changed |= ImGui::Checkbox("Enable Hum Notch", &s.hum_reduction_enabled);
        changed |= ImGui::Checkbox("Auto-Detect Mains Hum", &s.auto_detect_hum);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(200);
        changed |= ImGui::SliderFloat("Reduction Depth", &s.hum_reduction_amount, 0.0f, 1.0f, "%.2f");
        
        if (s.hum_reduction_enabled) {
            int detected = s.detected_hum_frequency;
            if (detected > 0) {
                ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "Detected Mains Hum: %d Hz", detected);
            } else {
                ImGui::Text("No active hum detected.");
            }
        }
    }

    // Stage 3: Wiener Denoise
    if (ImGui::CollapsingHeader("Stage 3: Spectral Wiener Denoise (OLA)")) {
        changed |= ImGui::Checkbox("Enable Noise Reduction", &s.wiener_denoise_enabled);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(200);
        changed |= ImGui::SliderFloat("Denoise Amount", &s.wiener_reduction_amount, 0.0f, 1.0f, "%.2f");
    }

    // Stage 4: De-esser
    if (ImGui::CollapsingHeader("Stage 4: Vocal De-esser")) {
        changed |= ImGui::Checkbox("Enable De-esser", &s.deesser_enabled);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150);
        changed |= ImGui::SliderFloat("Center Freq (Hz)", &s.deesser_frequency, 3000.0f, 9000.0f, "%.0f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150);
        changed |= ImGui::SliderFloat("Threshold (dB)", &s.deesser_threshold_db, -40.0f, 0.0f, "%.1f");
    }

    // Stage 5: Noise Gate
    if (ImGui::CollapsingHeader("Stage 5: Noise Gate")) {
        changed |= ImGui::Checkbox("Enable Noise Gate", &s.gate_enabled);
        changed |= ImGui::SliderFloat("Gate Threshold (dB)", &s.gate_threshold_db, -80.0f, 0.0f, "%.1f");
        changed |= ImGui::SliderFloat("Attack (ms)", &s.gate_attack_ms, 0.1f, 10.0f, "%.1f");
        changed |= ImGui::SliderFloat("Hold (ms)", &s.gate_hold_ms, 10.0f, 500.0f, "%.0f");
        changed |= ImGui::SliderFloat("Release (ms)", &s.gate_release_ms, 50.0f, 1000.0f, "%.0f");
    }

    // Stage 6: Vocal Compressor
    if (ImGui::CollapsingHeader("Stage 6: Dynamics Compressor")) {
        changed |= ImGui::Checkbox("Enable Compressor", &s.compressor_enabled);
        changed |= ImGui::SliderFloat("Comp Threshold (dB)", &s.compressor_threshold_db, -60.0f, 0.0f, "%.1f");
        changed |= ImGui::SliderFloat("Ratio", &s.compressor_ratio, 1.0f, 10.0f, "%.1f:1");
        changed |= ImGui::SliderFloat("Knee Width (dB)", &s.compressor_knee_db, 0.0f, 12.0f, "%.1f");
        changed |= ImGui::SliderFloat("Comp Attack (ms)", &s.compressor_attack_ms, 1.0f, 100.0f, "%.0f");
        changed |= ImGui::SliderFloat("Comp Release (ms)", &s.compressor_release_ms, 10.0f, 1000.0f, "%.0f");
    }

    // Stage 7: Loudness Normalization
    if (ImGui::CollapsingHeader("Stage 7: Loudness Normalizer")) {
        changed |= ImGui::Checkbox("Enable LUFS Normalization", &s.loudness_normalization_enabled);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150);
        changed |= ImGui::SliderFloat("Target LUFS", &s.target_lufs, -24.0f, -8.0f, "%.1f");
    }

    // Stage 8: Look-ahead Limiter
    if (ImGui::CollapsingHeader("Stage 8: Brickwall Limiter")) {
        changed |= ImGui::Checkbox("Enable Limiter", &s.limiter_enabled);
        changed |= ImGui::SliderFloat("Limit Ceiling (dB)", &s.limiter_threshold_db, -12.0f, 0.0f, "%.1f");
        changed |= ImGui::SliderFloat("Limit Release (ms)", &s.limiter_release_ms, 5.0f, 500.0f, "%.0f");
        changed |= ImGui::SliderFloat("Lookahead (ms)", &s.limiter_lookahead_ms, 1.0f, 10.0f, "%.1f");
    }

    if (changed) {
        engine.getDSP().updateSettings(s);
    }

    ImGui::Separator();
    
    // --- PRESETS PANEL ---
    ImGui::Text("PRESET MANAGER");
    static char presetName[64] = "MyRestorationPreset";
    ImGui::InputText("Preset Name", presetName, sizeof(presetName));
    
    if (ImGui::Button("Save Preset")) {
        savePresetFile(presetName, s);
    }
    ImGui::SameLine();
    
    static int selectedPresetIdx = -1;
    std::vector<std::string> presets = getPresetList();
    
    if (!presets.empty()) {
        std::vector<const char*> presetCstrs;
        for (const auto& pr : presets) {
            presetCstrs.push_back(pr.c_str());
        }
        
        ImGui::SetNextItemWidth(200);
        if (ImGui::Combo("Load Preset", &selectedPresetIdx, presetCstrs.data(), static_cast<int>(presetCstrs.size()))) {
            if (selectedPresetIdx >= 0 && selectedPresetIdx < static_cast<int>(presets.size())) {
                DSPSettings loadedSettings = engine.getDSP().getSettings();
                if (loadPresetFile(presets[selectedPresetIdx], loadedSettings)) {
                    engine.getDSP().updateSettings(loadedSettings);
                    std::cout << "[UI] Loaded preset: " << presets[selectedPresetIdx] << std::endl;
                }
            }
        }
    } else {
        ImGui::TextDisabled("No saved presets found.");
    }

    ImGui::EndChild();

    // --- 3. RIGHT SIDEBAR PANEL (Metering Display) ---
    ImGui::SameLine();
    ImGui::BeginChild("MetersPanel", ImVec2(150, ImGui::GetContentRegionAvail().y - 340), true);
    ImGui::TextColored(ImVec4(0, 0.8f, 0.95f, 1.0f), "METERS");
    ImGui::Separator();

    LevelMetrics metrics = engine.getLevelMetrics();

    ImGui::Columns(2, "MetersColumns", false);
    ImGui::SetColumnWidth(0, 70);
    ImGui::SetColumnWidth(1, 70);

    drawVerticalMeter("Ch L", metrics.peakLeftDb, metrics.rmsLeftDb, ImVec2(35, 140));
    ImGui::NextColumn();
    drawVerticalMeter("Ch R", metrics.peakRightDb, metrics.rmsRightDb, ImVec2(35, 140));

    ImGui::Columns(1);
    ImGui::EndChild();

    // --- 4. BOTTOM VISUALIZER PANEL (Waveform & Spectrogram with Spectral Repair) ---
    ImGui::BeginChild("BottomVisualPanel", ImVec2(0, 320), true);
    
    if (ImGui::BeginTabBar("VisualizerTabBar")) {
        if (ImGui::BeginTabItem("Waveform Visualizer")) {
            ImGui::TextColored(ImVec4(0, 0.8f, 0.95f, 1.0f), "WAVEFORM VISUALIZER");
            if (engine.hasFile() && !s_waveCache.peaks.empty()) {
                ImDrawList* drawList = ImGui::GetWindowDrawList();
                ImVec2 pos = ImGui::GetCursorScreenPos();
                ImVec2 size = ImVec2(ImGui::GetContentRegionAvail().x, 220.0f);

                // Draw background box
                drawList->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(15, 17, 19, 255));
                drawList->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(40, 44, 50, 255));

                float midY = pos.y + size.y / 2.0f;
                float scaleY = size.y / 2.0f * 0.90f;
                float binWidth = size.x / s_waveCache.peaks.size();

                for (size_t i = 0; i < s_waveCache.peaks.size(); ++i) {
                    float x = pos.x + i * binWidth;
                    float yMin = midY + s_waveCache.peaks[i].first * scaleY;
                    float yMax = midY + s_waveCache.peaks[i].second * scaleY;
                    drawList->AddLine(ImVec2(x, yMin), ImVec2(x, yMax), IM_COL32(0, 200, 220, 150), 1.0f);
                }

                // Draw Playhead
                float progress = static_cast<float>(engine.getCurrentFrame()) / s_waveCache.totalFrames;
                float playheadX = pos.x + progress * size.x;
                drawList->AddLine(ImVec2(playheadX, pos.y), ImVec2(playheadX, pos.y + size.y), IM_COL32(255, 60, 120, 255), 2.0f);

                // Seek Trigger
                ImGui::InvisibleButton("##WaveformSeekTrigger", size);
                if (ImGui::IsItemActive()) {
                    ImVec2 mousePos = ImGui::GetMousePos();
                    float pct = (mousePos.x - pos.x) / size.x;
                    pct = std::clamp(pct, 0.0f, 1.0f);
                    size_t targetFrame = static_cast<size_t>(pct * s_waveCache.totalFrames);
                    engine.seekToFrame(targetFrame);
                }
            } else {
                ImGui::TextDisabled("Load a WAV audio file to visualize its waveform.");
            }
            ImGui::EndTabItem();
        }
        
        if (ImGui::BeginTabItem("Spectrogram & Spectral Repair")) {
            if (engine.hasFile() && d3dDevice != nullptr) {
                const AudioFile& audioFile = engine.getLoadedFile();
                
                // Rebuild spectrogram cache if dirty or file changed
                if (s_specCache.dirty || audioFile.totalFrames != s_specCache.loadedFileTotalFrames) {
                    s_specCache.data = SpectralRepair::computeSpectrogram(audioFile, 0); // mono / left channel
                    s_specCache.loadedFileTotalFrames = audioFile.totalFrames;
                    
                    // Create/update D3D9 texture
                    LPDIRECT3DDEVICE9 pDevice = static_cast<LPDIRECT3DDEVICE9>(d3dDevice);
                    if (s_specCache.texture) {
                        static_cast<LPDIRECT3DTEXTURE9>(s_specCache.texture)->Release();
                        s_specCache.texture = nullptr;
                    }
                    
                    HRESULT hr = pDevice->CreateTexture(
                        static_cast<UINT>(s_specCache.data.numColumns),
                        static_cast<UINT>(s_specCache.data.numBins),
                        1,
                        0,
                        D3DFMT_A8R8G8B8,
                        D3DPOOL_MANAGED,
                        reinterpret_cast<LPDIRECT3DTEXTURE9*>(&s_specCache.texture),
                        NULL
                    );
                    
                    if (SUCCEEDED(hr) && s_specCache.texture) {
                        LPDIRECT3DTEXTURE9 pTexture = static_cast<LPDIRECT3DTEXTURE9>(s_specCache.texture);
                        D3DLOCKED_RECT lockedRect;
                        if (SUCCEEDED(pTexture->LockRect(0, &lockedRect, NULL, 0))) {
                            uint32_t* pDest = static_cast<uint32_t*>(lockedRect.pBits);
                            int pitch = lockedRect.Pitch / 4;
                            
                            double fmin = 20.0;
                            double fmax = s_specCache.data.sampleRate / 2.0;
                            double binFreqWidth = s_specCache.data.sampleRate / 2048.0;
                            
                            for (int y = 0; y < 1025; ++y) {
                                float v = 1.0f - static_cast<float>(y) / 1024.0f;
                                int bin = 0;
                                
                                if (s_specCache.isLogFrequency) {
                                    double f = fmin * pow(fmax / fmin, v);
                                    bin = std::clamp(static_cast<int>(f / binFreqWidth), 0, 1024);
                                } else {
                                    bin = std::clamp(static_cast<int>(v * 1024.0f), 0, 1024);
                                }
                                
                                for (int x = 0; x < static_cast<int>(s_specCache.data.numColumns); ++x) {
                                    float db = s_specCache.data.magnitudes[x][bin];
                                    pDest[y * pitch + x] = getMagmaColor(db, s_specCache.dbFloor, s_specCache.dbCeiling);
                                }
                            }
                            pTexture->UnlockRect(0);
                        }
                    }
                    s_specCache.dirty = false;
                }

                // Render UI controls and spectrogram canvas in two columns
                ImGui::Columns(2, "SpectrogramSplit", false);
                ImGui::SetColumnWidth(0, 240); // controls column
                
                // Controls Column
                ImGui::TextColored(ImVec4(0, 0.8f, 0.95f, 1.0f), "SPECTRAL REPAIR TOOLS");
                ImGui::Separator();
                
                ImGui::Checkbox("Log Frequency Scale", &s_specCache.isLogFrequency);
                if (ImGui::IsItemEdited()) {
                    s_specCache.dirty = true;
                }
                
                ImGui::SliderFloat("Floor (dB)", &s_specCache.dbFloor, -120.0f, -40.0f, "%.0f dB");
                if (ImGui::IsItemEdited()) s_specCache.dirty = true;
                ImGui::SliderFloat("Ceiling (dB)", &s_specCache.dbCeiling, -30.0f, 10.0f, "%.0f dB");
                if (ImGui::IsItemEdited()) s_specCache.dirty = true;
                
                ImGui::Separator();
                
                if (s_specCache.hasSelection) {
                    ImGui::Text("Selection: %.2fs - %.2fs", s_specCache.selection.startTime, s_specCache.selection.endTime);
                    ImGui::Text("Freqs: %.0fHz - %.0fHz", s_specCache.selection.startFreq, s_specCache.selection.endFreq);
                    
                    ImGui::SetNextItemWidth(120);
                    ImGui::SliderFloat("Atten (dB)", &s_specCache.attenuationDb, -60.0f, 0.0f, "%.1f dB");
                    
                    if (ImGui::Button("Surgical Attenuate", ImVec2(180, 25))) {
                        AudioFile& file = const_cast<AudioFile&>(engine.getLoadedFile());
                        SpectralHistoryItem history;
                        if (SpectralRepair::applyAttenuation(file, s_specCache.selection, s_specCache.attenuationDb, 0, history)) {
                            // Copy left changes to right in stereo files for uniformity
                            if (file.channels > 1) {
                                SpectralHistoryItem dummy;
                                SpectralRepair::applyAttenuation(file, s_specCache.selection, s_specCache.attenuationDb, 1, dummy);
                            }
                            s_specCache.undoStack.push_back(std::move(history));
                            s_specCache.redoStack.clear();
                            s_specCache.dirty = true;
                        }
                    }
                    
                    if (ImGui::Button("Interpolate (Repair)", ImVec2(180, 25))) {
                        AudioFile& file = const_cast<AudioFile&>(engine.getLoadedFile());
                        SpectralHistoryItem history;
                        if (SpectralRepair::applyInterpolation(file, s_specCache.selection, 0, history)) {
                            if (file.channels > 1) {
                                SpectralHistoryItem dummy;
                                SpectralRepair::applyInterpolation(file, s_specCache.selection, 1, dummy);
                            }
                            s_specCache.undoStack.push_back(std::move(history));
                            s_specCache.redoStack.clear();
                            s_specCache.dirty = true;
                        }
                    }
                } else {
                    ImGui::TextDisabled("Drag on spectrogram to\nselect a region to repair.");
                }
                
                ImGui::Separator();
                
                if (ImGui::Button("Undo Repair", ImVec2(90, 22)) && !s_specCache.undoStack.empty()) {
                    AudioFile& file = const_cast<AudioFile&>(engine.getLoadedFile());
                    undoSpectralRepair(file);
                }
                ImGui::SameLine();
                if (ImGui::Button("Redo Repair", ImVec2(90, 22)) && !s_specCache.redoStack.empty()) {
                    AudioFile& file = const_cast<AudioFile&>(engine.getLoadedFile());
                    redoSpectralRepair(file);
                }

                ImGui::NextColumn();

                // Spectrogram Canvas Column
                if (s_specCache.texture) {
                    ImDrawList* drawList = ImGui::GetWindowDrawList();
                    ImVec2 pos = ImGui::GetCursorScreenPos();
                    ImVec2 size = ImVec2(ImGui::GetContentRegionAvail().x, 220.0f);
                    
                    // Render texture
                    ImGui::Image(static_cast<ImTextureID>(s_specCache.texture), size);
                    
                    // Draw Playhead overlay
                    float progress = static_cast<float>(engine.getCurrentFrame()) / s_waveCache.totalFrames;
                    float playheadX = pos.x + progress * size.x;
                    drawList->AddLine(ImVec2(playheadX, pos.y), ImVec2(playheadX, pos.y + size.y), IM_COL32(255, 60, 120, 220), 2.0f);

                    // Track drag interaction
                    ImGui::SetCursorScreenPos(pos);
                    ImGui::InvisibleButton("##SpectrogramCanvasInteraction", size);
                    
                    double fileDuration = engine.getDuration();
                    double fmin = 20.0;
                    double fmax = s_specCache.data.sampleRate / 2.0;

                    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                        ImVec2 mouseStart = ImGui::GetIO().MouseClickedPos[0];
                        ImVec2 mousePos = ImGui::GetMousePos();
                        
                        // Map pixels to coordinates
                        float startPctX = (mouseStart.x - pos.x) / size.x;
                        float endPctX = (mousePos.x - pos.x) / size.x;
                        startPctX = std::clamp(startPctX, 0.0f, 1.0f);
                        endPctX = std::clamp(endPctX, 0.0f, 1.0f);
                        
                        s_specCache.selection.startTime = std::min(startPctX, endPctX) * fileDuration;
                        s_specCache.selection.endTime = std::max(startPctX, endPctX) * fileDuration;

                        float startPctY = 1.0f - (mouseStart.y - pos.y) / size.y;
                        float endPctY = 1.0f - (mousePos.y - pos.y) / size.y;
                        startPctY = std::clamp(startPctY, 0.0f, 1.0f);
                        endPctY = std::clamp(endPctY, 0.0f, 1.0f);

                        if (s_specCache.isLogFrequency) {
                            s_specCache.selection.startFreq = fmin * pow(fmax / fmin, std::min(startPctY, endPctY));
                            s_specCache.selection.endFreq = fmin * pow(fmax / fmin, std::max(startPctY, endPctY));
                        } else {
                            s_specCache.selection.startFreq = std::min(startPctY, endPctY) * fmax;
                            s_specCache.selection.endFreq = std::max(startPctY, endPctY) * fmax;
                        }
                        
                        s_specCache.hasSelection = (s_specCache.selection.endTime - s_specCache.selection.startTime > 0.001);
                    } else if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        // Click to clear selection or seek
                        s_specCache.hasSelection = false;
                        ImVec2 mousePos = ImGui::GetMousePos();
                        float pct = (mousePos.x - pos.x) / size.x;
                        pct = std::clamp(pct, 0.0f, 1.0f);
                        size_t targetFrame = static_cast<size_t>(pct * s_waveCache.totalFrames);
                        engine.seekToFrame(targetFrame);
                    }
                    
                    // Draw semi-transparent selection box overlay
                    if (s_specCache.hasSelection) {
                        float px1 = pos.x + static_cast<float>(s_specCache.selection.startTime / fileDuration) * size.x;
                        float px2 = pos.x + static_cast<float>(s_specCache.selection.endTime / fileDuration) * size.x;
                        
                        float v1 = 0.0f, v2 = 0.0f;
                        if (s_specCache.isLogFrequency) {
                            v1 = static_cast<float>(log(s_specCache.selection.startFreq / fmin) / log(fmax / fmin));
                            v2 = static_cast<float>(log(s_specCache.selection.endFreq / fmin) / log(fmax / fmin));
                        } else {
                            v1 = static_cast<float>(s_specCache.selection.startFreq / fmax);
                            v2 = static_cast<float>(s_specCache.selection.endFreq / fmax);
                        }
                        
                        float py1 = pos.y + (1.0f - v1) * size.y;
                        float py2 = pos.y + (1.0f - v2) * size.y;
                        
                        // Draw outline and transparent fill
                        drawList->AddRectFilled(ImVec2(px1, py1), ImVec2(px2, py2), IM_COL32(0, 255, 255, 50));
                        drawList->AddRect(ImVec2(px1, py1), ImVec2(px2, py2), IM_COL32(0, 255, 255, 200), 0.0f, 0, 1.5f);
                    }
                } else {
                    ImGui::TextDisabled("Creating DirectX 9 Spectrogram texture...");
                }
                
                ImGui::Columns(1);
            } else {
                ImGui::TextDisabled("Load a WAV audio file to display its spectrogram.");
            }
            ImGui::EndTabItem();
        }
        
        ImGui::EndTabBar();
    }
    
    ImGui::EndChild();

    // --- Startup Update Checker ---
    static bool updateChecked = false;
    if (!updateChecked) {
        updateChecked = true;
        checkUpdateWinHTTP();
    }

    // --- Export Settings Popup Modal ---
    if (ImGui::BeginPopupModal("Export Settings", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        static int formatIdx = 0; // 0 = WAV, 1 = FLAC
        static int sampleRateIdx = 0; // 0 = Original, 1 = 44.1kHz, 2 = 48kHz, 3 = 96kHz
        static int sampleFormatIdx = 0; // WAV: 0=16-bit, 1=24-bit, 2=32-bit float; FLAC: 0=16-bit, 1=24-bit
        static bool applyDither = true;
        static bool applyLoudnessNorm = false;
        static float targetLufs = -16.0f;
        
        ImGui::TextColored(ImVec4(0.0f, 0.8f, 0.95f, 1.0f), "Export Configuration Settings");
        ImGui::Separator();
        
        // Format selector
        const char* formats[] = { "WAV (.wav)", "FLAC (.flac)" };
        ImGui::Combo("Output Format", &formatIdx, formats, IM_ARRAYSIZE(formats));
        
        // Sample Rate selector
        const char* sampleRates[] = { "Original", "44100 Hz", "48000 Hz", "96000 Hz" };
        ImGui::Combo("Sample Rate", &sampleRateIdx, sampleRates, IM_ARRAYSIZE(sampleRates));
        
        // Sample Format selector based on format
        if (formatIdx == 0) { // WAV
            const char* wavFormats[] = { "16-bit Signed Integer", "24-bit Signed Integer", "32-bit Float" };
            ImGui::Combo("Bit Depth", &sampleFormatIdx, wavFormats, IM_ARRAYSIZE(wavFormats));
        } else { // FLAC
            const char* flacFormats[] = { "16-bit Signed Integer", "24-bit Signed Integer" };
            if (sampleFormatIdx > 1) sampleFormatIdx = 1;
            ImGui::Combo("Bit Depth", &sampleFormatIdx, flacFormats, IM_ARRAYSIZE(flacFormats));
        }
        
        // Dithering option (disabled for Float32)
        bool isFloat = (formatIdx == 0 && sampleFormatIdx == 2);
        if (isFloat) {
            applyDither = false;
            ImGui::BeginDisabled();
        }
        ImGui::Checkbox("Apply PCG32 TPDF Dither", &applyDither);
        if (isFloat) {
            ImGui::EndDisabled();
        }
        
        // Loudness Normalization option
        ImGui::Checkbox("Target LUFS Normalization", &applyLoudnessNorm);
        if (!applyLoudnessNorm) {
            ImGui::BeginDisabled();
        }
        ImGui::SliderFloat("Target LUFS", &targetLufs, -23.0f, -10.0f, "%.1f LUFS");
        if (!applyLoudnessNorm) {
            ImGui::EndDisabled();
        }
        
        ImGui::Separator();
        
        if (ImGui::Button("Export File...", ImVec2(120, 25))) {
            int filterIdx = formatIdx + 1; // 1 = WAV, 2 = FLAC
            std::string filepath = saveFileDialog(filterIdx);
            if (!filepath.empty()) {
                ExportSettings settings;
                settings.format = (formatIdx == 0) ? ExportFormat::WAV : ExportFormat::FLAC;
                if (settings.format == ExportFormat::WAV) {
                    settings.sampleFormat = (sampleFormatIdx == 0) ? SampleFormat::Int16 :
                                            (sampleFormatIdx == 1) ? SampleFormat::Int24 : SampleFormat::Float32;
                } else {
                    settings.sampleFormat = (sampleFormatIdx == 0) ? SampleFormat::Int16 : SampleFormat::Int24;
                }
                
                if (sampleRateIdx == 1) settings.sampleRate = 44100;
                else if (sampleRateIdx == 2) settings.sampleRate = 48000;
                else if (sampleRateIdx == 3) settings.sampleRate = 96000;
                else settings.sampleRate = 0; // Original
                
                settings.applyDither = applyDither;
                settings.applyLoudnessNorm = applyLoudnessNorm;
                settings.targetLufs = targetLufs;
                
                g_exportState.settings = settings;
                g_exportState.targetPath = filepath;
                g_exportState.cancelRequested = false;
                g_exportState.active = true;
                
                g_exportState.workerThread = std::make_unique<std::jthread>(
                    runBackgroundExport, std::ref(engine), engine.getLoadedFile(), filepath, settings
                );
                
                ImGui::OpenPopup("Exporting...");
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120, 25))) {
            ImGui::CloseCurrentPopup();
        }
        
        ImGui::EndPopup();
    }
    
    // --- Export Progress Popup Modal ---
    if (ImGui::BeginPopupModal("Exporting...", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        float progress = g_exportState.progress.load();
        
        ImGui::TextColored(ImVec4(0.0f, 0.8f, 0.95f, 1.0f), "Processing and Exporting...");
        ImGui::Separator();
        
        if (progress < 0.5f) {
            ImGui::Text("Phase 1: Offline DSP Restoration Pipeline...");
        } else {
            ImGui::Text("Phase 2: Writing and Encoding File...");
        }
        
        ImGui::ProgressBar(progress, ImVec2(300, 20));
        
        if (ImGui::Button("Cancel Export", ImVec2(300, 25))) {
            g_exportState.cancelRequested = true;
            if (g_exportState.workerThread) {
                g_exportState.workerThread->request_stop();
            }
        }
        
        if (g_exportState.done.load()) {
            ImGui::CloseCurrentPopup();
            ImGui::OpenPopup("Export Status");
        }
        
        ImGui::EndPopup();
    }
    
    // --- Export Status Notification Modal ---
    if (ImGui::BeginPopupModal("Export Status", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (g_exportState.success.load()) {
            ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.4f, 1.0f), "Export Completed Successfully!");
            if (g_exportState.wasRF64.load()) {
                ImGui::TextColored(ImVec4(0.9f, 0.8f, 0.1f, 1.0f), "File upgraded to RF64 (Large File Support enabled).");
            }
            ImGui::Text("Saved to: %s", g_exportState.targetPath.c_str());
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.2f, 0.2f, 1.0f), "Export Failed or Cancelled.");
            ImGui::Text("Error: %s", g_exportState.errorMessage.c_str());
        }
        
        ImGui::Separator();
        if (ImGui::Button("OK", ImVec2(200, 25))) {
            g_exportState.done = false;
            ImGui::CloseCurrentPopup();
        }
        
        ImGui::EndPopup();
    }

    // Display update banner if available at the top of workspace (drawn in next frame)
    if (g_updateState.available.load()) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.1f, 0.25f, 0.15f, 1.0f));
        ImGui::SetCursorPos(ImVec2(10, 10)); // Draw banner floating at the top of workspace
        ImGui::BeginChild("UpdateBanner", ImVec2(viewport->WorkSize.x - 20, 30), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::Text("A new version (%s) is available! SHA-256: %s", g_updateState.version.c_str(), g_updateState.sha256.c_str());
        ImGui::SameLine();
        if (ImGui::Button("Download Now")) {
            openUrlInBrowser(g_updateState.downloadUrl);
        }
        ImGui::SameLine();
        if (ImGui::Button("Changelog")) {
            openUrlInBrowser(g_updateState.changelogUrl);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    ImGui::End();
}
