#pragma once
// Helpers for calling Unity/game code through the IL2CPP API, plus a dispatcher that
// runs our code on Unity's main thread (most Unity APIs refuse to run anywhere else).
#include <Windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "il2cpp_api.h"
#include "log.h"
#include "MinHook.h"

namespace u {

// ---------------------------------------------------------------------------
//  Reflection / invocation
// ---------------------------------------------------------------------------

inline std::string TypeName(const Il2CppType* type)
{
    if (!type || !il2cpp_type_get_name) return "?";
    char* n = il2cpp_type_get_name(type);
    std::string out = n ? n : "?";
    if (n && il2cpp_free) il2cpp_free(n);
    return out;
}

// Finds a method by name + arg count, optionally requiring the first parameter's type name
// (needed to tell overloads apart, e.g. FindObjectsByType(Type, ...) vs FindObjectsByType<T>(...)).
// Walks base classes too.
inline const MethodInfo* Method(Il2CppClass* klass, const char* name, int argc, const char* firstParam = nullptr)
{
    for (; klass; klass = il2cpp_class_get_parent ? il2cpp_class_get_parent(klass) : nullptr) {
        void* iter = nullptr;
        while (const MethodInfo* m = il2cpp_class_get_methods(klass, &iter)) {
            if (strcmp(il2cpp_method_get_name(m), name) != 0) continue;
            if (static_cast<int>(il2cpp_method_get_param_count(m)) != argc) continue;
            if (firstParam && (!il2cpp_method_get_param || TypeName(il2cpp_method_get_param(m, 0)) != firstParam)) continue;
            return m;
        }
        if (!il2cpp_class_get_parent) break;
    }
    return nullptr;
}

// Finds a method by name and exact parameter type names, e.g.
//   MethodSig(tex2d, ".ctor", { "System.Int32", "System.Int32", "UnityEngine.TextureFormat", "System.Boolean" })
inline const MethodInfo* MethodSig(Il2CppClass* klass, const char* name, std::initializer_list<const char*> params)
{
    for (; klass; klass = il2cpp_class_get_parent ? il2cpp_class_get_parent(klass) : nullptr) {
        void* iter = nullptr;
        while (const MethodInfo* m = il2cpp_class_get_methods(klass, &iter)) {
            if (strcmp(il2cpp_method_get_name(m), name) != 0) continue;
            if (il2cpp_method_get_param_count(m) != params.size() || !il2cpp_method_get_param) continue;
            uint32_t i = 0;
            bool match = true;
            for (const char* p : params)
                if (TypeName(il2cpp_method_get_param(m, i++)) != p) { match = false; break; }
            if (match) return m;
        }
        if (!il2cpp_class_get_parent) break;
    }
    return nullptr;
}

// Managed string <-> UTF-8
inline Il2CppObject* Str(const char* s) { return il2cpp_string_new ? il2cpp_string_new(s) : nullptr; }

inline std::string ToUtf8(Il2CppObject* s)
{
    if (!s || !il2cpp_string_chars || !il2cpp_string_length) return {};
    int len = il2cpp_string_length(s);
    const wchar_t* w = il2cpp_string_chars(s);
    if (len <= 0 || !w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, len, nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, len, out.data(), n, nullptr, nullptr);
    return out;
}

// Calls a managed method. Managed exceptions are caught by IL2CPP and reported as failure.
// Args: reference types are passed as the object pointer, value types as a pointer to the value.
inline Il2CppObject* Invoke(const MethodInfo* m, void* obj, void** args, bool* ok = nullptr)
{
    if (ok) *ok = false;
    if (!m) return nullptr;
    Il2CppException* exc = nullptr;
    Il2CppObject* r = il2cpp_runtime_invoke(m, obj, args, &exc);
    if (exc) return nullptr;
    if (ok) *ok = true;
    return r;
}

// Calls a method returning a value type and unboxes it.
template <typename T>
inline bool InvokeValue(const MethodInfo* m, void* obj, void** args, T* out)
{
    bool ok = false;
    Il2CppObject* boxed = Invoke(m, obj, args, &ok);
    if (!ok || !boxed) return false;
    *out = *static_cast<T*>(il2cpp_object_unbox(boxed));
    return true;
}

inline Il2CppClass* ClassOf(void* obj) { return obj ? il2cpp_object_get_class(static_cast<Il2CppObject*>(obj)) : nullptr; }
inline const char*  ClassName(void* obj) { Il2CppClass* k = ClassOf(obj); return k ? il2cpp_class_get_name(k) : ""; }

template <typename T>
inline T* Field(void* obj, const char* name)
{
    return il2cpp::FieldPtr<T>(obj, ClassOf(obj), name);
}

// System.Type object for a class (what typeof(X) gives you in C#).
inline Il2CppObject* TypeOf(Il2CppClass* klass)
{
    return klass ? il2cpp_type_get_object(il2cpp_class_get_type(klass)) : nullptr;
}

// Elements of a managed reference-type array (T[]). Data starts after the 0x20-byte header on x64.
inline std::vector<Il2CppObject*> ArrayItems(void* arr)
{
    std::vector<Il2CppObject*> out;
    if (!arr) return out;
    uint32_t n = il2cpp_array_length(arr);
    auto** data = reinterpret_cast<Il2CppObject**>(static_cast<uint8_t*>(arr) + 0x20);
    out.assign(data, data + n);
    return out;
}

// Elements of a System.Collections.Generic.List<T> of reference types.
inline std::vector<Il2CppObject*> ListItems(void* list)
{
    std::vector<Il2CppObject*> out;
    auto** items = Field<void*>(list, "_items");
    auto*  size  = Field<int32_t>(list, "_size");
    if (!items || !*items || !size) return out;
    auto all = ArrayItems(*items);
    if (*size >= 0 && static_cast<size_t>(*size) < all.size()) all.resize(*size);
    return all;
}

// All active, loaded objects of a Unity component type (includes subclasses). Main thread only.
inline std::vector<Il2CppObject*> FindObjects(Il2CppClass* klass)
{
    static Il2CppClass* uobj = il2cpp::FindClass("UnityEngine", "Object");
    static const MethodInfo* byType  = Method(uobj, "FindObjectsByType", 2, "System.Type");  // Unity 2021.3+
    static const MethodInfo* ofType1 = Method(uobj, "FindObjectsOfType", 1, "System.Type");
    static const MethodInfo* ofType2 = Method(uobj, "FindObjectsOfType", 2, "System.Type");

    Il2CppObject* type = TypeOf(klass);
    if (!type) return {};
    Il2CppObject* arr = nullptr;
    bool ok = false;
    if (byType) {
        int32_t sortNone = 0;
        void* args[] = { type, &sortNone };
        arr = Invoke(byType, nullptr, args, &ok);
    }
    if (!ok && ofType1) {
        void* args[] = { type };
        arr = Invoke(ofType1, nullptr, args, &ok);
    }
    if (!ok && ofType2) {
        bool includeInactive = false;
        void* args[] = { type, &includeInactive };
        arr = Invoke(ofType2, nullptr, args, &ok);
    }
    return ok ? ArrayItems(arr) : std::vector<Il2CppObject*>{};
}

// Keeps a managed object alive and lets us find it again later.
struct Handle {
    Il2CppGCHandle h = 0;
    explicit Handle(Il2CppObject* o) : h(il2cpp_gchandle_new(o, false)) {}
    Handle(Handle&& o) noexcept : h(o.h) { o.h = 0; }
    Handle& operator=(Handle&& o) noexcept { std::swap(h, o.h); return *this; }
    Handle(const Handle&) = delete;
    ~Handle() { if (h) il2cpp_gchandle_free(h); }
    Il2CppObject* get() const { return h ? il2cpp_gchandle_get_target(h) : nullptr; }
};

// ---------------------------------------------------------------------------
//  Main-thread dispatcher
//  Hooks the native Time.deltaTime getter, which game scripts read every frame
//  on the main thread, and drains our task queue from inside it.
// ---------------------------------------------------------------------------
namespace mt {

inline std::mutex                          queueLock;
inline std::vector<std::function<void()>>  queue;
inline std::atomic<bool>                   pending{ false };
inline std::atomic<DWORD>                  mainTid{ 0 };
inline std::atomic<bool>                   alive{ false };
inline thread_local bool                   draining = false;

using Getter_t = float (*)(void*);
inline Getter_t orig = nullptr;
inline void*    target = nullptr;

inline void Drain()
{
    std::vector<std::function<void()>> work;
    {
        std::lock_guard<std::mutex> g(queueLock);
        work.swap(queue);
        pending = false;
    }
    draining = true;
    for (auto& fn : work) fn();
    draining = false;
}

inline float Hook(void* passthrough)
{
    if (pending && !draining && alive) {
        DWORD tid = GetCurrentThreadId();
        DWORD expected = 0;
        // If we couldn't identify the main thread from the window, adopt the first caller.
        mainTid.compare_exchange_strong(expected, tid);
        if (mainTid == tid) Drain();
    }
    return orig(passthrough);
}

inline BOOL CALLBACK FindUnityWindow(HWND hwnd, LPARAM)
{
    DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    char cls[64]{};
    if (pid == GetCurrentProcessId() && GetClassNameA(hwnd, cls, sizeof(cls)) && strcmp(cls, "UnityWndClass") == 0) {
        mainTid = tid;
        return FALSE;
    }
    return TRUE;
}

inline bool Init()
{
    EnumWindows(FindUnityWindow, 0);

    const char* names[] = {
        "UnityEngine.Time::get_deltaTime()",
        "UnityEngine.Time::get_unscaledDeltaTime()",
    };
    for (const char* n : names)
        if ((target = il2cpp_resolve_icall ? il2cpp_resolve_icall(n) : nullptr)) break;

    if (!target) {  // fallback: managed wrapper
        if (const MethodInfo* m = Method(il2cpp::FindClass("UnityEngine", "Time"), "get_deltaTime", 0))
            target = *reinterpret_cast<void* const*>(m);
    }
    if (!target) { Log("[!] Couldn't find Time.deltaTime to hook\n"); return false; }

    if (MH_CreateHook(target, reinterpret_cast<void*>(&Hook), reinterpret_cast<void**>(&orig)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        Log("[!] Failed to hook Time.deltaTime\n");
        target = nullptr;
        return false;
    }
    alive = true;
    return true;
}

// Queue work for the next frame (fire and forget).
inline void Post(std::function<void()> fn)
{
    if (!alive) return;
    std::lock_guard<std::mutex> g(queueLock);
    queue.push_back(std::move(fn));
    pending = true;
}

// Queue work and wait for it to finish (or time out, e.g. if the game is paused/minimized).
inline bool RunSync(std::function<void()> fn, DWORD timeoutMs = 2000)
{
    if (!alive) return false;
    auto done = std::make_shared<std::atomic<bool>>(false);
    Post([fn = std::move(fn), done] { fn(); *done = true; });
    ULONGLONG until = GetTickCount64() + timeoutMs;
    while (!*done && GetTickCount64() < until) Sleep(5);
    return *done;
}

inline void Shutdown()
{
    alive = false;
    if (target) { MH_DisableHook(target); MH_RemoveHook(target); target = nullptr; }
    std::lock_guard<std::mutex> g(queueLock);
    queue.clear();
    pending = false;
}

} // namespace mt
} // namespace u
