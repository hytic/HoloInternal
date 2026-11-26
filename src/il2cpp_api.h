#pragma once
#include <Windows.h>
#include <cstdint>
#include <cstddef>

// Opaque IL2CPP types - we only ever pass pointers around.
struct Il2CppDomain;
struct Il2CppThread;
struct Il2CppAssembly;
struct Il2CppImage;
struct Il2CppClass;
struct Il2CppType;
struct Il2CppObject;
struct Il2CppException;
struct FieldInfo;
struct MethodInfo;

// GC handles are pointer-sized since Unity 2021.2 / IL2CPP 29 (they were uint32_t before).
// This game is Unity 6, so a 32-bit type here truncates the handle and crashes.
using Il2CppGCHandle = uintptr_t;

// Field attribute flag (ECMA-335)
constexpr uint32_t FIELD_ATTRIBUTE_STATIC = 0x0010;
constexpr uint32_t METHOD_ATTRIBUTE_STATIC = 0x0010;

// X(return type, name, args)
#define IL2CPP_API_LIST(X)                                                                         \
    X(Il2CppDomain*,          il2cpp_domain_get,                ())                                \
    X(Il2CppThread*,          il2cpp_thread_attach,             (Il2CppDomain*))                   \
    X(void,                   il2cpp_thread_detach,             (Il2CppThread*))                   \
    X(const Il2CppAssembly**, il2cpp_domain_get_assemblies,     (const Il2CppDomain*, size_t*))    \
    X(const Il2CppImage*,     il2cpp_assembly_get_image,        (const Il2CppAssembly*))           \
    X(const char*,            il2cpp_image_get_name,            (const Il2CppImage*))              \
    X(size_t,                 il2cpp_image_get_class_count,     (const Il2CppImage*))              \
    X(const Il2CppClass*,     il2cpp_image_get_class,           (const Il2CppImage*, size_t))      \
    X(Il2CppClass*,           il2cpp_class_from_name,           (const Il2CppImage*, const char*, const char*)) \
    X(const char*,            il2cpp_class_get_name,            (Il2CppClass*))                    \
    X(const char*,            il2cpp_class_get_namespace,       (Il2CppClass*))                    \
    X(Il2CppClass*,           il2cpp_class_get_parent,          (Il2CppClass*))                    \
    X(FieldInfo*,             il2cpp_class_get_fields,          (Il2CppClass*, void**))            \
    X(FieldInfo*,             il2cpp_class_get_field_from_name, (Il2CppClass*, const char*))       \
    X(const MethodInfo*,      il2cpp_class_get_methods,         (Il2CppClass*, void**))            \
    X(const char*,            il2cpp_field_get_name,            (FieldInfo*))                      \
    X(size_t,                 il2cpp_field_get_offset,          (FieldInfo*))                      \
    X(int,                    il2cpp_field_get_flags,           (FieldInfo*))                      \
    X(const Il2CppType*,      il2cpp_field_get_type,            (FieldInfo*))                      \
    X(void,                   il2cpp_field_static_get_value,    (FieldInfo*, void*))               \
    X(void,                   il2cpp_field_static_set_value,    (FieldInfo*, void*))               \
    X(char*,                  il2cpp_type_get_name,             (const Il2CppType*))               \
    X(const char*,            il2cpp_method_get_name,           (const MethodInfo*))               \
    X(uint32_t,               il2cpp_method_get_param_count,    (const MethodInfo*))               \
    X(const Il2CppType*,      il2cpp_method_get_return_type,    (const MethodInfo*))               \
    X(uint32_t,               il2cpp_method_get_flags,          (const MethodInfo*, uint32_t*))    \
    X(const MethodInfo*,      il2cpp_class_get_method_from_name,(Il2CppClass*, const char*, int))  \
    X(Il2CppObject*,          il2cpp_runtime_invoke,            (const MethodInfo*, void*, void**, Il2CppException**)) \
    X(void*,                  il2cpp_resolve_icall,             (const char*))                     \
    X(const Il2CppType*,      il2cpp_method_get_param,          (const MethodInfo*, uint32_t))     \
    X(const Il2CppType*,      il2cpp_class_get_type,            (Il2CppClass*))                    \
    X(Il2CppObject*,          il2cpp_type_get_object,           (const Il2CppType*))               \
    X(Il2CppClass*,           il2cpp_object_get_class,          (Il2CppObject*))                   \
    X(void*,                  il2cpp_object_unbox,              (Il2CppObject*))                   \
    X(uint32_t,               il2cpp_array_length,              (void*))                           \
    X(Il2CppObject*,          il2cpp_object_new,                (Il2CppClass*))                    \
    X(Il2CppObject*,          il2cpp_string_new,                (const char*))                     \
    X(int32_t,                il2cpp_string_length,             (Il2CppObject*))                   \
    X(const wchar_t*,         il2cpp_string_chars,              (Il2CppObject*))                   \
    X(Il2CppGCHandle,         il2cpp_gchandle_new,              (Il2CppObject*, bool))             \
    X(Il2CppObject*,          il2cpp_gchandle_get_target,       (Il2CppGCHandle))                  \
    X(void,                   il2cpp_gchandle_free,             (Il2CppGCHandle))                  \
    X(void,                   il2cpp_free,                      (void*))

#define IL2CPP_DECLARE(ret, name, args) using name##_t = ret (*) args; inline name##_t name = nullptr;
IL2CPP_API_LIST(IL2CPP_DECLARE)
#undef IL2CPP_DECLARE

namespace il2cpp {

inline HMODULE g_gameAssembly = nullptr;

// Resolves every export. Returns false if a required one is missing.
// il2cpp_image_get_class_count / il2cpp_image_get_class are optional (missing on very old Unity).
inline bool Init(const char** missing)
{
    g_gameAssembly = GetModuleHandleA("GameAssembly.dll");
    if (!g_gameAssembly) { *missing = "GameAssembly.dll"; return false; }

#define IL2CPP_RESOLVE(ret, name, args) name = reinterpret_cast<name##_t>(GetProcAddress(g_gameAssembly, #name));
    IL2CPP_API_LIST(IL2CPP_RESOLVE)
#undef IL2CPP_RESOLVE

#define IL2CPP_REQUIRE(fn) if (!fn) { *missing = #fn; return false; }
    IL2CPP_REQUIRE(il2cpp_domain_get)
    IL2CPP_REQUIRE(il2cpp_thread_attach)
    IL2CPP_REQUIRE(il2cpp_domain_get_assemblies)
    IL2CPP_REQUIRE(il2cpp_assembly_get_image)
    IL2CPP_REQUIRE(il2cpp_class_from_name)
    IL2CPP_REQUIRE(il2cpp_class_get_field_from_name)
    IL2CPP_REQUIRE(il2cpp_field_get_offset)
    IL2CPP_REQUIRE(il2cpp_field_get_flags)
    IL2CPP_REQUIRE(il2cpp_field_static_get_value)
    IL2CPP_REQUIRE(il2cpp_class_get_method_from_name)
    IL2CPP_REQUIRE(il2cpp_runtime_invoke)
    IL2CPP_REQUIRE(il2cpp_class_get_methods)
    IL2CPP_REQUIRE(il2cpp_method_get_name)
    IL2CPP_REQUIRE(il2cpp_method_get_param_count)
    IL2CPP_REQUIRE(il2cpp_class_get_type)
    IL2CPP_REQUIRE(il2cpp_type_get_object)
    IL2CPP_REQUIRE(il2cpp_object_get_class)
    IL2CPP_REQUIRE(il2cpp_object_unbox)
    IL2CPP_REQUIRE(il2cpp_array_length)
    IL2CPP_REQUIRE(il2cpp_gchandle_new)
    IL2CPP_REQUIRE(il2cpp_gchandle_get_target)
    IL2CPP_REQUIRE(il2cpp_gchandle_free)
#undef IL2CPP_REQUIRE
    return true;
}

// Search every loaded assembly for Namespace.ClassName ("" namespace for global classes).
inline Il2CppClass* FindClass(const char* ns, const char* name)
{
    size_t count = 0;
    const Il2CppAssembly** assemblies = il2cpp_domain_get_assemblies(il2cpp_domain_get(), &count);
    for (size_t i = 0; i < count; ++i) {
        const Il2CppImage* image = il2cpp_assembly_get_image(assemblies[i]);
        if (Il2CppClass* klass = il2cpp_class_from_name(image, ns, name))
            return klass;
    }
    return nullptr;
}

// Looks up a field on the class or any of its base classes.
inline FieldInfo* FindField(Il2CppClass* klass, const char* name)
{
    for (; klass; klass = il2cpp_class_get_parent ? il2cpp_class_get_parent(klass) : nullptr) {
        if (FieldInfo* f = il2cpp_class_get_field_from_name(klass, name))
            return f;
        if (!il2cpp_class_get_parent) break;
    }
    return nullptr;
}

// Reads a static reference field, e.g. a singleton "Instance".
inline void* GetStaticObject(Il2CppClass* klass, const char* fieldName)
{
    FieldInfo* f = FindField(klass, fieldName);
    if (!f || !(il2cpp_field_get_flags(f) & FIELD_ATTRIBUTE_STATIC)) return nullptr;
    void* value = nullptr;
    il2cpp_field_static_get_value(f, &value);
    return value;
}

// Pointer to an instance field inside an object. Returns nullptr if not found.
template <typename T>
inline T* FieldPtr(void* obj, Il2CppClass* klass, const char* fieldName)
{
    if (!obj) return nullptr;
    FieldInfo* f = FindField(klass, fieldName);
    if (!f || (il2cpp_field_get_flags(f) & FIELD_ATTRIBUTE_STATIC)) return nullptr;
    return reinterpret_cast<T*>(reinterpret_cast<uint8_t*>(obj) + il2cpp_field_get_offset(f));
}

} // namespace il2cpp
