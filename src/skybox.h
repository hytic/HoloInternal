#pragma once
// Custom skyboxes - client-side only.
//
// Put equirectangular (360 x 180, 2:1) PNG/JPG panoramas in a "skyboxes" folder next to the DLL.
// The image is decoded with Windows Imaging Component on our worker thread, uploaded into a
// Unity Texture2D on the main thread, put on a Skybox/Panoramic material and assigned to
// RenderSettings.skybox. The game's sky renderer (Vision.Rendering.VisionSkyRendererPass) has a
// static mode that reads _MainTex/_Tint/_Exposure/_Rotation - the Panoramic property names - so
// in dynamic-sky areas we can also switch the DynamicSky components off to fall back to it.
#include <Windows.h>
#include <wincodec.h>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "unity.h"

namespace skybox {

// ---------------------------------------------------------------------------
//  Shared state (menu = render thread, decoding = worker thread, Unity = main thread)
// ---------------------------------------------------------------------------
std::mutex               stateLock;
std::vector<std::string> files;          // file names in the skyboxes folder
std::string              folder;         // full path with trailing backslash
std::string              status = "No skybox loaded";
std::string              requested;      // file the menu asked to load (worker picks it up)

std::atomic<bool>  active{ false };
std::atomic<bool>  overrideDynamic{ true };
std::atomic<float> rotation{ 0.0f };
std::atomic<float> exposure{ 1.0f };

void SetStatus(const std::string& s)
{
    { std::lock_guard<std::mutex> g(stateLock); status = s; }
    Log("[sky] %s\n", s.c_str());
}

std::string GetStatus() { std::lock_guard<std::mutex> g(stateLock); return status; }

// ---------------------------------------------------------------------------
//  Folder listing
// ---------------------------------------------------------------------------
void Refresh()
{
    std::vector<std::string> found;
    CreateDirectoryA(folder.c_str(), nullptr);
    for (const char* pattern : { "*.png", "*.jpg", "*.jpeg", "*.bmp" }) {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((folder + pattern).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) found.push_back(fd.cFileName); }
        while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    std::lock_guard<std::mutex> g(stateLock);
    files.swap(found);
}

void Request(const std::string& file)
{
    std::lock_guard<std::mutex> g(stateLock);
    requested = file;
}

// ---------------------------------------------------------------------------
//  Image decoding (worker thread)
// ---------------------------------------------------------------------------
struct Image {
    std::string name;
    UINT w = 0, h = 0;
    std::vector<uint8_t> rgba;   // bottom-up rows, as Unity expects
};

std::shared_ptr<Image> Decode(const std::string& path, std::string* err)
{
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::shared_ptr<Image> img;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;

    std::wstring wpath(path.begin(), path.end());
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) hr = factory->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr)) hr = conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);

    UINT w = 0, h = 0;
    if (SUCCEEDED(hr)) hr = conv->GetSize(&w, &h);
    if (SUCCEEDED(hr) && (w == 0 || h == 0 || w > 16384 || h > 16384)) {
        *err = "Image size not supported (max 16384 px)";
        hr = E_FAIL;
    } else if (SUCCEEDED(hr)) {
        img = std::make_shared<Image>();
        img->w = w;
        img->h = h;
        img->rgba.resize(static_cast<size_t>(w) * h * 4);
        std::vector<uint8_t> topDown(img->rgba.size());
        hr = conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(topDown.size()), topDown.data());
        if (SUCCEEDED(hr)) {
            // WIC is top-down, Unity textures are bottom-up.
            for (UINT y = 0; y < h; ++y)
                memcpy(&img->rgba[static_cast<size_t>(h - 1 - y) * w * 4], &topDown[static_cast<size_t>(y) * w * 4], w * 4);
        } else {
            img.reset();
        }
    }
    if (FAILED(hr) && err->empty()) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Couldn't decode image (0x%08lX)", static_cast<unsigned long>(hr));
        *err = buf;
    }

    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    if (SUCCEEDED(hrCo)) CoUninitialize();
    return SUCCEEDED(hr) ? img : nullptr;
}

// ---------------------------------------------------------------------------
//  Unity side (main thread only)
// ---------------------------------------------------------------------------
const MethodInfo *rsGetSkybox, *rsSetSkybox;
const MethodInfo *matCtorShader, *matCtorMaterial, *matHasProp, *matSetTex, *matGetTex, *matSetFloat, *matSetColor, *matGetShader;
const MethodInfo *shaderFind, *shaderFindProp, *objGetName, *objSetHideFlags, *objDestroy, *findAllOfType;
Il2CppClass *shaderClass;
const MethodInfo *texCtor, *texLoadRaw, *texApply, *texSetWrap;
const MethodInfo *behGetEnabled, *behSetEnabled;
Il2CppClass *materialClass, *textureClass, *dynSkyClass;

std::unique_ptr<u::Handle> origSkybox;   // what the scene had before we touched it
std::unique_ptr<u::Handle> ourMaterial;
std::unique_ptr<u::Handle> ourTexture;
std::vector<u::Handle>     disabledDynSky;

bool Init(const std::string& dllDir)
{
    folder = dllDir + "skyboxes\\";
    Refresh();

    Il2CppClass* rs     = il2cpp::FindClass("UnityEngine", "RenderSettings");
    Il2CppClass* shader = shaderClass = il2cpp::FindClass("UnityEngine", "Shader");
    Il2CppClass* uobj   = il2cpp::FindClass("UnityEngine", "Object");
    Il2CppClass* beh    = il2cpp::FindClass("UnityEngine", "Behaviour");
    materialClass = il2cpp::FindClass("UnityEngine", "Material");
    textureClass  = il2cpp::FindClass("UnityEngine", "Texture2D");
    dynSkyClass   = il2cpp::FindClass("DynamicSkySystem.Core", "DynamicSky");

    rsGetSkybox     = u::Method(rs, "get_skybox", 0);
    rsSetSkybox     = u::Method(rs, "set_skybox", 1);
    matCtorShader   = u::MethodSig(materialClass, ".ctor", { "UnityEngine.Shader" });
    matCtorMaterial = u::MethodSig(materialClass, ".ctor", { "UnityEngine.Material" });
    matHasProp      = u::MethodSig(materialClass, "HasProperty", { "System.String" });
    matSetTex       = u::MethodSig(materialClass, "SetTexture", { "System.String", "UnityEngine.Texture" });
    matGetTex       = u::MethodSig(materialClass, "GetTexture", { "System.String" });
    matSetFloat     = u::MethodSig(materialClass, "SetFloat", { "System.String", "System.Single" });
    matSetColor     = u::MethodSig(materialClass, "SetColor", { "System.String", "UnityEngine.Color" });
    matGetShader    = u::Method(materialClass, "get_shader", 0);
    shaderFind      = u::MethodSig(shader, "Find", { "System.String" });
    shaderFindProp  = u::MethodSig(shader, "FindPropertyIndex", { "System.String" });
    findAllOfType   = u::MethodSig(il2cpp::FindClass("UnityEngine", "Resources"), "FindObjectsOfTypeAll", { "System.Type" });
    objGetName      = u::Method(uobj, "get_name", 0);
    objSetHideFlags = u::Method(uobj, "set_hideFlags", 1);
    objDestroy      = u::MethodSig(uobj, "Destroy", { "UnityEngine.Object" });
    texCtor         = u::MethodSig(textureClass, ".ctor", { "System.Int32", "System.Int32", "UnityEngine.TextureFormat", "System.Boolean" });
    texLoadRaw      = u::MethodSig(textureClass, "LoadRawTextureData", { "System.IntPtr", "System.Int32" });
    texApply        = u::MethodSig(textureClass, "Apply", { "System.Boolean", "System.Boolean" });
    texSetWrap      = u::Method(il2cpp::FindClass("UnityEngine", "Texture"), "set_wrapMode", 1);
    behGetEnabled   = u::Method(beh, "get_enabled", 0);
    behSetEnabled   = u::Method(beh, "set_enabled", 1);

    bool ok = rsGetSkybox && rsSetSkybox && materialClass && textureClass && matSetTex && texCtor && texLoadRaw && texApply;
    if (!ok) LogFile("[sky] missing: getSkybox %d setSkybox %d matSetTex %d texCtor %d loadRaw %d apply %d\n",
                     !!rsGetSkybox, !!rsSetSkybox, !!matSetTex, !!texCtor, !!texLoadRaw, !!texApply);
    return ok;
}

std::string NameOf(Il2CppObject* o)
{
    if (!o) return "<none>";
    return u::ToUtf8(u::Invoke(objGetName, o, nullptr));
}

bool HasProp(Il2CppObject* mat, const char* prop)
{
    bool has = false;
    void* args[] = { u::Str(prop) };
    return mat && matHasProp && u::InvokeValue(matHasProp, mat, args, &has) && has;
}

// Every loaded object of a type, including assets that aren't in the scene (shaders, materials).
std::vector<Il2CppObject*> AllObjects(Il2CppClass* k)
{
    if (!findAllOfType || !k) return {};
    void* a[] = { u::TypeOf(k) };
    return u::ArrayItems(u::Invoke(findAllOfType, nullptr, a));
}

bool ShaderHas(Il2CppObject* shader, const char* prop)
{
    int idx = -1;
    void* a[] = { u::Str(prop) };
    return shader && shaderFindProp && u::InvokeValue(shaderFindProp, shader, a, &idx) && idx >= 0;
}

bool ContainsNoCase(const std::string& s, const char* needle)
{
    std::string a = s, b = needle;
    for (auto& c : a) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    for (auto& c : b) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return a.find(b) != std::string::npos;
}

// The game's sky pass reads these four from the sky material in its static (non-dynamic) mode.
const char* kSkyProps[] = { "_MainTex", "_Tint", "_Exposure", "_Rotation" };

int ScoreShader(Il2CppObject* shader, const std::string& name)
{
    if (!ShaderHas(shader, "_MainTex")) return 0;
    int score = 0;
    for (const char* p : kSkyProps) score += ShaderHas(shader, p) ? 2 : 0;
    if (ContainsNoCase(name, "sky")) score += 3;
    if (ContainsNoCase(name, "panoram")) score += 2;
    return score;
}

// Unity's Skybox/Panoramic if the build has it, otherwise the best loaded shader that exposes
// the sky properties (usually the game's own sky shader).
Il2CppObject* PickSkyShader(std::string* name)
{
    if (shaderFind) {
        void* a[] = { u::Str("Skybox/Panoramic") };
        if (Il2CppObject* s = u::Invoke(shaderFind, nullptr, a)) { *name = "Skybox/Panoramic"; return s; }
    }
    Il2CppObject* best = nullptr;
    int bestScore = 0;
    for (Il2CppObject* s : AllObjects(shaderClass)) {
        std::string n = NameOf(s);
        int score = ScoreShader(s, n);
        if (score > bestScore) { bestScore = score; best = s; *name = n; }
    }
    // Need _MainTex plus either a "sky" name or most of the sky properties.
    return bestScore >= 9 ? best : nullptr;
}

void KeepAlive(Il2CppObject* o)
{
    int dontUnload = 32;   // HideFlags.DontUnloadUnusedAsset - survive scene changes
    void* args[] = { &dontUnload };
    if (o && objSetHideFlags) u::Invoke(objSetHideFlags, o, args);
}

void DestroyObj(std::unique_ptr<u::Handle>& h)
{
    if (h && objDestroy)
        if (Il2CppObject* o = h->get()) { void* args[] = { o }; u::Invoke(objDestroy, nullptr, args); }
    h.reset();
}

Il2CppObject* NewObject(Il2CppClass* k, const MethodInfo* ctor, void** args)
{
    Il2CppObject* o = il2cpp_object_new ? il2cpp_object_new(k) : nullptr;
    if (!o) return nullptr;
    bool ok = false;
    u::Invoke(ctor, o, args, &ok);
    return ok ? o : nullptr;
}

void ApplyParams()  // main thread
{
    Il2CppObject* mat = ourMaterial ? ourMaterial->get() : nullptr;
    if (!mat || !matSetFloat) return;
    float rot = rotation, exp = exposure;
    void* a1[] = { u::Str("_Rotation"), &rot };
    void* a2[] = { u::Str("_Exposure"), &exp };
    u::Invoke(matSetFloat, mat, a1);
    u::Invoke(matSetFloat, mat, a2);
}

void SetDynamicSkyEnabled(bool enable)  // main thread
{
    if (!dynSkyClass || !behSetEnabled) return;
    if (enable) {
        bool on = true;
        void* args[] = { &on };
        for (auto& h : disabledDynSky) if (Il2CppObject* o = h.get()) u::Invoke(behSetEnabled, o, args);
        disabledDynSky.clear();
        return;
    }
    for (Il2CppObject* o : u::FindObjects(dynSkyClass)) {
        bool on = false;
        if (!u::InvokeValue(behGetEnabled, o, nullptr, &on) || !on) continue;
        bool off = false;
        void* args[] = { &off };
        bool ok = false;
        u::Invoke(behSetEnabled, o, args, &ok);
        if (ok) disabledDynSky.emplace_back(o);
    }
}

// Builds a sky material around `tex`. Prefers Unity's Skybox/Panoramic; falls back to a copy
// of the scene's current skybox material if that one has a _MainTex slot.
Il2CppObject* MakeMaterial(Il2CppObject* tex, std::string* how)
{
    Il2CppObject* mat = nullptr;
    std::string shaderName;
    if (matCtorShader) {
        if (Il2CppObject* shader = PickSkyShader(&shaderName)) {
            LogFile("[sky] step: picked shader '%s'\n", shaderName.c_str());
            void* c[] = { shader };
            mat = NewObject(materialClass, matCtorShader, c);
            if (mat) *how = "shader " + shaderName;
        } else {
            LogFile("[sky] step: no suitable loaded shader\n");
        }
    }
    if (!mat && matCtorMaterial) {
        Il2CppObject* cur = u::Invoke(rsGetSkybox, nullptr, nullptr);
        if (cur && HasProp(cur, "_MainTex")) {
            void* c[] = { cur };
            mat = NewObject(materialClass, matCtorMaterial, c);
            if (mat) *how = "copy of scene sky (" + NameOf(cur) + ")";
        }
    }
    if (!mat) return nullptr;
    LogFile("[sky] step: material created (%s)\n", how->c_str());

    void* st[] = { u::Str("_MainTex"), tex };
    u::Invoke(matSetTex, mat, st);
    if (matSetColor) {
        float white[4] = { 0.5f, 0.5f, 0.5f, 0.5f };   // Panoramic's neutral tint is 0.5 grey
        void* sc[] = { u::Str("_Tint"), white };
        u::Invoke(matSetColor, mat, sc);
    }
    KeepAlive(mat);
    return mat;
}

// Main thread - (re)assign our material as the scene skybox. `previousOurs` is the material we
// are replacing (when switching images), so it isn't mistaken for the scene's own sky.
void Assign(Il2CppObject* previousOurs = nullptr)
{
    Il2CppObject* mat = ourMaterial ? ourMaterial->get() : nullptr;
    if (!mat) return;
    Il2CppObject* cur = u::Invoke(rsGetSkybox, nullptr, nullptr);
    if (cur != mat) {
        if (!cur || cur != previousOurs)   // scene's own sky (first apply, or a new scene loaded)
            origSkybox = cur ? std::make_unique<u::Handle>(cur) : nullptr;
        void* a[] = { mat };
        u::Invoke(rsSetSkybox, nullptr, a);
    }
    if (overrideDynamic) SetDynamicSkyEnabled(false);
}

void Upload(std::shared_ptr<Image> img)  // main thread
{
    int fmtRGBA32 = 4;      // TextureFormat.RGBA32
    bool mips = false;      // mips cause a visible seam on panoramas
    int w = static_cast<int>(img->w), h = static_cast<int>(img->h);
    void* ctorArgs[] = { &w, &h, &fmtRGBA32, &mips };
    Il2CppObject* tex = NewObject(textureClass, texCtor, ctorArgs);
    if (!tex) { SetStatus("Failed to create texture"); return; }

    void* data = img->rgba.data();
    int size = static_cast<int>(img->rgba.size());
    void* loadArgs[] = { &data, &size };
    bool ok = false;
    u::Invoke(texLoadRaw, tex, loadArgs, &ok);
    bool updateMips = false, noLongerReadable = true;   // free the CPU copy
    void* applyArgs[] = { &updateMips, &noLongerReadable };
    if (ok) u::Invoke(texApply, tex, applyArgs, &ok);
    if (!ok) { SetStatus("Failed to upload texture"); return; }
    if (texSetWrap) { int clamp = 1; void* a[] = { &clamp }; u::Invoke(texSetWrap, tex, a); }
    KeepAlive(tex);
    LogFile("[sky] step: texture uploaded %dx%d\n", w, h);

    std::string how;
    Il2CppObject* mat = MakeMaterial(tex, &how);
    if (!mat) {
        void* d[] = { tex };
        if (objDestroy) u::Invoke(objDestroy, nullptr, d);
        SetStatus("No usable sky shader in this game build - use 'Log sky info' and send me the log");
        return;
    }

    // Swap in the new texture/material, then free the previous ones.
    auto oldMat = std::move(ourMaterial);
    auto oldTex = std::move(ourTexture);
    ourTexture  = std::make_unique<u::Handle>(tex);
    ourMaterial = std::make_unique<u::Handle>(mat);
    ApplyParams();
    LogFile("[sky] step: params set\n");
    Assign(oldMat ? oldMat->get() : nullptr);
    LogFile("[sky] step: assigned as scene sky\n");
    active = true;
    DestroyObj(oldMat);
    DestroyObj(oldTex);

    char buf[256];
    snprintf(buf, sizeof(buf), "Showing %s (%dx%d) via %s", img->name.c_str(), w, h, how.c_str());
    SetStatus(buf);
}

void Restore()  // main thread
{
    if (active) {
        Il2CppObject* orig = origSkybox ? origSkybox->get() : nullptr;
        void* a[] = { orig };
        u::Invoke(rsSetSkybox, nullptr, a);
    }
    SetDynamicSkyEnabled(true);
    active = false;
    origSkybox.reset();
    DestroyObj(ourMaterial);
    DestroyObj(ourTexture);
    SetStatus("Game sky restored");
}

void Tick()  // main thread - new scenes reset RenderSettings.skybox / respawn DynamicSky
{
    if (!active) return;
    Assign();
    if (!overrideDynamic && !disabledDynSky.empty()) SetDynamicSkyEnabled(true);
}

void LogInfo()  // main thread - everything needed to debug a scene where it doesn't show
{
    Il2CppObject* cur = u::Invoke(rsGetSkybox, nullptr, nullptr);
    Log("[sky] ---- sky info ----\n");
    Log("[sky] RenderSettings.skybox: %s\n", NameOf(cur).c_str());
    if (cur && matGetShader) Log("[sky]   shader: %s\n", NameOf(u::Invoke(matGetShader, cur, nullptr)).c_str());
    for (const char* p : { "_MainTex", "_Tex", "_Tint", "_Exposure", "_Rotation", "_SkyParam" }) {
        bool has = HasProp(cur, p);
        std::string tex;
        if (has && matGetTex && (strcmp(p, "_MainTex") == 0 || strcmp(p, "_Tex") == 0)) {
            void* a[] = { u::Str(p) };
            tex = " = " + NameOf(u::Invoke(matGetTex, cur, a));
        }
        Log("[sky]   %s: %s%s\n", p, has ? "yes" : "no", tex.c_str());
    }
    void* a[] = { u::Str("Skybox/Panoramic") };
    Log("[sky] Skybox/Panoramic shader available: %s\n", (shaderFind && u::Invoke(shaderFind, nullptr, a)) ? "yes" : "no");

    // Every loaded shader that looks sky-related or exposes the sky properties.
    auto shaders = AllObjects(shaderClass);
    Log("[sky] loaded shaders: %zu - candidates (props: MainTex Tint Exposure Rotation):\n", shaders.size());
    int listed = 0;
    for (Il2CppObject* s : shaders) {
        std::string n = NameOf(s);
        bool props[4];
        int count = 0;
        for (int i = 0; i < 4; ++i) count += (props[i] = ShaderHas(s, kSkyProps[i])) ? 1 : 0;
        if (!ContainsNoCase(n, "sky") && count < 3) continue;
        if (++listed > 40) break;
        Log("[sky]   %-60s %d%d%d%d  score %d\n", n.c_str(), props[0], props[1], props[2], props[3], ScoreShader(s, n));
    }
    std::string picked;
    Log("[sky] would use: %s\n", PickSkyShader(&picked) ? picked.c_str() : "<nothing suitable>");

    // Materials using sky shaders (the game's own sky pass material should be among these).
    listed = 0;
    for (Il2CppObject* m : AllObjects(materialClass)) {
        Il2CppObject* sh = matGetShader ? u::Invoke(matGetShader, m, nullptr) : nullptr;
        std::string sn = NameOf(sh), mn = NameOf(m);
        if (!ContainsNoCase(sn, "sky") && !ContainsNoCase(mn, "sky")) continue;
        if (++listed > 30) break;
        Log("[sky]   material %-40s shader %s\n", mn.c_str(), sn.c_str());
    }
    if (dynSkyClass) {
        auto skies = u::FindObjects(dynSkyClass);
        int enabled = 0;
        for (Il2CppObject* o : skies) { bool on = false; if (u::InvokeValue(behGetEnabled, o, nullptr, &on) && on) ++enabled; }
        Log("[sky] DynamicSky components: %zu (%d enabled, %zu disabled by us)\n", skies.size(), enabled, disabledDynSky.size());
    }
    Log("[sky] custom skybox active: %s\n", active ? "yes" : "no");
}

// Worker thread: decode a requested file, then hand it to the main thread.
void PollRequests()
{
    std::string file;
    {
        std::lock_guard<std::mutex> g(stateLock);
        file.swap(requested);
    }
    if (file.empty()) return;
    SetStatus("Loading " + file + "...");
    std::string err;
    auto img = Decode(folder + file, &err);
    if (!img) { SetStatus(file + ": " + err); return; }
    img->name = file;
    u::mt::Post([img] { Upload(img); });
}

} // namespace skybox
