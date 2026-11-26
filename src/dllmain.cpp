// Unity IL2CPP client-side visual tweaks - inject with Extreme Injector (x64, standard LoadLibrary).
//
// Hotkeys:
//   INSERT      open / close the menu (ImGui overlay, D3D11)
//   F1          dump game classes to dump.txt (next to the DLL)
//   F2          custom FOV on/off          PAGE UP / PAGE DOWN  FOV +5 / -5
//   F3          FOV hook stats
//   F4          FPS unlock (vSync off, uncapped)
//   F5          hide UI (for screenshots)
//   F6          post-processing effects off (blur, DOF, bloom, grain, lens, screen FX)
//   F7          cycle render scale (0.5x ... 2.0x, then game default)
//   F8          cycle time of day (sunrise / noon / sunset / night, then real time)
//   F9          day/night flasher (WARNING: rapid flashing)
//   END         unload (restores everything)
//
// FPS is shown in this console's title bar.
#include <Windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include "il2cpp_api.h"
#include "unity.h"
#include "features.h"
#include "skybox.h"
#include "overlay.h"

static constexpr const char* kTitle = "HoloInternal - Hytic";

static HMODULE g_module = nullptr;
static FILE*   g_conOut = nullptr;

static std::string ModuleDir()
{
    char path[MAX_PATH]{};
    GetModuleFileNameA(g_module, path, MAX_PATH);
    std::string s = path;
    return s.substr(0, s.find_last_of("\\/") + 1);
}

// ImGui assert handler (see holo_imconfig.h): log the failure instead of aborting the game.
void HoloImAssert(const char* expr, const char* file, int line)
{
    static std::atomic<int> count{ 0 };
    if (++count > 20) return;   // don't flood the log if it fires every frame
    const char* base = strrchr(file, '\\');
    if (!base) base = strrchr(file, '/');
    Log("[!] ImGui assert failed: %s  (%s:%d)\n", expr, base ? base + 1 : file, line);
}

static void DumpClasses()
{
    if (!il2cpp_image_get_class_count || !il2cpp_image_get_class) {
        Log("[!] This Unity version doesn't export class enumeration - use Il2CppDumper instead.\n");
        return;
    }

    std::string outPath = ModuleDir() + "dump.txt";
    FILE* f = nullptr;
    if (fopen_s(&f, outPath.c_str(), "w") != 0 || !f) {
        Log("[!] Couldn't open %s\n", outPath.c_str());
        return;
    }

    // Engine / framework assemblies - skip these, the game's code is everything else.
    static const char* kSkipPrefixes[] = {
        "mscorlib", "netstandard", "System", "Mono.", "UnityEngine", "Unity.", "__Generated",
    };
    auto isEngineAssembly = [](const char* name) {
        for (const char* p : kSkipPrefixes)
            if (strncmp(name, p, strlen(p)) == 0) return true;
        return false;
    };

    size_t asmCount = 0, total = 0;
    const Il2CppAssembly** assemblies = il2cpp_domain_get_assemblies(il2cpp_domain_get(), &asmCount);

    fprintf(f, "// Loaded assemblies (%zu):\n", asmCount);
    for (size_t a = 0; a < asmCount; ++a) {
        const char* n = il2cpp_image_get_name(il2cpp_assembly_get_image(assemblies[a]));
        if (n) fprintf(f, "//   %s %s\n", isEngineAssembly(n) ? "   " : "[*]", n);
    }
    fprintf(f, "\n");

    for (size_t a = 0; a < asmCount; ++a) {
        const Il2CppImage* image = il2cpp_assembly_get_image(assemblies[a]);
        const char* imageName = il2cpp_image_get_name(image);
        if (!imageName || isEngineAssembly(imageName)) continue;

        fprintf(f, "// ===== %s =====\n\n", imageName);
        size_t classCount = il2cpp_image_get_class_count(image);
        for (size_t c = 0; c < classCount; ++c) {
            auto* klass = const_cast<Il2CppClass*>(il2cpp_image_get_class(image, c));
            if (!klass) continue;
            const char* ns = il2cpp_class_get_namespace(klass);
            Il2CppClass* parent = il2cpp_class_get_parent ? il2cpp_class_get_parent(klass) : nullptr;
            fprintf(f, "class %s%s%s%s%s\n{\n", (ns && *ns) ? ns : "", (ns && *ns) ? "." : "",
                    il2cpp_class_get_name(klass), parent ? " : " : "",
                    parent ? il2cpp_class_get_name(parent) : "");

            void* iter = nullptr;
            while (FieldInfo* field = il2cpp_class_get_fields(klass, &iter)) {
                bool isStatic = il2cpp_field_get_flags(field) & FIELD_ATTRIBUTE_STATIC;
                fprintf(f, "    %s%s %s; // 0x%zX\n", isStatic ? "static " : "",
                        u::TypeName(il2cpp_field_get_type(field)).c_str(),
                        il2cpp_field_get_name(field), il2cpp_field_get_offset(field));
            }

            iter = nullptr;
            while (const MethodInfo* m = il2cpp_class_get_methods(klass, &iter)) {
                uint32_t iflags = 0;
                bool isStatic = il2cpp_method_get_flags && (il2cpp_method_get_flags(m, &iflags) & METHOD_ATTRIBUTE_STATIC);
                void* fn = *reinterpret_cast<void* const*>(m);
                uintptr_t rva = fn ? reinterpret_cast<uintptr_t>(fn) - reinterpret_cast<uintptr_t>(il2cpp::g_gameAssembly) : 0;
                fprintf(f, "    %s%s %s(%u params); // RVA 0x%llX\n", isStatic ? "static " : "",
                        u::TypeName(il2cpp_method_get_return_type(m)).c_str(),
                        il2cpp_method_get_name(m), il2cpp_method_get_param_count(m),
                        static_cast<unsigned long long>(rva));
            }
            fprintf(f, "}\n\n");
            ++total;
        }
    }
    fclose(f);
    Log("[+] Dumped %zu classes to %s\n", total, outPath.c_str());
}

static bool Pressed(int vk) { return (GetAsyncKeyState(vk) & 1) != 0; }

// Feature availability (set once at startup, read by the menu).
static bool g_fovOk, g_fpsOk, g_uiOk, g_postOk, g_rsOk, g_skyOk, g_skyboxOk;

// Checkbox bound to an atomic feature flag; the change itself runs on Unity's main thread.
static void FeatureCheckbox(const char* label, std::atomic<bool>& flag, void (*toggle)(), bool available)
{
    ImGui::BeginDisabled(!available);
    bool v = flag;
    if (ImGui::Checkbox(label, &v))
        u::mt::Post([&flag, toggle, v] { if (flag != v) toggle(); });
    ImGui::EndDisabled();
}

// Runs on the render thread inside Present. Anything touching Unity is posted to the main thread.
static void DrawMenu()
{
    ImGui::SetNextWindowSize(ImVec2(400, 0), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_FirstUseEver);
    bool open = true;
    if (!ImGui::Begin(kTitle, &open, ImGuiWindowFlags_AlwaysAutoResize)) { ImGui::End(); return; }

    ImGui::TextDisabled("%d fps  |  INSERT to close", fps::current.load());

    ImGui::SeparatorText("Camera");
    ImGui::BeginDisabled(!g_fovOk);
    bool fovOn = fov::enabled;
    if (ImGui::Checkbox("Custom FOV", &fovOn) && fovOn != fov::enabled) fov::Toggle();
    float fv = fov::value;
    if (ImGui::SliderFloat("FOV", &fv, cfg::kFovMin, cfg::kFovMax, "%.0f")) {
        fov::value = fv;
        if (fov::enabled) u::mt::Post([fv] { fov::Apply(fv); });
    }
    ImGui::EndDisabled();

    ImGui::SeparatorText("Performance");
    FeatureCheckbox("FPS unlock (vSync off, uncapped)", fps::enabled, fps::Toggle, g_fpsOk);
    ImGui::BeginDisabled(!g_rsOk);
    {
        int cur = rscale::index;
        char preview[32];
        if (cur < 0) snprintf(preview, sizeof(preview), "Game default");
        else snprintf(preview, sizeof(preview), "%.2fx", cfg::kRenderScales[cur]);
        if (ImGui::BeginCombo("Render scale", preview)) {
            if (ImGui::Selectable("Game default", cur < 0)) u::mt::Post([] { rscale::Select(-1); });
            for (int i = 0; i < rscale::kCount; ++i) {
                char label[16];
                snprintf(label, sizeof(label), "%.2fx", cfg::kRenderScales[i]);
                if (ImGui::Selectable(label, cur == i)) u::mt::Post([i] { rscale::Select(i); });
            }
            ImGui::EndCombo();
        }
    }
    ImGui::EndDisabled();

    ImGui::SeparatorText("Visuals");
    FeatureCheckbox("Hide game UI", ui::enabled, ui::Toggle, g_uiOk);
    FeatureCheckbox("Disable blur / bloom / lens effects", post::enabled, post::Toggle, g_postOk);

    ImGui::SeparatorText("Sky");
    ImGui::BeginDisabled(!g_skyOk);
    {
        int cur = sky::index;
        if (ImGui::RadioButton("Real time", cur < 0)) u::mt::Post([] { sky::Select(-1); });
        for (int i = 0; i < sky::kCount; ++i) {
            ImGui::SameLine();
            if (ImGui::RadioButton(cfg::kSkyPresets[i].name, cur == i)) u::mt::Post([i] { sky::Select(i); });
        }
        if (ImGui::RadioButton("Custom", cur == sky::kCustom)) u::mt::Post([] { sky::Select(sky::kCustom); });
        ImGui::SameLine();
        float h = sky::customHour;
        if (ImGui::SliderFloat("Hour", &h, 0.0f, 24.0f, "%.1f")) {
            sky::customHour = h;
            u::mt::Post([] { sky::Select(sky::kCustom); });
        }

        bool flash = sky::flashing;
        if (ImGui::Checkbox("Day/night flasher", &flash)) sky::SetFlashing(flash);
        int ms = sky::flashMs;
        if (ImGui::SliderInt("Flash interval", &ms, sky::kFlashMinMs, sky::kFlashMaxMs, "%d ms")) sky::flashMs = ms;
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Warning: rapid flashing light.\nSkip this if you're sensitive to flashing.");
    }
    ImGui::EndDisabled();

    ImGui::SeparatorText("Custom skybox");
    ImGui::BeginDisabled(!g_skyboxOk);
    {
        static int selected = 0;   // render thread only
        std::vector<std::string> files;
        {
            std::lock_guard<std::mutex> g(skybox::stateLock);
            files = skybox::files;
        }
        if (selected >= static_cast<int>(files.size())) selected = 0;

        if (files.empty()) {
            ImGui::TextWrapped("No images found. Put 360-degree panoramas (2:1 PNG/JPG) in:");
            ImGui::TextDisabled("%s", skybox::folder.c_str());
        } else if (ImGui::BeginCombo("Image", files[selected].c_str())) {
            for (int i = 0; i < static_cast<int>(files.size()); ++i)
                if (ImGui::Selectable(files[i].c_str(), i == selected)) selected = i;
            ImGui::EndCombo();
        }

        ImGui::BeginDisabled(files.empty());
        if (ImGui::Button("Apply")) skybox::Request(files[selected]);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!skybox::active);
        if (ImGui::Button("Restore game sky")) u::mt::Post(skybox::Restore);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Refresh list")) skybox::Refresh();

        bool ovr = skybox::overrideDynamic;
        if (ImGui::Checkbox("Replace the dynamic (time-of-day) sky", &ovr)) {
            skybox::overrideDynamic = ovr;
            u::mt::Post(skybox::Tick);
        }
        float rot = skybox::rotation;
        if (ImGui::SliderFloat("Rotation", &rot, 0.0f, 360.0f, "%.0f deg")) { skybox::rotation = rot; u::mt::Post(skybox::ApplyParams); }
        float exp = skybox::exposure;
        if (ImGui::SliderFloat("Brightness", &exp, 0.1f, 3.0f, "%.2f")) { skybox::exposure = exp; u::mt::Post(skybox::ApplyParams); }

        ImGui::TextWrapped("%s", skybox::GetStatus().c_str());
        if (ImGui::SmallButton("Log sky info")) u::mt::Post(skybox::LogInfo);
    }
    ImGui::EndDisabled();

    ImGui::Separator();
    if (ImGui::Button("Unload")) overlay::unloadRequested = true;

    ImGui::End();
    if (!open) overlay::menuOpen = false;
}

static void PrintBanner(bool fovOk, bool fpsOk, bool uiOk, bool postOk, bool rsOk, bool skyOk)
{
    Log("\n");
    Log("  ==========================================\n");
    Log("            HoloInternal - Hytic\n");
    Log("     client-side visuals  |  camera  |  sky\n");
    Log("  ==========================================\n");
    Log("\n");
    Log("  Injected successfully. Have fun!\n");
    Log("\n");
    Log("  [INS]  open / close the menu\n");
    Log("\n");
    if (!(fovOk && fpsOk && uiOk && postOk && rsOk && skyOk))
        Log("  (some features couldn't load in this area - they're greyed out in the menu)\n\n");
}

static DWORD WINAPI MainThread(LPVOID)
{
    // Refuse to run twice in one game - two copies would hook the same functions.
    HANDLE instance = CreateMutexA(nullptr, FALSE, "Local\\holointernal_instance");
    if (instance && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxA(nullptr, "holointernal is already injected into this game.\n"
                             "Press END in its console to unload it first.", "holointernal", MB_OK | MB_ICONWARNING);
        CloseHandle(instance);
        FreeLibraryAndExitThread(g_module, 0);
    }

    AllocConsole();
    freopen_s(&g_conOut, "CONOUT$", "w", stdout);
    FILE* conErr = nullptr;
    freopen_s(&conErr, "CONOUT$", "w", stderr);
    SetConsoleTitleA(kTitle);
    std::string logPath = ModuleDir() + "holointernal.log";
    logging::Open(logPath.c_str());
    LogFile("[*] Logging to %s\n", logPath.c_str());

    LogFile("[*] Waiting for GameAssembly.dll...\n");
    while (!GetModuleHandleA("GameAssembly.dll")) Sleep(100);

    const char* missing = nullptr;
    if (!il2cpp::Init(&missing)) {
        Log("[!] Missing export: %s (game may obfuscate IL2CPP exports)\n", missing);
        Log("    Press END to unload.\n");
        while (!Pressed(VK_END)) Sleep(50);
    } else {
        Il2CppThread* thread = il2cpp_thread_attach(il2cpp_domain_get());
        bool mhOk   = MH_Initialize() == MH_OK;
        bool mtOk   = mhOk && u::mt::Init();
        bool fovOk  = mtOk && fov::Init();
        bool fpsOk  = mtOk && fps::Init();
        bool uiOk   = mtOk && ui::Init();
        bool postOk = mtOk && post::Init();
        bool rsOk   = mtOk && rscale::Init();
        bool skyOk  = mtOk && sky::Init();
        bool curOk  = mtOk && cursor::Init();
        bool skyboxOk = mtOk && skybox::Init(ModuleDir());
        g_fovOk = fovOk; g_fpsOk = fpsOk; g_uiOk = uiOk; g_postOk = postOk; g_rsOk = rsOk; g_skyOk = skyOk;
        g_skyboxOk = skyboxOk;
        overlay::drawMenu = DrawMenu;
        bool overlayOk = mtOk && overlay::Install();
        if (!mtOk) Log("[!] Main-thread hook failed - only F1 dump is available.\n");
        PrintBanner(fovOk, fpsOk, uiOk, postOk, rsOk, skyOk && skyboxOk);

        ULONGLONG statsAt = 0, nextTick = 0, nextSlowTick = 0, nextFps = 0, nextFlash = 0;
        bool menuWasOpen = false;
        while (!Pressed(VK_END) && !overlay::unloadRequested) {
            ULONGLONG now = GetTickCount64();

            if (overlayOk && Pressed(VK_INSERT)) overlay::menuOpen = !overlay::menuOpen;
            bool menuOpen = overlay::menuOpen;
            if (menuOpen != menuWasOpen) {
                LogFile("[*] Menu %s\n", menuOpen ? "opened" : "closed");
                if (curOk) u::mt::Post(menuOpen ? cursor::Unlock : cursor::Restore);
            }
            menuWasOpen = menuOpen;

            if (Pressed(VK_F1)) DumpClasses();
            if (skyboxOk) skybox::PollRequests();   // decodes requested images (worker thread)
            if (skyOk && Pressed(VK_F9)) sky::SetFlashing(!sky::flashing);
            if (sky::flashing && now >= nextFlash) {
                nextFlash = now + std::clamp(sky::flashMs.load(), sky::kFlashMinMs, sky::kFlashMaxMs);
                u::mt::Post(sky::FlashStep);
            }

            if (fovOk) {
                if (Pressed(VK_F2)) { fov::Toggle(); if (fov::enabled) statsAt = now + 1500; }
                if (Pressed(VK_PRIOR)) fov::Adjust(+cfg::kFovStep);
                if (Pressed(VK_NEXT))  fov::Adjust(-cfg::kFovStep);
                if (Pressed(VK_F3) || (statsAt && now >= statsAt)) { statsAt = 0; fov::PrintStats(); }
            }
            if (fpsOk  && Pressed(VK_F4)) u::mt::Post(fps::Toggle);
            if (uiOk   && Pressed(VK_F5)) u::mt::Post(ui::Toggle);
            if (postOk && Pressed(VK_F6)) u::mt::Post(post::Toggle);
            if (rsOk   && Pressed(VK_F7)) u::mt::Post(rscale::Cycle);
            if (skyOk  && Pressed(VK_F8)) u::mt::Post(sky::Cycle);

            // Re-apply periodically - the game resets some of these on scene / settings changes.
            if (mtOk && now >= nextTick) {
                nextTick = now + 1000;
                u::mt::Post([] { fps::Tick(); ui::Tick(); rscale::Tick(); });
                if (curOk && menuOpen) u::mt::Post(cursor::Unlock);   // game may re-lock the cursor
            }
            if (mtOk && now >= nextSlowTick) {
                nextSlowTick = now + 3000;
                u::mt::Post([] { post::Tick(); sky::Tick(); skybox::Tick(); });
            }
            if (fpsOk && now >= nextFps) {
                nextFps = now + 500;
                u::mt::Post(fps::SampleFrameCount);
                char title[64];
                snprintf(title, sizeof(title), "%s | %d fps", kTitle, fps::current.load());
                SetConsoleTitleA(title);
            }
            Sleep(10);
        }

        Log("[*] Restoring settings...\n");
        if (overlayOk) overlay::Uninstall();
        if (mtOk) {
            bool restored = u::mt::RunSync([] {
                fov::Restore(); fps::Restore(); ui::ShowAll(); post::RestoreAll(); rscale::Restore(); sky::Restore();
                cursor::Restore();
                if (skybox::active || !skybox::disabledDynSky.empty()) skybox::Restore();
            });
            if (!restored) Log("[!] Game didn't respond in time (paused/minimized?) - some settings may stay until restart.\n");
        }
        fov::Unhook();
        u::mt::Shutdown();
        Sleep(200);  // let any in-flight hook call return
        if (mhOk) MH_Uninitialize();
        Sleep(100);
        if (thread && il2cpp_thread_detach) il2cpp_thread_detach(thread);
    }

    Log("[*] Unloading...\n");
    Sleep(300);
    logging::Close();
    if (instance) CloseHandle(instance);
    if (g_conOut) fclose(g_conOut);
    if (conErr) fclose(conErr);
    FreeConsole();
    FreeLibraryAndExitThread(g_module, 0);
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = hModule;
        DisableThreadLibraryCalls(hModule);
        if (HANDLE h = CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr)) CloseHandle(h);
    }
    return TRUE;
}
