#!/bin/bash
# ============================================================
# TrustMe Zygisk - 一键构建脚本
# 
# 环境要求：
#   - Linux (或 WSL)  
#   - Android NDK r26+ (设置 ANDROID_NDK 环境变量)
#   - CMake 3.22+
# 
# 用法：
#   export ANDROID_NDK=/path/to/android-ndk-r27
#   ./build.sh
# 
# 产物：
#   module.zip → 可直接在 Magisk/KernelSU 刷入
# ============================================================

set -e

# 颜色输出
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

info()  { echo -e "${GREEN}[INFO]${NC} $1"; }
warn()  { echo -e "${YELLOW}[WARN]${NC} $1"; }
error() { echo -e "${RED}[ERROR]${NC} $1"; exit 1; }

# ============================================================
# 1. 检查环境
# ============================================================
info "检查构建环境..."

[ -z "$ANDROID_NDK" ] && error "请设置 ANDROID_NDK 环境变量"
[ ! -d "$ANDROID_NDK" ] && error "ANDROID_NDK 目录不存在: $ANDROID_NDK"

TOOLCHAIN="$ANDROID_NDK/build/cmake/android.toolchain.cmake"
[ ! -f "$TOOLCHAIN" ] && error "找不到 toolchain: $TOOLCHAIN"

NDK_VER=$(grep -oP 'Pkg\.Revision.*=\s*\K[0-9.]+' "$ANDROID_NDK/source.properties" 2>/dev/null || echo "unknown")
info "NDK 版本: $NDK_VER"

# ============================================================
# 2. 构建
# ============================================================
PROJECT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$PROJECT_DIR/build"
OUTPUT_DIR="$PROJECT_DIR/output"

info "清理旧构建..."
rm -rf "$BUILD_DIR" "$OUTPUT_DIR"
mkdir -p "$OUTPUT_DIR"

info "CMake 配置..."
cmake -B "$BUILD_DIR" \
    -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
    -DANDROID_ABI=arm64-v8a \
    -DANDROID_PLATFORM=android-28 \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS="-flto=thin" \
    -G Ninja

info "编译中..."
cmake --build "$BUILD_DIR" -j$(nproc 2>/dev/null || echo 4)

# ============================================================
# 3. 打包 Magisk 模块
# ============================================================
info "打包 Magisk 模块..."

# 模块结构
MODULE_DIR="$OUTPUT_DIR/module"
mkdir -p "$MODULE_DIR/zygisk"

# 复制 .so 文件
cp "$BUILD_DIR/libtrustme.so" "$MODULE_DIR/zygisk/arm64-v8a.so"

# 复制 module.prop
cp "$PROJECT_DIR/module/module.prop" "$MODULE_DIR/"

# 打包
cd "$MODULE_DIR"
zip -r "$OUTPUT_DIR/trustme-zygisk-v1.0.zip" ./* 2>/dev/null
cd "$PROJECT_DIR"

# 也提供未压缩的模块目录
cp -r "$MODULE_DIR" "$OUTPUT_DIR/trustme-zygisk"

# ============================================================
# 4. 完成
# ============================================================
SO_SIZE=$(ls -lh "$MODULE_DIR/zygisk/arm64-v8a.so" | awk '{print $5}')

echo ""
info "===== 构建成功！ ====="
echo "  模块 ZIP:  $OUTPUT_DIR/trustme-zygisk-v1.0.zip"
echo "  模块目录:  $OUTPUT_DIR/trustme-zygisk"
echo "  .so 大小:  $SO_SIZE"
echo ""
info "安装方法："
echo "  1. 将 trustme-zygisk-v1.0.zip 传入手机"
echo "  2. Magisk → 模块 → 从本地安装 → 选择 zip → 重启"
echo "  (KernelSU 用户: 将 trustme-zygisk 目录放入 /data/adb/modules/)"
echo ""
warn "注意：默认对所有 App 生效"
echo "  如需指定目标 App，创建 /data/local/tmp/trustme_zygisk.conf"
echo "  每行一个包名，或用 * 表示全部"
