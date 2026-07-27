# TrustMe Zygisk - SSL Pinning 绕过（无需 LSPosed！）

基于 TrustMeAlready 的纯 Zygisk 版本。**无需 LSPosed**，利用 Zygisk 在 App 进程创建时直接 Hook `TrustManagerImpl.checkTrustedRecursive`，绕过 SSL 证书验证。

---

## 为什么不需要 LSPosed？

| | 原版 TrustMeAlready | TrustMe Zygisk |
|---|---|---|
| **依赖** | LSPosed / Xposed | 仅 Zygisk（Magisk 自带） |
| **注入方式** | Xposed API → 每个 App 进程 | Zygisk 原生注入 → 每个 App 进程 |
| **Hook 方式** | `XC_MethodReplacement` | Dobby 内联 Hook + ArtMethod 操作 |
| **被检测风险** | 中等（App 可检测 Xposed API） | 很低（纯底层，无 Java 框架） |
| **配置方式** | LSPosed 管理器勾选 | 配置文件 `trustme_zygisk.conf` |

---

## 环境要求

| 设备端 | 版本 |
|---|---|
| Android 版本 | **Android 9 ~ 14** |
| Magisk | 26.0+ (启用 Zygisk) |
| 或 KernelSU | 需配合 ZygiskNext 模块 |

| 构建端 | 版本 |
|---|---|
| 系统 | Linux / WSL / macOS |
| Android NDK | r26 或 r27 |
| CMake | 3.22+ |

---

## 快速开始

### 步骤 1：构建模块

```bash
# 设置 NDK 路径
export ANDROID_NDK=/path/to/android-ndk-r27

# 一键构建
chmod +x build.sh
./build.sh

# 产物在 output/ 目录
# → trustme-zygisk-v1.0.zip
```

### 步骤 2：安装到手机

```
Magisk:
  1. 打开 Magisk → 模块
  2. 从本地安装 → 选择 trustme-zygisk-v1.0.zip
  3. 重启手机

KernelSU + ZygiskNext:
  1. 确保已安装 ZygiskNext 模块
  2. 将 output/trustme-zygisk 目录复制到 /data/adb/modules/
  3. 重启手机
```

### 步骤 3（可选）：配置目标 App

```bash
# 默认对所有 App 生效，无需配置
# 如需指定目标：
adb shell
echo "com.example.app" > /data/local/tmp/trustme_zygisk.conf
# 或对所有 App：
echo "*" > /data/local/tmp/trustme_zygisk.conf
```

---

## 验证是否生效

```bash
# 查看日志
adb logcat | grep TrustMeZygisk

# 应该看到：
# TrustMeZygisk: TrustMe Zygisk module loading...
# TrustMeZygisk: Config: hookAll=1, targets=0
# TrustMeZygisk: App starting: com.example.bank → installing hook...
# TrustMeZygisk: ArtMethod entryPoint offset = 24 (detected)
# TrustMeZygisk: Found checkTrustedRecursive → ArtMethod=0x...
# TrustMeZygisk: === SSL Pinning Bypass ACTIVE ===
```

---

## 项目结构

```
TrustMeAlready-Zygisk/
├── src/
│   ├── main.cpp          # Zygisk 入口 + Hook 逻辑（核心）
│   ├── zygisk.hpp         # Zygisk API 最小化头文件
│   └── export.map         # 符号导出控制
├── module/
│   └── module.prop        # Magisk 模块元数据
├── CMakeLists.txt         # NDK 构建配置
├── build.sh               # 一键构建脚本
└── trustme_zygisk.conf    # 配置文件示例
```

---

## 工作原理

```
设备开机
  └→ Zygote 进程启动
      └→ Magisk 的 Zygisk 加载 libtrustme.so
          └→ 注册 App fork 回调

App 启动时：
  1. Zygote fork 出新进程
  2. Zygisk 调用我们的回调
  3. 回调中安装 Hook：
     a. 探测 ArtMethod 布局（自动适配 Android 版本）
     b. 通过反射找到 TrustManagerImpl.checkTrustedRecursive
     c. 获取其编译入口点
     d. Dobby 内联 Hook → 替换为返回空列表的函数
  4. App 继续正常启动（此时 Hook 已就绪）

App 发起 HTTPS 请求时：
  系统调用 TrustManagerImpl.checkTrustedRecursive()
    → 被 Hook 拦截
    → 直接返回空 ArrayList<X509Certificate>
    → "所有证书都可信" 
    → SSL Pinning 失效 ✓
```

---

## 故障排查

### 日志显示 "TrustManagerImpl not found"
- 某些 ROM 可能重命名了该类，可尝试 `adb logcat | grep TrustMeZygisk` 查看详细错误
- 如遇到此类 ROM，需要适配（联系开发者）

### 日志显示 "Entry point is null"
- 方法还没被 AOT 编译，Hook 会自动触发编译然后重试
- 如果仍失败，重启目标 App 试试

### Hook 成功但抓包仍失败
- 确认代理/抓包工具证书已正确安装
- 某些 App 使用自定义 SSL 实现（非 Conscrypt），此模块无法覆盖
- 可尝试配合 `kirklin/TrustMe`（覆盖 37+ 种 SSL 实现）

---

## License

基于 TrustMeAlready (ViRb3) 的设计，采用 AGPL-3.0 许可证。

⚠️ **仅用于安全测试和学习目的**，请遵守当地法律。
