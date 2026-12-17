#include "UIEngine.h"
#include "AudioEngine.h"
#include <d3d9.h>
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx9.h"
#include "UILayout.h"
#include <dwmapi.h>
#include <iostream>

// Link to ImGui Win32 implementation message handler
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

UIEngine::UIEngine(AudioPlaybackEngine& playbackEngine) : m_playbackEngine(playbackEngine) {
}

UIEngine::~UIEngine() {
    shutdown();
}

bool UIEngine::initialize(const std::string& windowTitle, int width, int height) {
    m_windowWidth = width;
    m_windowHeight = height;

    // 1. Register window class
    m_wndClass.cbSize = sizeof(WNDCLASSEXA);
    m_wndClass.style = CS_CLASSDC;
    m_wndClass.lpfnWndProc = wndProc;
    m_wndClass.hInstance = GetModuleHandleA(NULL);
    m_wndClass.lpszClassName = "LanreAdagbaAudioEditorUIClass";
    m_wndClass.hCursor = LoadCursorA(NULL, IDC_ARROW);
    
    if (!RegisterClassExA(&m_wndClass)) {
        std::cerr << "[UIEngine] Failed to register window class" << std::endl;
        return false;
    }

    // 2. Create Window
    m_hwnd = CreateWindowExA(
        0,
        m_wndClass.lpszClassName,
        windowTitle.c_str(),
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        m_windowWidth,
        m_windowHeight,
        NULL,
        NULL,
        m_wndClass.hInstance,
        this
    );

    if (!m_hwnd) {
        std::cerr << "[UIEngine] Failed to create Win32 window" << std::endl;
        UnregisterClassA(m_wndClass.lpszClassName, m_wndClass.hInstance);
        return false;
    }

    // Apply Immersive Dark Mode to the window frame (Windows 10/11)
    BOOL useDarkMode = TRUE;
    HRESULT hr = DwmSetWindowAttribute(m_hwnd, 20, &useDarkMode, sizeof(useDarkMode));
    if (FAILED(hr)) {
        DwmSetWindowAttribute(m_hwnd, 19, &useDarkMode, sizeof(useDarkMode));
    }

    // 3. Initialize DirectX 9
    if (!createD3DDevice()) {
        std::cerr << "[UIEngine] Failed to initialize DirectX 9 Device" << std::endl;
        DestroyWindow(m_hwnd);
        UnregisterClassA(m_wndClass.lpszClassName, m_wndClass.hInstance);
        return false;
    }

    // 4. Show Window
    ShowWindow(m_hwnd, SW_SHOWDEFAULT);
    UpdateWindow(m_hwnd);

    // 5. Initialize Dear ImGui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard; // Enable Keyboard Controls
    
    // Set custom Charcoal Dark theme styles
    initUITheme();

    ImGui_ImplWin32_Init(m_hwnd);
    ImGui_ImplDX9_Init(static_cast<LPDIRECT3DDEVICE9>(m_d3dDevice));

    return true;
}

void UIEngine::run() {
    if (!m_hwnd || !m_d3dDevice) return;

    MSG msg;
    ZeroMemory(&msg, sizeof(msg));

    LPDIRECT3DDEVICE9 pDevice = static_cast<LPDIRECT3DDEVICE9>(m_d3dDevice);

    while (msg.message != WM_QUIT) {
        // Handle window messages
        if (PeekMessageA(&msg, NULL, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
            continue;
        }

        // Handle D3D device lost / reset cases
        if (m_deviceLost) {
            HRESULT hr = pDevice->TestCooperativeLevel();
            if (hr == D3DERR_DEVICELOST) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            if (hr == D3DERR_DEVICENOTRESET) {
                resetD3DDevice();
                m_deviceLost = false;
            }
        }

        // 1. Start ImGui Frame
        ImGui_ImplDX9_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        // 2. Draw our application layout
        renderUILayout(m_playbackEngine, m_d3dDevice);

        // 3. Finish ImGui Frame and Render
        ImGui::EndFrame();
        pDevice->SetRenderState(D3DRS_ZENABLE, FALSE);
        pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        pDevice->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        
        // Background clear color (Dark Slate matching Charcoal Theme background)
        D3DCOLOR clearColor = D3DCOLOR_RGBA(19, 21, 23, 255);
        pDevice->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, clearColor, 1.0f, 0);

        if (pDevice->BeginScene() >= 0) {
            ImGui::Render();
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            pDevice->EndScene();
        }

        // Present backbuffer
        HRESULT hr = pDevice->Present(NULL, NULL, NULL, NULL);
        if (hr == D3DERR_DEVICELOST) {
            m_deviceLost = true;
        }
    }
}

void UIEngine::shutdown() {
    // Uninit ImGui
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplDX9_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }

    // Uninit D3D
    cleanupD3DDevice();

    // Destroy Window
    if (m_hwnd) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
        UnregisterClassA(m_wndClass.lpszClassName, m_wndClass.hInstance);
    }
}

bool UIEngine::createD3DDevice() {
    LPDIRECT3D9 pD3D = Direct3DCreate9(D3D_SDK_VERSION);
    if (!pD3D) return false;
    m_d3d = pD3D;

    D3DPRESENT_PARAMETERS* pD3DPP = new D3DPRESENT_PARAMETERS();
    ZeroMemory(pD3DPP, sizeof(*pD3DPP));
    pD3DPP->Windowed = TRUE;
    pD3DPP->SwapEffect = D3DSWAPEFFECT_DISCARD;
    pD3DPP->BackBufferFormat = D3DFMT_UNKNOWN;
    pD3DPP->EnableAutoDepthStencil = TRUE;
    pD3DPP->AutoDepthStencilFormat = D3DFMT_D16;
    pD3DPP->PresentationInterval = D3DPRESENT_INTERVAL_ONE; // VSync enabled for smooth scrolling
    m_d3dpp = pD3DPP;

    LPDIRECT3DDEVICE9 pDevice = nullptr;
    HRESULT hr = pD3D->CreateDevice(
        D3DADAPTER_DEFAULT,
        D3DDEVTYPE_HAL,
        m_hwnd,
        D3DCREATE_HARDWARE_VERTEXPROCESSING,
        pD3DPP,
        &pDevice
    );
    
    if (FAILED(hr)) {
        // Fallback to Software Vertex Processing for VM / hardware compatibility
        hr = pD3D->CreateDevice(
            D3DADAPTER_DEFAULT,
            D3DDEVTYPE_HAL,
            m_hwnd,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING,
            pD3DPP,
            &pDevice
        );
        if (FAILED(hr)) {
            cleanupD3DDevice();
            return false;
        }
    }
    
    m_d3dDevice = pDevice;
    return true;
}

void UIEngine::cleanupD3DDevice() {
    if (m_d3dDevice) {
        static_cast<LPDIRECT3DDEVICE9>(m_d3dDevice)->Release();
        m_d3dDevice = nullptr;
    }
    if (m_d3dpp) {
        delete static_cast<D3DPRESENT_PARAMETERS*>(m_d3dpp);
        m_d3dpp = nullptr;
    }
    if (m_d3d) {
        static_cast<LPDIRECT3D9>(m_d3d)->Release();
        m_d3d = nullptr;
    }
}

void UIEngine::resetD3DDevice() {
    if (!m_d3dDevice || !m_d3dpp) return;
    
    LPDIRECT3DDEVICE9 pDevice = static_cast<LPDIRECT3DDEVICE9>(m_d3dDevice);
    D3DPRESENT_PARAMETERS* pD3DPP = static_cast<D3DPRESENT_PARAMETERS*>(m_d3dpp);

    ImGui_ImplDX9_InvalidateDeviceObjects();
    
    pD3DPP->BackBufferWidth = m_windowWidth;
    pD3DPP->BackBufferHeight = m_windowHeight;
    
    HRESULT hr = pDevice->Reset(pD3DPP);
    if (hr == D3DERR_DEVICELOST) {
        m_deviceLost = true;
        return;
    }
    
    ImGui_ImplDX9_CreateDeviceObjects();
}

LRESULT CALLBACK UIEngine::wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
        return true;
    }
    
    UIEngine* engine = nullptr;
    if (msg == WM_NCCREATE) {
        CREATESTRUCT* pCreate = reinterpret_cast<CREATESTRUCT*>(lParam);
        engine = reinterpret_cast<UIEngine*>(pCreate->lpCreateParams);
        SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(engine));
    } else {
        engine = reinterpret_cast<UIEngine*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
    }

    if (engine) {
        return engine->memberWndProc(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

LRESULT UIEngine::memberWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_SIZE: {
            if (m_d3dDevice && wParam != SIZE_MINIMIZED) {
                m_windowWidth = LOWORD(lParam);
                m_windowHeight = HIWORD(lParam);
                resetD3DDevice();
            }
            return 0;
        }
        case WM_SYSCOMMAND: {
            if ((wParam & 0xFFF0) == SC_KEYMENU) // Disable Alt menu shortcut
                return 0;
            break;
        }
        case WM_DESTROY: {
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}
