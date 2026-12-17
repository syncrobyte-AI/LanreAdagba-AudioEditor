#pragma once

#include <string>
#include <memory>
#include <Windows.h>

class AudioPlaybackEngine;

class UIEngine {
public:
    explicit UIEngine(AudioPlaybackEngine& playbackEngine);
    ~UIEngine();

    // Create the Win32 window and initialize D3D9 + ImGui
    bool initialize(const std::string& windowTitle, int width, int height);

    // Run the main Win32 message & rendering loop (blocks until window is closed)
    void run();

    // Shutdown and release resources
    void shutdown();

    // Getter for HWND
    HWND getHWND() const { return m_hwnd; }

private:
    // Win32 window proc
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT memberWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    // DirectX 9 helper methods
    bool createD3DDevice();
    void cleanupD3DDevice();
    void resetD3DDevice();

    // Audio Playback Engine reference
    AudioPlaybackEngine& m_playbackEngine;

    // Window and D3D handles
    HWND m_hwnd = nullptr;
    WNDCLASSEXA m_wndClass = {};
    void* m_d3d = nullptr;          // points to IDirect3D9
    void* m_d3dDevice = nullptr;    // points to IDirect3DDevice9
    void* m_d3dpp = nullptr;        // points to D3DPRESENT_PARAMETERS

    int m_windowWidth = 1280;
    int m_windowHeight = 720;
    bool m_deviceLost = false;
};
