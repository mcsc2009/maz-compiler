#!/usr/bin/env bash
# build_msys2.sh - 在 Windows (MSYS2 UCRT64 / MINGW64) 下用 g++ 一键构建 mazc GUI
#
# 用法：
#   在 MSYS2 UCRT64 终端中执行：  bash build_msys2.sh
#
# 说明：
#   - 只依赖 g++/gcc（MinGW-w64），无需 clang / CMake / vcpkg
#   - GLFW 3.4 与 Dear ImGui 源码已内置于 deps/，无需联网
#   - 如需使用交叉编译工具链，可通过环境变量指定，例如：
#       CC=x86_64-w64-mingw32-gcc CXX=x86_64-w64-mingw32-g++ bash build_msys2.sh
set -e

PROJECT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$PROJECT_DIR/build"
DEPS_DIR="$PROJECT_DIR/deps"

# 允许外部覆盖编译器；默认使用 PATH 中的 gcc/g++
CC="${CC:-gcc}"
CXX="${CXX:-g++}"
AR="${AR:-ar}"
# Windows 资源编译器; 交叉构建时可用 WINDRES=x86_64-w64-mingw32-windres 覆盖
WINDRES="${WINDRES:-windres}"

echo "=============================================="
echo "  mazc GUI 编译器 — Windows 构建脚本 (MSYS2/MinGW)"
echo "  CC=$CC  CXX=$CXX"
echo "=============================================="

mkdir -p "$BUILD_DIR"

GLFW_DIR="$DEPS_DIR/glfw"
GLFW_SRC="$GLFW_DIR/src"
GLFW_INC="$GLFW_DIR/include"
IMGUI_DIR="$DEPS_DIR/imgui"

CFLAGS="-std=c99 -O2 -D_GLFW_USE_CONFIG_H"
CXXFLAGS="-std=c++17 -O2"

# Windows 使用 Win32 + WGL 平台配置（由脚本生成，避免与 Linux 配置互相覆盖）
cat > "$GLFW_SRC/glfw_config.h" << 'EOF'
#ifndef _GLFW_CONFIG_H_
#define _GLFW_CONFIG_H_
#define _GLFW_WIN32
#define _GLFW_WGL
#define _GLFW_USE_OPENGL
#define _GLFW_HAS_WIN32_GETMONITORINFO
#define _GLFW_HAS_XINPUT
#define _GLFW_HAS_DPI_AWARENESS
#endif
EOF

# ============================================================
# 1. 编译 GLFW (Win32 + WGL)
# ============================================================
echo ""
echo "[1/6] 编译 GLFW 3.4 (Win32/WGL)..."

GLFW_SOURCES=(
    context.c init.c input.c monitor.c platform.c vulkan.c window.c
    wgl_context.c egl_context.c osmesa_context.c
    null_joystick.c null_monitor.c null_init.c null_window.c
    win32_init.c win32_joystick.c win32_module.c win32_monitor.c
    win32_thread.c win32_time.c win32_window.c
)

OBJ_FILES=""
for src in "${GLFW_SOURCES[@]}"; do
    obj="$BUILD_DIR/glfw_${src%.c}.o"
    if [ ! -f "$GLFW_SRC/$src" ]; then continue; fi
    if [ ! -f "$obj" ]; then
        "$CC" -c "$GLFW_SRC/$src" -o "$obj" \
            -I"$GLFW_INC" -I"$GLFW_SRC" \
            $CFLAGS -Wall -Wno-deprecated -Wno-unused-function -Wno-unused-parameter
    fi
    OBJ_FILES="$OBJ_FILES $obj"
done
"$AR" rcs "$BUILD_DIR/libglfw3.a" $OBJ_FILES
echo "  GLFW 完成 -> $BUILD_DIR/libglfw3.a"

# ============================================================
# 2. 编译 Dear ImGui
# ============================================================
echo ""
echo "[2/6] 编译 Dear ImGui..."

IMGUI_SOURCES=(imgui.cpp imgui_draw.cpp imgui_widgets.cpp imgui_tables.cpp imgui_demo.cpp
    backends/imgui_impl_glfw.cpp backends/imgui_impl_opengl3.cpp)
for src in "${IMGUI_SOURCES[@]}"; do
    obj="$BUILD_DIR/imgui_$(basename "${src%.cpp}").o"
    if [ ! -f "$obj" ]; then
        "$CXX" -c "$IMGUI_DIR/$src" -o "$obj" \
            -I"$IMGUI_DIR" -I"$IMGUI_DIR/backends" -I"$GLFW_INC" \
            $CXXFLAGS
    fi
done
echo "  Dear ImGui 完成"

# ============================================================
# 3. 编译 mazc 编译器后端（作为库）
# ============================================================
echo ""
echo "[3/6] 编译 mazc 编译器后端..."
# 源码更新时必须重编（否则陈旧的 mazc.o 会让新后端/修复进不了二进制）
if [ ! -f "$BUILD_DIR/mazc.o" ] || [ "$PROJECT_DIR/mazc.c" -nt "$BUILD_DIR/mazc.o" ] || \
   [ "$PROJECT_DIR/maz_native.h" -nt "$BUILD_DIR/mazc.o" ] || \
   [ "$PROJECT_DIR/maz_native_helpers.h" -nt "$BUILD_DIR/mazc.o" ] || \
   [ "$PROJECT_DIR/maz_native_helpers_win.h" -nt "$BUILD_DIR/mazc.o" ] || \
   [ "$PROJECT_DIR/maz_portable.h" -nt "$BUILD_DIR/mazc.o" ]; then
    echo "  编译 mazc.o (源码已更新)..."
    "$CC" -c "$PROJECT_DIR/mazc.c" -o "$BUILD_DIR/mazc.o" \
        -DMAZC_AS_LIBRARY -std=c99 -O2 -Wall -Wno-unused-function
fi
echo "  mazc 完成"

# ============================================================
# 3b. 预编译 Windows 版运行时库 libmaz.a 放到 exe 同目录
#     （GUI 里编译 maz 程序时，mazc 会优先从 exe 目录找它；
#      Windows 下 HTTPS/TLS 自动用桩实现，无需 libcurl/OpenSSL）
# ============================================================
echo ""
echo "[3b/6] 预编译运行时库 libmaz.a..."
"$CC" -c "$PROJECT_DIR/maz_runtime.c" -o "$BUILD_DIR/maz_runtime.o" -std=c99 -O2
"$AR" rcs "$BUILD_DIR/libmaz.a" "$BUILD_DIR/maz_runtime.o"
rm -f "$BUILD_DIR/maz_runtime.o"
# 头文件供生成的 C 代码 #include；源码作为兜底（库缺失时现场编译）
cp "$PROJECT_DIR/maz_runtime.h" "$BUILD_DIR/maz_runtime.h"
cp "$PROJECT_DIR/maz_runtime.c" "$BUILD_DIR/maz_runtime.c"
echo "  libmaz.a + maz_runtime.h/c 已放到 $BUILD_DIR/"

# ============================================================
# 4. 链接 mazc_gui.exe
# ============================================================
echo ""
echo "[4/6] 编译 Windows 图标资源 (.rc -> COFF .o)..."
"$WINDRES" -i "$PROJECT_DIR/assets/maz-icon.rc" \
    -o "$BUILD_DIR/maz_icon_res.o" -I "$PROJECT_DIR/assets"
echo "  资源完成 -> $BUILD_DIR/maz_icon_res.o (.rsrc)"

echo ""
echo "[5/6] 链接 mazc_gui.exe..."

IMGUI_OBJS=""
for src in "${IMGUI_SOURCES[@]}"; do
    IMGUI_OBJS="$IMGUI_OBJS $BUILD_DIR/imgui_$(basename "${src%.cpp}").o"
done

"$CXX" -o "$BUILD_DIR/mazc_gui.exe" \
    "$PROJECT_DIR/mazc_gui.cpp" \
    "$BUILD_DIR/mazc.o" \
    "$BUILD_DIR/maz_icon_res.o" \
    $IMGUI_OBJS \
    "$BUILD_DIR/libglfw3.a" \
    -I"$IMGUI_DIR" -I"$IMGUI_DIR/backends" \
    -I"$GLFW_INC" -I"$PROJECT_DIR" \
    -std=c++17 -O2 \
    -static-libgcc -static-libstdc++ \
    -lopengl32 -lgdi32 -luser32 -lkernel32 -lws2_32 -lmsimg32 -lwinmm -lm

echo ""
echo "=============================================="
echo "  构建成功！"
echo "  可执行文件: $BUILD_DIR/mazc_gui.exe"
echo "  运行方式:   双击该 exe，或在终端执行 ./build/mazc_gui.exe"
echo "  图标: assets/maz-icon.svg 为单源主视觉, exe 图标由 windres 编入 .rsrc。"
echo "  注意: 请保持 libmaz.a / maz_runtime.h / maz_cn.ttf 与 exe 同目录，"
echo "        否则 GUI 内编译 maz 程序或中文显示会失败。"
echo "=============================================="
