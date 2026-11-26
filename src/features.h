#pragma once
// Client-side visual features. Everything that touches Unity runs on the main thread via
// u::mt::Post / RunSync; feature state below is only touched from those tasks.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "unity.h"

namespace cfg {
    // FOV
    constexpr float kDefaultFov = 90.0f;
    constexpr float kFovStep    = 5.0f;
    constexpr float kFovMin     = 30.0f;
    constexpr float kFovMax     = 150.0f;

    // FPS unlock: -1 = uncapped. Set e.g. 144 / 240 to cap.
    constexpr int   kFpsTarget  = -1;

    // Render scale presets cycled by F7 (URP clamps to 0.1 - 2.0).
    constexpr float kRenderScales[] = { 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f };

    // Time-of-day presets cycled by F8 (hours, 24h clock).
    struct SkyPreset { const char* name; double hour; };
    constexpr SkyPreset kSkyPresets[] = {
        { "Sunrise", 6.0 }, { "Noon", 12.0 }, { "Sunset", 17.5 }, { "Night", 0.0 },
    };

    // Volume components switched off by F6 - blur / lens / screen effects only.
    // Color grading, tonemapping, AO, fog and lighting are left alone so the game keeps its look.
    inline const char* kPostEffectsOff[] = {
        // URP built-ins
        "Bloom", "DepthOfField", "MotionBlur", "FilmGrain", "ChromaticAberration",
        "LensDistortion", "Vignette", "PaniniProjection",
        // VL.Rendering
        "VLBloom", "VLDOF", "VLMotionBlur",
        // Sirius.PostProcessing
        "BloomVolume", "FastDofVolume", "DirectionalBlurVolume", "RadialBlurVolume",
        "ScreenDropletsVolume", "ScreenFrostVolume", "HeatDistortionVolume", "ImpactFramesVolume",
    };
}

// ============================================================================
//  FOV - hooks Unity's native Camera.set_fieldOfView / set_focalLength so
//  Cinemachine can't overwrite our value. Main camera only.
// ============================================================================
namespace fov {
    std::atomic<bool>  enabled{ false };
    std::atomic<float> value{ cfg::kDefaultFov };
    std::atomic<float> gameFov{ -1.0f };   // last FOV the game itself tried to set

    const MethodInfo* miGetMain = nullptr;
    const MethodInfo* miSetFov  = nullptr;
    using GetMain_t = Il2CppObject* (*)(const MethodInfo*);

    // Unity 2023+/6 icalls take the native object pointer ("_Injected(IntPtr, float)").
    bool   selfIsNative    = false;
    size_t cachedPtrOffset = 0x10;   // UnityEngine.Object.m_CachedPtr

    // (self, value, passthrough) - 3rd register forwarded untouched so this fits both
    // the 2-arg icall and the 3-arg managed wrapper fallback.
    using Setter_t = void (*)(void*, float, void*);
    enum { kFov = 0, kFocal = 1, kHookCount };
    struct Hook {
        const char*       prop;
        void*             target = nullptr;
        Setter_t          orig = nullptr;
        std::atomic<long> calls{ 0 }, mainCalls{ 0 };
    } hooks[kHookCount] = { { "fieldOfView" }, { "focalLength" } };

    bool inApply = false;   // main thread: true while Apply() is calling the setter

    bool IsMainCamera(void* self)
    {
        if (!self) return false;
        auto* mainObj = reinterpret_cast<GetMain_t>(*reinterpret_cast<void* const*>(miGetMain))(miGetMain);
        if (!mainObj) return false;
        void* key = selfIsNative
            ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(mainObj) + cachedPtrOffset)
            : static_cast<void*>(mainObj);
        return key == self;
    }

    template <int I>
    void hkSetter(void* self, float v, void* extra)
    {
        Hook& h = hooks[I];
        ++h.calls;
        if (IsMainCamera(self)) {
            ++h.mainCalls;
            if (I == kFov) {
                if (!inApply) gameFov = v;   // remember the game's own value for restoring
                if (enabled) v = value;
            } else if (enabled) {
                return;  // physical-camera mode: drop focal-length writes so our FOV sticks
            }
        }
        h.orig(self, v, extra);
    }

    void* ResolveSetter(Il2CppClass* camera, const char* prop)
    {
        char buf[160];
        if (selfIsNative) snprintf(buf, sizeof(buf), "UnityEngine.Camera::set_%s_Injected(System.IntPtr,System.Single)", prop);
        else              snprintf(buf, sizeof(buf), "UnityEngine.Camera::set_%s(System.Single)", prop);
        if (il2cpp_resolve_icall)
            if (void* p = il2cpp_resolve_icall(buf)) return p;

        if (!selfIsNative) {
            snprintf(buf, sizeof(buf), "set_%s", prop);
            if (const MethodInfo* mi = il2cpp_class_get_method_from_name(camera, buf, 1)) {
                Log("[~] %s: icall not found, hooking managed wrapper instead\n", prop);
                return *reinterpret_cast<void* const*>(mi);
            }
        }
        return nullptr;
    }

    template <int I>
    bool InstallHook(Il2CppClass* camera)
    {
        Hook& h = hooks[I];
        h.target = ResolveSetter(camera, h.prop);
        if (!h.target) { Log("[!] Couldn't find setter for Camera.%s\n", h.prop); return false; }
        if (MH_CreateHook(h.target, reinterpret_cast<void*>(&hkSetter<I>), reinterpret_cast<void**>(&h.orig)) != MH_OK ||
            MH_EnableHook(h.target) != MH_OK) {
            Log("[!] Failed to hook Camera.%s\n", h.prop);
            h.target = nullptr;
            return false;
        }
        return true;
    }

    void PrintStats()
    {
        Log("[i] FOV setter calls - fieldOfView: %ld (main cam %ld) | focalLength: %ld (main cam %ld) | game FOV %.1f\n",
               hooks[kFov].calls.load(), hooks[kFov].mainCalls.load(),
               hooks[kFocal].calls.load(), hooks[kFocal].mainCalls.load(), gameFov.load());
    }

    // Main thread only. Goes through our hook, which substitutes `value` if enabled.
    void Apply(float v)
    {
        Il2CppObject* cam = u::Invoke(miGetMain, nullptr, nullptr);
        if (!cam) return;
        void* args[] = { &v };
        inApply = true;
        u::Invoke(miSetFov, cam, args);
        inApply = false;
    }

    bool Init()
    {
        Il2CppClass* camera = il2cpp::FindClass("UnityEngine", "Camera");
        if (!camera) { Log("[!] UnityEngine.Camera not found\n"); return false; }
        miGetMain = il2cpp_class_get_method_from_name(camera, "get_main", 0);
        miSetFov  = il2cpp_class_get_method_from_name(camera, "set_fieldOfView", 1);
        if (!miGetMain || !miSetFov || !*reinterpret_cast<void* const*>(miGetMain)) {
            Log("[!] Camera.get_main / set_fieldOfView not found\n");
            return false;
        }
        selfIsNative = il2cpp_class_get_method_from_name(camera, "set_fieldOfView_Injected", 2) != nullptr;
        if (selfIsNative) {
            Il2CppClass* uobj = il2cpp::FindClass("UnityEngine", "Object");
            if (FieldInfo* f = uobj ? il2cpp::FindField(uobj, "m_CachedPtr") : nullptr)
                cachedPtrOffset = il2cpp_field_get_offset(f);
        }
        bool ok = InstallHook<kFov>(camera);
        InstallHook<kFocal>(camera);
        return ok;
    }

    void Toggle()
    {
        enabled = !enabled;
        float v = enabled ? value.load() : gameFov.load();
        if (v > 0.0f) u::mt::Post([v] { Apply(v); });
        Log("[*] FOV %s (%.0f)\n", enabled ? "ON" : "OFF", value.load());
    }

    void Adjust(float delta)
    {
        value = std::clamp(value + delta, cfg::kFovMin, cfg::kFovMax);
        if (enabled) { float v = value; u::mt::Post([v] { Apply(v); }); }
        Log("[*] FOV %s (%.0f)\n", enabled ? "ON" : "OFF", value.load());
    }

    void Restore()  // main thread
    {
        if (enabled && gameFov > 0.0f) { enabled = false; Apply(gameFov); }
        enabled = false;
    }

    void Unhook()
    {
        for (Hook& h : hooks)
            if (h.target) { MH_DisableHook(h.target); MH_RemoveHook(h.target); h.target = nullptr; }
    }
}

// ============================================================================
//  FPS unlock - vSync off + Application.targetFrameRate
// ============================================================================
namespace fps {
    std::atomic<bool> enabled{ false };
    bool saved = false;
    int  origVsync = 1, origTarget = -1;
    const MethodInfo *getVsync, *setVsync, *getTarget, *setTarget, *getFrameCount;

    bool Init()
    {
        Il2CppClass* qs  = il2cpp::FindClass("UnityEngine", "QualitySettings");
        Il2CppClass* app = il2cpp::FindClass("UnityEngine", "Application");
        Il2CppClass* tm  = il2cpp::FindClass("UnityEngine", "Time");
        getVsync  = u::Method(qs,  "get_vSyncCount", 0);
        setVsync  = u::Method(qs,  "set_vSyncCount", 1);
        getTarget = u::Method(app, "get_targetFrameRate", 0);
        setTarget = u::Method(app, "set_targetFrameRate", 1);
        getFrameCount = u::Method(tm, "get_frameCount", 0);
        return getVsync && setVsync && getTarget && setTarget;
    }

    void Apply()  // main thread
    {
        if (!saved) {
            u::InvokeValue(getVsync, nullptr, nullptr, &origVsync);
            u::InvokeValue(getTarget, nullptr, nullptr, &origTarget);
            saved = true;
        }
        int vs = 0, target = cfg::kFpsTarget;
        void* a1[] = { &vs };
        void* a2[] = { &target };
        u::Invoke(setVsync, nullptr, a1);
        u::Invoke(setTarget, nullptr, a2);
    }

    void Restore()  // main thread
    {
        if (!saved) return;
        void* a1[] = { &origVsync };
        void* a2[] = { &origTarget };
        u::Invoke(setVsync, nullptr, a1);
        u::Invoke(setTarget, nullptr, a2);
        saved = false;
    }

    void Toggle()  // main thread
    {
        enabled = !enabled;
        if (enabled) Apply(); else Restore();
        Log("[*] FPS unlock %s%s\n", enabled ? "ON" : "OFF",
               enabled ? (cfg::kFpsTarget < 0 ? " (uncapped)" : "") : "");
    }

    void Tick() { if (enabled) Apply(); }  // game may reset these on scene/settings changes

    // FPS counter
    int lastFrame = -1;
    ULONGLONG lastTick = 0;
    std::atomic<int> current{ 0 };
    void SampleFrameCount()  // main thread
    {
        int frame = 0;
        if (!u::InvokeValue(getFrameCount, nullptr, nullptr, &frame)) return;
        ULONGLONG now = GetTickCount64();
        if (lastFrame >= 0 && now > lastTick)
            current = static_cast<int>((frame - lastFrame) * 1000ULL / (now - lastTick));
        lastFrame = frame;
        lastTick = now;
    }
}

// ============================================================================
//  Hide UI - disables root uGUI canvases (re-scans so new popups hide too)
// ============================================================================
namespace ui {
    std::atomic<bool> enabled{ false };
    std::vector<u::Handle> hidden;
    Il2CppClass* canvasClass = nullptr;
    const MethodInfo *isRoot, *getEnabled, *setEnabled;

    bool Init()
    {
        canvasClass = il2cpp::FindClass("UnityEngine", "Canvas");
        Il2CppClass* behaviour = il2cpp::FindClass("UnityEngine", "Behaviour");
        isRoot     = u::Method(canvasClass, "get_isRootCanvas", 0);
        getEnabled = u::Method(behaviour, "get_enabled", 0);
        setEnabled = u::Method(behaviour, "set_enabled", 1);
        return canvasClass && getEnabled && setEnabled;
    }

    void HideAll()  // main thread
    {
        for (Il2CppObject* c : u::FindObjects(canvasClass)) {
            bool root = true, on = false;
            if (isRoot) u::InvokeValue(isRoot, c, nullptr, &root);
            if (!root || !u::InvokeValue(getEnabled, c, nullptr, &on) || !on) continue;
            bool off = false;
            void* args[] = { &off };
            bool ok = false;
            u::Invoke(setEnabled, c, args, &ok);
            if (ok) hidden.emplace_back(c);
        }
    }

    void ShowAll()  // main thread
    {
        bool on = true;
        void* args[] = { &on };
        for (auto& h : hidden)
            if (Il2CppObject* c = h.get()) u::Invoke(setEnabled, c, args);  // destroyed ones just fail
        hidden.clear();
    }

    void Toggle()
    {
        enabled = !enabled;
        if (enabled) HideAll(); else ShowAll();
        Log("[*] Hide UI %s\n", enabled ? "ON" : "OFF");
    }

    void Tick() { if (enabled) HideAll(); }
}

// ============================================================================
//  Post-processing - switches off blur/lens/screen VolumeComponents
// ============================================================================
namespace post {
    std::atomic<bool> enabled{ false };   // true = effects are OFF
    std::vector<u::Handle> disabled;
    Il2CppClass* volumeClass = nullptr;

    bool Init()
    {
        volumeClass = il2cpp::FindClass("UnityEngine.Rendering", "Volume");
        return volumeClass != nullptr;
    }

    bool IsTarget(const char* cls)
    {
        for (const char* n : cfg::kPostEffectsOff)
            if (strcmp(cls, n) == 0) return true;
        return false;
    }

    int DisableAll()  // main thread
    {
        int count = 0;
        for (Il2CppObject* vol : u::FindObjects(volumeClass)) {
            // Volume.profile (getter) would clone the asset - read the fields instead.
            void* profile = nullptr;
            if (auto** p = u::Field<void*>(vol, "m_InternalProfile"); p && *p) profile = *p;
            else if (auto** s = u::Field<void*>(vol, "sharedProfile"); s && *s) profile = *s;
            if (!profile) continue;

            auto** list = u::Field<void*>(profile, "components");
            if (!list || !*list) continue;
            for (Il2CppObject* comp : u::ListItems(*list)) {
                if (!comp || !IsTarget(u::ClassName(comp))) continue;
                bool* active = u::Field<bool>(comp, "active");
                if (!active || !*active) continue;
                *active = false;
                disabled.emplace_back(comp);
                ++count;
            }
        }
        return count;
    }

    void RestoreAll()  // main thread
    {
        for (auto& h : disabled)
            if (Il2CppObject* comp = h.get())
                if (bool* active = u::Field<bool>(comp, "active")) *active = true;
        disabled.clear();
    }

    void Toggle()
    {
        enabled = !enabled;
        if (enabled) {
            int n = DisableAll();
            Log("[*] Post-processing effects OFF (%d disabled)\n", n);
        } else {
            RestoreAll();
            Log("[*] Post-processing effects restored\n");
        }
    }

    void Tick() { if (enabled) DisableAll(); }   // new scenes bring new volumes
}

// ============================================================================
//  Render scale - URP asset renderScale
// ============================================================================
namespace rscale {
    constexpr int kCount = static_cast<int>(sizeof(cfg::kRenderScales) / sizeof(cfg::kRenderScales[0]));
    std::atomic<int> index{ -1 };   // -1 = game default
    bool  saved = false;
    float orig  = 1.0f;
    const MethodInfo *getPipeline, *getScale, *setScale;

    bool Init()
    {
        Il2CppClass* gs = il2cpp::FindClass("UnityEngine.Rendering", "GraphicsSettings");
        getPipeline = u::Method(gs, "get_currentRenderPipeline", 0);
        return getPipeline != nullptr;
    }

    Il2CppObject* Pipeline()
    {
        Il2CppObject* p = u::Invoke(getPipeline, nullptr, nullptr);
        if (p && !getScale) {
            getScale = u::Method(u::ClassOf(p), "get_renderScale", 0);
            setScale = u::Method(u::ClassOf(p), "set_renderScale", 1);
        }
        return (getScale && setScale) ? p : nullptr;
    }

    void Set(float v)  // main thread
    {
        Il2CppObject* p = Pipeline();
        if (!p) return;
        if (!saved) { u::InvokeValue(getScale, p, nullptr, &orig); saved = true; }
        void* args[] = { &v };
        u::Invoke(setScale, p, args);
    }

    void Restore()  // main thread
    {
        if (!saved) return;
        if (Il2CppObject* p = Pipeline()) { void* args[] = { &orig }; u::Invoke(setScale, p, args); }
        saved = false;
        index = -1;
    }

    void Select(int i)  // main thread; -1 = game default
    {
        index = (i >= kCount) ? -1 : i;
        if (index < 0) { Restore(); Log("[*] Render scale: game default\n"); return; }
        Set(cfg::kRenderScales[index]);
        if (!Pipeline()) Log("[!] Render scale: URP asset not found\n");
        else Log("[*] Render scale: %.2fx\n", cfg::kRenderScales[index]);
    }

    void Cycle() { Select(index + 1); }  // main thread

    void Tick() { if (index >= 0) Set(cfg::kRenderScales[index]); }   // upscaler may reset it
}

// ============================================================================
//  Cursor - frees the mouse while the menu is open
// ============================================================================
namespace cursor {
    bool saved = false;
    int  origLock = 0;
    bool origVisible = true;
    const MethodInfo *getLock, *setLock, *getVisible, *setVisible;

    bool Init()
    {
        Il2CppClass* c = il2cpp::FindClass("UnityEngine", "Cursor");
        getLock    = u::Method(c, "get_lockState", 0);
        setLock    = u::Method(c, "set_lockState", 1);
        getVisible = u::Method(c, "get_visible", 0);
        setVisible = u::Method(c, "set_visible", 1);
        return getLock && setLock && getVisible && setVisible;
    }

    void Unlock()  // main thread; called every tick while the menu is open
    {
        if (!getLock) return;
        if (!saved) {
            u::InvokeValue(getLock, nullptr, nullptr, &origLock);
            u::InvokeValue(getVisible, nullptr, nullptr, &origVisible);
            saved = true;
        }
        int none = 0;        // CursorLockMode.None
        bool visible = true;
        void* a1[] = { &none };
        void* a2[] = { &visible };
        u::Invoke(setLock, nullptr, a1);
        u::Invoke(setVisible, nullptr, a2);
    }

    void Restore()  // main thread
    {
        if (!saved) return;
        void* a1[] = { &origLock };
        void* a2[] = { &origVisible };
        u::Invoke(setLock, nullptr, a1);
        u::Invoke(setVisible, nullptr, a2);
        saved = false;
    }
}

// ============================================================================
//  Time of day - uses the game's own Vision.Park.ParkDynamicSkyUtility
// ============================================================================
namespace sky {
    constexpr int kCount  = static_cast<int>(sizeof(cfg::kSkyPresets) / sizeof(cfg::kSkyPresets[0]));
    constexpr int kCustom = 100;
    std::atomic<int>   index{ -1 };          // -1 = real time, 0..kCount-1 = preset, kCustom = customHour
    std::atomic<float> customHour{ 12.0f };
    double oneDay = 1.0;        // SkyTime units per 24h
    const MethodInfo *setTime, *resume;

    // Day/night flasher (driven from the worker loop)
    std::atomic<bool> flashing{ false };
    std::atomic<int>  flashMs{ 500 };
    constexpr int kFlashMinMs = 100;   // 10 flashes/sec max
    constexpr int kFlashMaxMs = 3000;
    bool flashPhaseDay = false;               // main thread

    bool Init()
    {
        Il2CppClass* util = il2cpp::FindClass("Vision.Park", "ParkDynamicSkyUtility");
        if (!util) return false;
        setTime = u::Method(util, "SetDynamicSkyTime", 1);
        resume  = u::Method(util, "ResumeDynamicSkyRealtime", 0);
        if (FieldInfo* f = il2cpp::FindField(util, "SkyTimeOneDay"))
            il2cpp_field_static_get_value(f, &oneDay);
        if (!(oneDay > 0.0)) oneDay = 1.0;
        return setTime && resume;
    }

    bool ApplyHour(double hour)  // main thread
    {
        double t = hour / 24.0 * oneDay;   // SkyTime is a struct wrapping one double
        void* args[] = { &t };
        bool ok = false;
        u::Invoke(setTime, nullptr, args, &ok);
        return ok;
    }

    double CurrentHour()
    {
        int i = index;
        return (i == kCustom) ? customHour.load() : cfg::kSkyPresets[i].hour;
    }

    bool Apply() { return index >= 0 ? ApplyHour(CurrentHour()) : true; }  // main thread

    // Puts the sky back to whatever mode is selected (used after flashing stops).
    void Reapply()  // main thread
    {
        if (index >= 0) Apply();
        else u::Invoke(resume, nullptr, nullptr);
    }

    void Restore()  // main thread
    {
        bool wasOverridden = index >= 0 || flashing;
        flashing = false;
        index = -1;
        if (wasOverridden) u::Invoke(resume, nullptr, nullptr);
    }

    void Select(int i)  // main thread; -1 = real time
    {
        if (i < 0 || (i >= kCount && i != kCustom)) {
            index = -1;
            if (!flashing) u::Invoke(resume, nullptr, nullptr);
            Log("[*] Time of day: real time\n");
            return;
        }
        index = i;
        if (flashing) return;   // flasher owns the sky right now
        bool ok = Apply();
        if (i == kCustom) Log("[*] Time of day: %.1fh%s\n", customHour.load(), ok ? "" : "  (failed - only works in areas with the dynamic sky)");
        else Log("[*] Time of day: %s%s\n", cfg::kSkyPresets[i].name, ok ? "" : "  (failed - only works in areas with the dynamic sky)");
    }

    void Cycle() { Select(index == kCustom ? -1 : index + 1); }  // main thread

    void FlashStep()  // main thread
    {
        if (!flashing) return;
        flashPhaseDay = !flashPhaseDay;
        ApplyHour(flashPhaseDay ? 12.0 : 0.0);
    }

    void SetFlashing(bool on)  // any thread
    {
        flashing = on;
        Log("[*] Day/night flasher %s\n", on ? "ON" : "OFF");
        if (!on) u::mt::Post(Reapply);
    }

    void Tick() { if (index >= 0 && !flashing) Apply(); }
}
