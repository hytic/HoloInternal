#pragma once
// Dear ImGui overlay drawn inside the game's D3D11 swap chain (Present / Present1 hooks).
// Present runs on Unity's render thread; window messages arrive on the main thread,
// so ImGui access is serialized with a mutex.
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <atomic>
#include <cstdio>
#include <functional>
#include <mutex>
#include <vector>
#include "MinHook.h"
#include "log.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace overlay {

std::atomic<bool> menuOpen{ false };
std::atomic<bool> unloadRequested{ false };   // set by the menu's Unload button
std::atomic<bool> shutdownRequested{ false };
std::atomic<bool> shutdownDone{ false };
std::function<void()> drawMenu;               // set by dllmain, called on the render thread

std::mutex lock;
bool initialized = false;
bool failed = false;
HWND hwnd = nullptr;
WNDPROC origWndProc = nullptr;
ID3D11Device* device = nullptr;
ID3D11DeviceContext* context = nullptr;
ID3D11RenderTargetView* rtv = nullptr;

using Present_t  = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1_t = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using Resize_t   = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
Present_t  oPresent  = nullptr;
Present1_t oPresent1 = nullptr;
Resize_t   oResize   = nullptr;
void* tPresent = nullptr;
void* tPresent1 = nullptr;
void* tResize = nullptr;
thread_local bool inPresent = false;   // Present may call Present1 internally - draw once

bool IsInputMessage(UINT msg)
{
    return (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
           (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_INPUT;
}

// Window messages arrive on the game's main thread, but ImGui lives on the render thread.
// The window proc must NEVER wait on the render thread (that deadlocks Unity), so it only
// copies messages into this queue; the render thread feeds them to ImGui before each frame.
struct QueuedMsg { UINT msg; WPARAM w; LPARAM l; };
std::mutex             inputLock;     // held only for a push / swap - nothing else
std::vector<QueuedMsg> inputQueue;

bool IsForImGui(UINT msg)
{
    return (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
           msg == WM_MOUSELEAVE || msg == WM_SETFOCUS || msg == WM_KILLFOCUS;
}

LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM w, LPARAM l)
{
    if (menuOpen) {
        if (IsForImGui(msg)) {
            std::lock_guard<std::mutex> g(inputLock);
            if (inputQueue.size() < 512) inputQueue.push_back({ msg, w, l });
        }
        // Keep mouse/keyboard away from the game while the menu is open.
        if (IsInputMessage(msg))
            return msg == WM_INPUT ? DefWindowProcW(h, msg, w, l) : 0;
    }
    return CallWindowProcW(origWndProc, h, msg, w, l);
}

void FeedQueuedInput()  // render thread, overlay lock held
{
    std::vector<QueuedMsg> msgs;
    {
        std::lock_guard<std::mutex> g(inputLock);
        msgs.swap(inputQueue);
    }
    for (const QueuedMsg& m : msgs)
        ImGui_ImplWin32_WndProcHandler(hwnd, m.msg, m.w, m.l);
}

void CreateRTV(IDXGISwapChain* sc)
{
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&bb))) || !bb) return;
    if (FAILED(device->CreateRenderTargetView(bb, nullptr, &rtv))) {
        // Typeless back buffers need an explicit view format.
        D3D11_TEXTURE2D_DESC td{};
        bb->GetDesc(&td);
        D3D11_RENDER_TARGET_VIEW_DESC rd{};
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rd.Format = (td.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS) ? DXGI_FORMAT_B8G8R8A8_UNORM
                  : (td.Format == DXGI_FORMAT_R10G10B10A2_TYPELESS) ? DXGI_FORMAT_R10G10B10A2_UNORM
                  : (td.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS) ? DXGI_FORMAT_R16G16B16A16_FLOAT
                  : DXGI_FORMAT_R8G8B8A8_UNORM;
        device->CreateRenderTargetView(bb, &rd, &rtv);
    }
    bb->Release();
}

bool Init(IDXGISwapChain* sc)
{
    if (FAILED(sc->GetDevice(IID_PPV_ARGS(&device))) || !device) {
        Log("[!] Overlay: game isn't using D3D11 (D3D12/Vulkan not supported) - menu disabled, hotkeys still work.\n");
        failed = true;
        return false;
    }
    device->GetImmediateContext(&context);
    DXGI_SWAP_CHAIN_DESC sd{};
    sc->GetDesc(&sd);
    hwnd = sd.OutputWindow;
    LogFile("[overlay] init: device %p, hwnd %p, %ux%u fmt %d, buffers %u, swap effect %d\n", static_cast<void*>(device),
        static_cast<void*>(hwnd), sd.BufferDesc.Width, sd.BufferDesc.Height, static_cast<int>(sd.BufferDesc.Format),
        sd.BufferCount, static_cast<int>(sd.SwapEffect));

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;

    LogFile("[overlay] init: ImGui context created\n");
    if (!ImGui_ImplWin32_Init(hwnd)) Log("[!] overlay: ImGui_ImplWin32_Init failed\n");
    // The IME hook calls Imm* on the game window from the render thread, which waits for the
    // main thread - part of the freeze when clicking the menu. The menu has no text boxes.
    ImGui::GetPlatformIO().Platform_SetImeDataFn = nullptr;
    LogFile("[overlay] init: win32 backend ok\n");
    if (!ImGui_ImplDX11_Init(device, context)) Log("[!] overlay: ImGui_ImplDX11_Init failed\n");
    LogFile("[overlay] init: dx11 backend ok\n");
    origWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WndProc)));
    LogFile("[overlay] init: window proc hooked (orig %p)\n", reinterpret_cast<void*>(origWndProc));
    initialized = true;
    LogFile("[overlay] ready\n");
    return true;
}

void RestoreWndProc()
{
    if (hwnd && origWndProc) {
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(origWndProc));
        origWndProc = nullptr;
    }
}

void Teardown()  // render thread, lock held
{
    RestoreWndProc();
    if (initialized) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        initialized = false;
    }
    if (rtv) { rtv->Release(); rtv = nullptr; }
    if (context) { context->Release(); context = nullptr; }
    if (device) { device->Release(); device = nullptr; }
}

void Render(IDXGISwapChain* sc)
{
    std::lock_guard<std::mutex> g(lock);
    if (shutdownRequested) {
        if (!shutdownDone) { Teardown(); shutdownDone = true; }
        return;
    }
    if (failed) return;
    if (!initialized && !Init(sc)) return;
    static bool drawing = false;   // render thread only
    if (!menuOpen) { drawing = false; return; }   // nothing to draw - skip the ImGui frame entirely
    LOG_ONCE("[overlay] first menu frame\n");
    if (!rtv) CreateRTV(sc);
    if (!rtv) { LOG_ONCE("[!] overlay: couldn't create render target view\n"); return; }
    LOG_ONCE("[overlay] rtv ok\n");

    if (!drawing) {
        // Menu just (re)opened - forget any button/key that was held while it was closed.
        ImGui::GetIO().ClearInputMouse();
        ImGui::GetIO().ClearInputKeys();
        drawing = true;
    }
    FeedQueuedInput();

    ImGui_ImplDX11_NewFrame();
    LOG_ONCE("[overlay] dx11 NewFrame ok\n");
    ImGui_ImplWin32_NewFrame();
    LOG_ONCE("[overlay] win32 NewFrame ok\n");
    ImGui::NewFrame();
    LOG_ONCE("[overlay] ImGui NewFrame ok\n");
    ImGui::GetIO().MouseDrawCursor = true;
    if (drawMenu) drawMenu();
    LOG_ONCE("[overlay] menu built\n");
    ImGui::Render();
    LOG_ONCE("[overlay] ImGui Render ok\n");

    // Draw on top of the game's back buffer, then put Unity's targets back.
    ID3D11RenderTargetView* oldRtv = nullptr;
    ID3D11DepthStencilView* oldDsv = nullptr;
    context->OMGetRenderTargets(1, &oldRtv, &oldDsv);
    context->OMSetRenderTargets(1, &rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    context->OMSetRenderTargets(1, &oldRtv, oldDsv);
    if (oldRtv) oldRtv->Release();
    if (oldDsv) oldDsv->Release();
    LOG_ONCE("[overlay] first frame drawn\n");
}

HRESULT STDMETHODCALLTYPE hkPresent(IDXGISwapChain* sc, UINT sync, UINT flags)
{
    LOG_ONCE("[overlay] Present hook hit\n");
    inPresent = true;
    if (!(flags & DXGI_PRESENT_TEST)) Render(sc);
    HRESULT hr = oPresent(sc, sync, flags);
    inPresent = false;
    return hr;
}

HRESULT STDMETHODCALLTYPE hkPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* p)
{
    LOG_ONCE("[overlay] Present1 hook hit (nested in Present: %d)\n", inPresent ? 1 : 0);
    if (!inPresent && !(flags & DXGI_PRESENT_TEST)) Render(sc);
    return oPresent1(sc, sync, flags, p);
}

HRESULT STDMETHODCALLTYPE hkResize(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl)
{
    {
        std::lock_guard<std::mutex> g(lock);
        if (rtv) { rtv->Release(); rtv = nullptr; }   // must drop back-buffer refs before resizing
    }
    HRESULT hr = oResize(sc, n, w, h, f, fl);
    LogFile("[overlay] ResizeBuffers %ux%u -> 0x%08lX\n", w, h, static_cast<unsigned long>(hr));
    return hr;
}

// Grabs the swap-chain vtable from a throwaway device and hooks it (shared by all swap chains).
bool Install()
{
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"holointernal_dummy";
    RegisterClassExW(&wc);
    HWND dummy = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100,
                                 nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = dummy;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                               D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    if (FAILED(hr))
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                           D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    bool ok = false;
    if (SUCCEEDED(hr) && sc) {
        void** vt = *reinterpret_cast<void***>(sc);
        tPresent = vt[8];
        tResize  = vt[13];
        IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1) {
            tPresent1 = (*reinterpret_cast<void***>(sc1))[22];
            sc1->Release();
        }
        ok = MH_CreateHook(tPresent, reinterpret_cast<void*>(&hkPresent), reinterpret_cast<void**>(&oPresent)) == MH_OK &&
             MH_CreateHook(tResize, reinterpret_cast<void*>(&hkResize), reinterpret_cast<void**>(&oResize)) == MH_OK;
        if (ok && tPresent1 && MH_CreateHook(tPresent1, reinterpret_cast<void*>(&hkPresent1), reinterpret_cast<void**>(&oPresent1)) != MH_OK)
            tPresent1 = nullptr;
        if (ok) {
            MH_EnableHook(tPresent);
            MH_EnableHook(tResize);
            if (tPresent1) MH_EnableHook(tPresent1);
        }
    }
    if (sc) sc->Release();
    if (ctx) ctx->Release();
    if (dev) dev->Release();
    if (dummy) DestroyWindow(dummy);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    if (!ok) Log("[!] Overlay: couldn't hook D3D11 - menu disabled, hotkeys still work.\n");
    return ok;
}

// Worker thread. Lets the render thread tear ImGui down, then removes the hooks.
void Uninstall()
{
    menuOpen = false;
    shutdownRequested = true;
    ULONGLONG until = GetTickCount64() + 1500;
    while (!shutdownDone && !failed && initialized && GetTickCount64() < until) Sleep(10);
    if (!shutdownDone) {   // no frame came through (minimized?) - at least put the window proc back
        std::lock_guard<std::mutex> g(lock);
        RestoreWndProc();
    }
    for (void* t : { tPresent, tPresent1, tResize })
        if (t) { MH_DisableHook(t); MH_RemoveHook(t); }
    tPresent = tPresent1 = tResize = nullptr;
}

} // namespace overlay
