/*
 * trustme-zygisk: SSL Pinning Bypass Zygisk Module  
 * 无需 LSPosed！纯 Zygisk 注入 + Dobby 内联 Hook
 * 
 * 核心原理：
 *   1. Zygisk 在 App 进程 fork 时注入 libtrustme.so
 *   2. 使用 Dobby 对 TrustManagerImpl.checkTrustedRecursive 的编译入口做内联 Hook
 *   3. Hook 后直接返回空 ArrayList → 所有证书都被信任 → SSL Pinning 失效
 *
 * 适用范围：Android 9-14 (API 28-34), arm64-v8a
 */

#include <jni.h>
#include <android/log.h>
#include <dlfcn.h>
#include <string>
#include <vector>
#include <fstream>
#include <mutex>
#include <unistd.h>
#include <sys/system_properties.h>
#include <cstring>
#include <cstdlib>

#include "zygisk.hpp"
#include "dobby.h"

#define TAG     "TrustMeZygisk"
#define LOGI(...)  __android_log_print(ANDROID_LOG_INFO,  TAG, __VA_ARGS__)
#define LOGW(...)  __android_log_print(ANDROID_LOG_WARN,  TAG, __VA_ARGS__)
#define LOGE(...)  __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define LOGD(...)  __android_log_print(ANDROID_LOG_DEBUG, TAG, __VA_ARGS__)

// ============================================================
// 配置
// ============================================================
static const char* CONFIG_PATH = "/data/local/tmp/trustme_zygisk.conf";

// ============================================================
// 全局状态
// ============================================================
static JavaVM* g_jvm = nullptr;
static jobject g_emptyArrayList = nullptr;  // 缓存的空 ArrayList 全局引用
static std::mutex g_hookMutex;
static bool g_hookInstalled = false;
static void* g_originalCodeEntry = nullptr;

// 配置状态
static std::vector<std::string> targetPackages;
static bool hookAll = true;  // 默认对所有 App 生效

// ============================================================
// 配置读取
// ============================================================
static void loadConfig() {
    std::ifstream file(CONFIG_PATH);
    if (!file) {
        LOGI("No config at %s → hooking ALL apps", CONFIG_PATH);
        hookAll = true;
        return;
    }

    hookAll = false;
    targetPackages.clear();
    std::string line;
    
    while (std::getline(file, line)) {
        // trim
        size_t s = line.find_first_not_of(" \t\r\n");
        if (s == std::string::npos) continue;
        line = line.substr(s);
        if (line.empty() || line[0] == '#') continue;

        if (line == "*" || line == "ALL") {
            hookAll = true;
            targetPackages.clear();
            break;
        }
        targetPackages.push_back(line);
    }
    
    LOGI("Config: hookAll=%d, targets=%zu", hookAll, targetPackages.size());
}

static bool shouldHook(const char* pkg) {
    if (!pkg) return false;
    if (isSpecialProcess(pkg)) return false;  // 跳过系统进程
    if (hookAll) return true;
    for (auto& t : targetPackages) {
        if (t == pkg) return true;
    }
    return false;
}

// ============================================================
// ArtMethod EntryPoint 探测
// ============================================================

static size_t g_entryPointOffset = 0;

static bool looksLikeCode(void* ptr) {
    if (!ptr) return false;
    auto addr = reinterpret_cast<uintptr_t>(ptr);
    // 合法代码地址：> 4KB，4字节对齐（ARM）或16字节对齐（ARM64）
    return (addr > 0x1000) && ((addr & 0x3) == 0);
}

static void detectEntryPointOffset(JNIEnv* env) {
    if (g_entryPointOffset) return;

    // 使用 Object.toString() 进行探测——所有版本都有编译版本
    jclass obj = env->FindClass("java/lang/Object");
    auto toString = env->GetMethodID(obj, "toString", "()Ljava/lang/String;");
    if (!toString) { g_entryPointOffset = 24; return; }

    // 候选偏移量（按常见度排序）
    const size_t candidates[] = {24, 16, 32, 0, 8, 40, 48, 56};
    for (auto off : candidates) {
        auto slot = reinterpret_cast<void**>(
            reinterpret_cast<uint8_t*>(toString) + off);
        if (looksLikeCode(*slot)) {
            g_entryPointOffset = off;
            LOGI("ArtMethod entryPoint offset = %zu (detected)", off);
            return;
        }
    }
    // fallback
    g_entryPointOffset = sizeof(void*) == 8 ? 24 : 16;
    LOGW("Using fallback entryPoint offset = %zu", g_entryPointOffset);
}

static void* entryPointOf(jmethodID m) {
    if (!g_entryPointOffset || !m) return nullptr;
    return *reinterpret_cast<void**>(
        reinterpret_cast<uint8_t*>(m) + g_entryPointOffset);
}

// ============================================================
// 替代函数：checkTrustedRecursive → 返回空列表
// ============================================================
// 
// ARM64 调用约定：x0=this, x1-x7=参数, 返回值在 x0
// 我们的函数签名要保持一致（返回 void* 即 x0）
//
// 注意：这个函数会在任意线程被调用（Binder 线程池），
// 不能在此做重型 JNI 操作。直接返回预先缓存好的全局引用。

__attribute__((visibility("default")))
extern "C" void* trustme_replacement(void* /*this*/, ...) {
    // 直接返回缓存的空 ArrayList — 无需 JNI 调用
    return reinterpret_cast<void*>(g_emptyArrayList);
}

// ============================================================
// Hook 安装
// ============================================================

static bool installHook(JNIEnv* env) {
    std::lock_guard<std::mutex> lock(g_hookMutex);
    
    if (g_hookInstalled) return true;

    // === 第 1 步：探测 ArtMethod 偏移 ===
    detectEntryPointOffset(env);
    if (!g_entryPointOffset) {
        LOGE("Cannot detect ArtMethod layout");
        return false;
    }

    // === 第 2 步：获取 checkTrustedRecursive 的 ArtMethod 指针 ===
    jclass clsTrustMgr = env->FindClass("com/android/org/conscrypt/TrustManagerImpl");
    if (!clsTrustMgr) {
        env->ExceptionClear();
        LOGE("TrustManagerImpl not found (ROM may have renamed it)");
        return false;
    }

    // 通过反射遍历方法，找到 checkTrustedRecursive
    jclass clsMethod = env->FindClass("java/lang/reflect/Method");
    auto mGetName = env->GetMethodID(clsMethod, "getName", "()Ljava/lang/String;");
    auto mGetDeclared = env->GetMethodID(
        env->GetObjectClass(clsTrustMgr), "getDeclaredMethods", "()[Ljava/lang/reflect/Method;");

    auto arr = reinterpret_cast<jobjectArray>(
        env->CallObjectMethod(clsTrustMgr, mGetDeclared));
    if (!arr) { LOGE("getDeclaredMethods returned null"); return false; }

    jmethodID targetMethodId = nullptr;
    jsize n = env->GetArrayLength(arr);

    for (jsize i = 0; i < n; i++) {
        auto m = env->GetObjectArrayElement(arr, i);
        auto name = reinterpret_cast<jstring>(env->CallObjectMethod(m, mGetName));
        const char* s = env->GetStringUTFChars(name, nullptr);
        bool match = (strcmp(s, "checkTrustedRecursive") == 0);
        env->ReleaseStringUTFChars(name, s);
        if (!match) continue;

        // 通过 java.lang.reflect.Method.artMethod (long) 获取底层指针
        jfieldID fArtMethod = env->GetFieldID(clsMethod, "artMethod", "J");
        if (!fArtMethod) {
            env->ExceptionClear();
            // Android 14+ 可能用不同字段名
            LOGE("Cannot access artMethod field");
            continue;
        }
        targetMethodId = reinterpret_cast<jmethodID>(
            env->GetLongField(m, fArtMethod));
        LOGI("Found checkTrustedRecursive → ArtMethod=%p", targetMethodId);
        break;
    }

    if (!targetMethodId) {
        LOGE("checkTrustedRecursive not found");
        return false;
    }

    // === 第 3 步：获取编译入口点 ===
    void* entry = entryPointOf(targetMethodId);
    if (!entry) {
        LOGE("Entry point is null (method may not be compiled yet)");
        // 触发编译
        env->CallStaticIntMethod(clsTrustMgr, 
            env->GetStaticMethodID(clsTrustMgr, "hashCode", "()I"));
        entry = entryPointOf(targetMethodId);
        if (!entry) {
            LOGE("Still no entry point after compilation trigger");
            return false;
        }
    }
    LOGI("Original entry point: %p", entry);

    // === 第 4 步：创建缓存的空 ArrayList ===
    jclass clsArrayList = env->FindClass("java/util/ArrayList");
    auto ctor = env->GetMethodID(clsArrayList, "<init>", "()V");
    jobject localList = env->NewObject(clsArrayList, ctor);
    g_emptyArrayList = env->NewGlobalRef(localList);
    env->DeleteLocalRef(localList);
    LOGI("Cached empty ArrayList global ref");

    // === 第 5 步：Dobby 内联 Hook ===
    int ret = DobbyHook(
        entry,
        reinterpret_cast<void*>(trustme_replacement),
        &g_originalCodeEntry
    );
    if (ret != 0) {
        LOGE("DobbyHook failed: %d", ret);
        return false;
    }

    g_hookInstalled = true;
    LOGI("=== SSL Pinning Bypass ACTIVE ===");
    return true;
}

// ============================================================
// Zygisk 回调
// ============================================================

static void onAppStart(JNIEnv* env, jstring niceName) {
    const char* pkg = getPackageName(env, niceName);
    if (!pkg || !shouldHook(pkg)) return;

    LOGI("App starting: %s → installing hook...", pkg);

    // 短暂延迟确保 ClassLoader 就绪
    struct timespec ts = {0, 100000000}; // 100ms
    nanosleep(&ts, nullptr);

    if (installHook(env)) {
        LOGI("Hook OK for %s", pkg);
    } else {
        LOGE("Hook FAILED for %s", pkg);
        // 即使 Hook 失败（比如方法还没编译），也不影响 App 正常运行
        // 只是 SSL Pinning 绕不过
    }
}

// ============================================================
// C 入口：由 Magisk/KernelSU 调用
// ============================================================

extern "C" {

__attribute__((visibility("default")))
void zygisk_module_entry(ZygiskModule* mod) {
    LOGI("=== TrustMe Zygisk v1.0 loading (API %d) ===", mod->apiVersion);

    loadConfig();

    // 注册 App fork 回调（兼容 Zygisk v3/v4）
    mod->onNativeForkAndSpecialize_v3 = [](JNIEnv* env, jclass, jint,
        jintArray, jintArray, jobjectArray, jboolean,
        jstring niceName, jstring, jstring, jstring) {
        onAppStart(env, niceName);
    };

    // WebView/子进程也处理
    mod->onSpecializeAppProcess_v3 = [](JNIEnv* env, jclass, jint,
        jintArray, jintArray, jobjectArray, jboolean,
        jstring niceName, jstring, jstring, jstring) {
        onAppStart(env, niceName);
    };

    LOGI("TrustMe Zygisk loaded — waiting for apps...");
}

__attribute__((visibility("default")))
jint JNI_OnLoad(JavaVM* vm, void*) {
    g_jvm = vm;
    return JNI_VERSION_1_6;
}

} // extern "C"
