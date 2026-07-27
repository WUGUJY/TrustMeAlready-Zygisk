/*
 * trustme-zygisk: Zygisk API Minimal Header
 * Based on Magisk's zygisk.hpp (https://github.com/topjohnwu/Magisk)
 * 
 * This provides the minimal Zygisk API definitions needed for our module.
 * Compatible with Zygisk API v4 (Magisk 26+ / KernelSU + ZygiskNext).
 */

#pragma once

#include <jni.h>
#include <cstdint>

// Zygisk process flags
enum ZygiskProcessFlags : uint32_t {
    PROCESS_GRANTED_ROOT     = 1 << 0,
    PROCESS_ON_ZYGOTE        = 1 << 1,
    PROCESS_IS_SYSTEM_SERVER = 1 << 2,
};

// Zygisk API functions table (vtable)
// Layout must match Magisk's internal ABI
struct ZygiskModuleVTable {
    // ---- API v1 ----
    void* reserved_1;
    
    // ---- API v2 ----
    int   (*getApiVersion)(void* self);
    
    // ---- API v3 ----
    void  (*hookJniNativeMethods)(void* self, JNIEnv* env, const char* className, 
                                   JNINativeMethod* methods, int numMethods);
    
    // ---- API v4 ----
    void  (*pltHookRegister)(void* self, const char* soname, const char* name, void* hook);
    void  (*pltHookCommit)(void* self);
    void  (*pltHookExclude)(void* self, const char* soname, const char* name);
    void  (*pltHookRegisterDev)(void* self, const char* soname, const char* name, void* hook);
    void  (*pltHookExcludeDev)(void* self, const char* soname, const char* name);
    void* (*getModuleDir)(void* self);
    int   (*connectCompanion)(void* self);
    int   (*getCompanionFd)(void* self);
    int   (*getProcessFlags)(void* self);
};

struct ZygiskModule {
    int apiVersion;
    ZygiskModuleVTable* vtable;
    
    // ---- Callbacks (set by module) ----
    // Called for app process specialization (non-isolated)
    void (*onNativeForkAndSpecialize_v3)(JNIEnv* env, jclass clazz, jint uid,
        jintArray gids, jintArray fdsToClose, jobjectArray fdsToIgnore,
        jboolean isChildZygote, jstring niceName, jstring appDataDir,
        jstring instructionSet, jstring packageName);
    
    // Called for isolated/child zygote processes (webview, etc.)
    void (*onSpecializeAppProcess_v3)(JNIEnv* env, jclass clazz, jint uid,
        jintArray gids, jintArray fdsToClose, jobjectArray fdsToIgnore,
        jboolean isChildZygote, jstring niceName, jstring appDataDir,
        jstring instructionSet, jstring packageName);
};

// Helper: get package name from nice name string
// niceName format: "com.example.app" or "com.example.app:service"
static inline const char* getPackageName(JNIEnv* env, jstring niceName) {
    if (!niceName) return nullptr;
    const char* name = env->GetStringUTFChars(niceName, nullptr);
    if (!name) return nullptr;
    
    // Store in thread-local for lifetime management
    static thread_local std::string cachedName;
    cachedName = name;
    env->ReleaseStringUTFChars(niceName, name);
    
    // Strip :service suffix if present
    auto pos = cachedName.find(':');
    if (pos != std::string::npos) cachedName = cachedName.substr(0, pos);
    
    return cachedName.c_str();
}

// Helper: check if a package is "special" (system_server, android, etc.)
static inline bool isSpecialProcess(const char* name) {
    if (!name) return true;
    return (
        strcmp(name, "android") == 0 ||
        strcmp(name, "system") == 0 ||
        strcmp(name, "system_server") == 0 ||
        strncmp(name, "com.android.", 12) == 0 ||
        strncmp(name, "android.", 8) == 0
    );
}
