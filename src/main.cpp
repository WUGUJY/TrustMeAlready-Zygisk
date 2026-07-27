/*
 * trustme-zygisk: SSL Pinning Bypass — 纯 Zygisk，零外部依赖
 *
 * 无 Dobby，无第三方库。直接用 mprotect 修改 ArtMethod
 * 入口指针替换 TrustManagerImpl.checkTrustedRecursive 为返回空列表。
 */
#include <jni.h>
#include <android/log.h>
#include <dlfcn.h>
#include <string>
#include <vector>
#include <fstream>
#include <mutex>
#include <unistd.h>
#include <sys/mman.h>
#include <cstring>

#include "zygisk.hpp"

#define TAG  "TrustMeZygisk"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

// ============================================================
// 全局状态
// ============================================================
static jobject   g_emptyList = nullptr;    // 缓存空 ArrayList
static bool      g_hookDone = false;
static std::mutex g_mutex;
static void*     g_trampMem = nullptr;     // mmap 分配的跳板内存

// ============================================================
// 替身函数 —— 被跳板调用
// ============================================================
// checkTrustedRecursive 的"替身"。参数匹配调用约定（简单忽略），
// 只返回预缓存的空 ArrayList。
extern "C" void* replacementCheckTrusted(void*, ...) {
    return (void*)g_emptyList;
}

// ============================================================
// 极小 ARM64 跳板构建
// ============================================================
// 16 字节 ARM64 跳转指令：
//   LDR X16, #8      ; 0x58000058
//   BR  X16          ; 0xD61F0200
//   .quad target      ; 目标地址 (8 字节)
//
// ART 在跳转中使用 x16/x17 作为临时寄存器，不会与参数冲突。

static const uint32_t TRAMP_INSN0 = 0x58000058; // ldr x16, #8 (PC+8)
static const uint32_t TRAMP_INSN1 = 0xD61F0200; // br  x16

static void* allocTrampoline(void* target) {
    size_t pageSz = sysconf(_SC_PAGESIZE);
    void* mem = mmap(nullptr, pageSz,
        PROT_READ | PROT_WRITE | PROT_EXEC,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return nullptr;

    auto* p = (uint32_t*)mem;
    p[0] = TRAMP_INSN0;
    p[1] = TRAMP_INSN1;
    p[2] = (uint32_t)(uintptr_t)target;
    p[3] = (uint32_t)((uintptr_t)target >> 32);

    __builtin___clear_cache((char*)mem, (char*)mem + 16);
    return mem;
}

// ============================================================
// ArtMethod 入口偏移探测
// ============================================================
static size_t g_entryOff = 0;

static void detectOffset(JNIEnv* env) {
    if (g_entryOff) return;
    jclass cls = env->FindClass("java/lang/Object");
    auto m = env->GetMethodID(cls, "toString", "()Ljava/lang/String;");
    for (size_t off : {24, 16, 32, 0, 8, 40}) {
        auto ptr = *reinterpret_cast<void**>((uint8_t*)m + off);
        if (ptr && (uintptr_t)ptr > 0x1000 && ((uintptr_t)ptr & 3) == 0) {
            g_entryOff = off;
            LOGI("ArtMethod entryPoint offset = %zu", off);
            return;
        }
    }
    g_entryOff = sizeof(void*) == 8 ? 24 : 16;
    LOGI("Fallback offset = %zu", g_entryOff);
}

// ============================================================
// Hook 安装
// ============================================================
static bool install(JNIEnv* env) {
    std::lock_guard<std::mutex> lk(g_mutex);
    if (g_hookDone) return true;

    detectOffset(env);
    if (!g_entryOff) return false;

    // 1) 找 TrustManagerImpl
    jclass clsTM = env->FindClass("com/android/org/conscrypt/TrustManagerImpl");
    if (!clsTM) { env->ExceptionClear(); return false; }

    // 2) 找 checkTrustedRecursive 的 ArtMethod
    jclass clsMethod = env->FindClass("java/lang/reflect/Method");
    auto mGetName = env->GetMethodID(clsMethod, "getName", "()Ljava/lang/String;");
    auto mGetDecl = env->GetMethodID(
        env->GetObjectClass(clsTM), "getDeclaredMethods", "()[Ljava/lang/reflect/Method;");
    auto arr = (jobjectArray)env->CallObjectMethod(clsTM, mGetDecl);
    if (!arr) return false;

    jmethodID targetAM = nullptr;
    jfieldID fArtMethod = env->GetFieldID(clsMethod, "artMethod", "J");
    if (!fArtMethod) env->ExceptionClear();

    for (jsize i = 0, n = env->GetArrayLength(arr); i < n; i++) {
        auto mObj = env->GetObjectArrayElement(arr, i);
        auto jname = (jstring)env->CallObjectMethod(mObj, mGetName);
        const char* s = env->GetStringUTFChars(jname, nullptr);
        bool match = !strcmp(s, "checkTrustedRecursive");
        env->ReleaseStringUTFChars(jname, s);
        if (!match) continue;
        if (fArtMethod) targetAM = (jmethodID)env->GetLongField(mObj, fArtMethod);
        break;
    }

    // 退路：尝试直接的 GetMethodID
    if (!targetAM) {
        const char* sigs[] = {
            "([Ljava/security/cert/X509Certificate;Ljava/lang/String;[BLjava/lang/String;ZLjava/net/Socket;)Ljava/util/List;",
            "([Ljava/security/cert/X509Certificate;Ljava/lang/String;Ljava/net/Socket;)Ljava/util/List;",
        };
        for (auto sig : sigs) {
            targetAM = env->GetMethodID(clsTM, "checkTrustedRecursive", sig);
            if (targetAM) break; else env->ExceptionClear();
        }
    }
    if (!targetAM) { LOGE("checkTrustedRecursive not found"); return false; }
    LOGI("Target ArtMethod = %p", targetAM);

    // 3) 获取编译入口
    auto slot = reinterpret_cast<void**>((uint8_t*)targetAM + g_entryOff);
    auto orig = *slot;
    if (!orig) {
        env->CallStaticIntMethod(clsTM, env->GetStaticMethodID(clsTM, "hashCode", "()I"));
        orig = *slot;
    }
    if (!orig) { LOGE("No compiled entry point"); return false; }
    LOGI("Original compiled entry = %p", orig);

    // 4) 预缓存空 ArrayList
    jclass clsAL = env->FindClass("java/util/ArrayList");
    auto ctor = env->GetMethodID(clsAL, "<init>", "()V");
    jobject local = env->NewObject(clsAL, ctor);
    g_emptyList = env->NewGlobalRef(local);
    env->DeleteLocalRef(local);

    // 5) 构建跳板
    void* tramp = allocTrampoline((void*)replacementCheckTrusted);
    if (!tramp) { LOGE("Failed to allocate trampoline"); return false; }
    g_trampMem = tramp;

    // 6) 写入 ArtMethod 入口指针
    size_t pageSz = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)slot & ~(pageSz - 1);
    mprotect((void*)page, pageSz, PROT_READ | PROT_WRITE);
    *slot = tramp;
    mprotect((void*)page, pageSz, PROT_READ);
    __builtin___clear_cache((char*)slot, (char*)slot + sizeof(void*));

    g_hookDone = true;
    LOGI("=== SSL Pinning Bypass ACTIVE ===");
    return true;
}

// ============================================================
// 配置
// ============================================================
static bool g_hookAll = true;
static std::vector<std::string> g_targets;

static void loadCfg() {
    std::ifstream f("/data/local/tmp/trustme_zygisk.conf");
    if (!f) { g_hookAll = true; return; }
    g_hookAll = false; g_targets.clear();
    std::string ln;
    while (std::getline(f, ln)) {
        while (!ln.empty() && isspace(ln.front())) ln.erase(0, 1);
        while (!ln.empty() && isspace(ln.back()))  ln.pop_back();
        if (ln.empty() || ln[0] == '#') continue;
        if (ln == "*") { g_hookAll = true; break; }
        g_targets.push_back(ln);
    }
}

static bool should(const char* p) {
    if (!p || isSpecialProcess(p)) return false;
    if (g_hookAll) return true;
    for (auto& t : g_targets) if (t == p) return true;
    return false;
}

// ============================================================
// Zygisk 回调
// ============================================================
static void onApp(JNIEnv* env, jstring nice) {
    const char* pkg = getPackageName(env, nice);
    if (!pkg || !should(pkg)) return;
    LOGI("App: %s → installing hook", pkg);
    struct timespec ts = {0, 100000000}; nanosleep(&ts, nullptr);
    install(env);
}

// ============================================================
// 入口
// ============================================================
extern "C" {
__attribute__((visibility("default")))
void zygisk_module_entry(ZygiskModule* m) {
    LOGI("TrustMe Zygisk loading (API v%d)", m->apiVersion);
    loadCfg();
    m->onNativeForkAndSpecialize_v3 = [](JNIEnv* e, jclass, jint, jintArray,
        jintArray, jobjectArray, jboolean, jstring n, jstring, jstring, jstring) {
        onApp(e, n);
    };
    m->onSpecializeAppProcess_v3 = m->onNativeForkAndSpecialize_v3;
    LOGI("TrustMe loaded — waiting for apps...");
}

__attribute__((visibility("default")))
jint JNI_OnLoad(JavaVM* vm, void*) { return JNI_VERSION_1_6; }
}
