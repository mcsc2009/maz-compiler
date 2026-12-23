#!/usr/bin/env bash
# build_linux.sh - 在 Linux 下用 gcc/g++ 一键构建 mazc GUI
# 内置 GLFW/ImGui 源码，仅需系统 GL/X11 开发库：
#   sudo apt install libgl-dev libx11-dev libxrandr-dev libxinerama-dev \
#                    libxcursor-dev libxi-dev libxext-dev libcurl4-openssl-dev
set -e

PROJECT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$PROJECT_DIR/build-linux"
DEPS_DIR="$PROJECT_DIR/deps"

CC="${CC:-gcc}"
CXX="${CXX:-g++}"
AR="${AR:-ar}"

echo "=============================================="
echo "  mazc GUI 编译器 — Linux 构建脚本"
echo "  CC=$CC  CXX=$CXX"
echo "=============================================="

mkdir -p "$BUILD_DIR"

GLFW_DIR="$DEPS_DIR/glfw"
GLFW_SRC="$GLFW_DIR/src"
GLFW_INC="$GLFW_DIR/include"
IMGUI_DIR="$DEPS_DIR/imgui"

# Linux 使用 X11 平台配置
cat > "$GLFW_SRC/glfw_config.h" << 'EOF'
#ifndef _GLFW_CONFIG_H_
#define _GLFW_CONFIG_H_
#define _GLFW_X11
#define _GLFW_GLX
#define _GLFW_USE_OPENGL
#define _GLFW_HAS_GLXGETPROCADDRESS
#define _GLFW_HAS_DLOPEN
#define _GLFW_HAS_PTHREAD
#define _GLFW_HAS_POSIX_POLL
#define _GLFW_HAS_LINUX_JOYSTICK
#define _GLFW_HAS_XRANDR
#define _GLFW_HAS_XINERAMA
#define _GLFW_HAS_XCURSOR
#define _GLFW_HAS_XINPUT
#define _GLFW_HAS_XF86VM
#define _GLFW_HAS_SYSCONF
#define _GLFW_HAS_SYSCTL 0
#endif
EOF

echo ""
echo "[1/4] 编译 GLFW 3.4 (X11/GLX)..."
GLFW_SOURCES=(
    context.c init.c input.c monitor.c platform.c vulkan.c window.c
    glx_context.c egl_context.c osmesa_context.c
    null_joystick.c null_monitor.c null_init.c null_window.c
    x11_init.c x11_monitor.c x11_window.c x11_platform.c xkb_unicode.c
    linux_joystick.c posix_module.c posix_time.c posix_thread.c posix_poll.c
)
OBJ_FILES=""
for src in "${GLFW_SOURCES[@]}"; do
    obj="$BUILD_DIR/glfw_${src%.c}.o"
    [ ! -f "$GLFW_SRC/$src" ] && continue
    if [ ! -f "$obj" ]; then
        "$CC" -c "$GLFW_SRC/$src" -o "$obj" \
            -I"$GLFW_INC" -I"$GLFW_SRC" \
            -std=c99 -O2 -D_GLFW_USE_CONFIG_H -D_GNU_SOURCE \
            -Wall -Wno-deprecated -Wno-unused-function -Wno-unused-parameter
    fi
    OBJ_FILES="$OBJ_FILES $obj"
done
"$AR" rcs "$BUILD_DIR/libglfw3.a" $OBJ_FILES
echo "  GLFW 完成"

echo ""
echo "[2/4] 编译 Dear ImGui..."
IMGUI_SOURCES=(imgui.cpp imgui_draw.cpp imgui_widgets.cpp imgui_tables.cpp imgui_demo.cpp
    backends/imgui_impl_glfw.cpp backends/imgui_impl_opengl3.cpp)
for src in "${IMGUI_SOURCES[@]}"; do
    obj="$BUILD_DIR/imgui_$(basename "${src%.cpp}").o"
    if [ ! -f "$obj" ]; then
        "$CXX" -c "$IMGUI_DIR/$src" -o "$obj" \
            -I"$IMGUI_DIR" -I"$IMGUI_DIR/backends" -I"$GLFW_INC" \
            -std=c++17 -O2
    fi
done
echo "  Dear ImGui 完成"

echo ""
echo "[3/4] 编译 mazc 编译器后端..."
# 源码更新时必须重编（否则陈旧的 mazc.o 会让新后端/修复进不了二进制）
if [ ! -f "$BUILD_DIR/mazc.o" ] || [ "$PROJECT_DIR/mazc.c" -nt "$BUILD_DIR/mazc.o" ] || \
   [ "$PROJECT_DIR/maz_native.h" -nt "$BUILD_DIR/mazc.o" ] || \
   [ "$PROJECT_DIR/maz_native_helpers.h" -nt "$BUILD_DIR/mazc.o" ] || \
   [ "$PROJECT_DIR/maz_native_helpers_win.h" -nt "$BUILD_DIR/mazc.o" ] || \
   [ "$PROJECT_DIR/maz_portable.h" -nt "$BUILD_DIR/mazc.o" ]; then
    echo "  编译 mazc.o (源码已更新)..."
    "$CC" -c "$PROJECT_DIR/mazc.c" -o "$BUILD_DIR/mazc.o" \
        -DMAZC_AS_LIBRARY -std=c99 -O2 -Wall -Wno-unused-function -D_GNU_SOURCE
fi
echo "  mazc 完成"

echo ""
echo "[3b/5] 预编译运行时库 libmaz.a（含完整 HTTPS/TLS）..."
"$CC" -c "$PROJECT_DIR/maz_runtime.c" -o "$BUILD_DIR/maz_runtime.o" -std=c99 -O2 -D_GNU_SOURCE
"$AR" rcs "$BUILD_DIR/libmaz.a" "$BUILD_DIR/maz_runtime.o"
rm -f "$BUILD_DIR/maz_runtime.o"
cp "$PROJECT_DIR/maz_runtime.h" "$BUILD_DIR/maz_runtime.h"
cp "$PROJECT_DIR/maz_runtime.c" "$BUILD_DIR/maz_runtime.c"
echo "  libmaz.a + maz_runtime.h/c 已放到 $BUILD_DIR/"

echo ""
echo "[4/5] 链接 mazc_gui (Linux)..."
IMGUI_OBJS=""
for src in "${IMGUI_SOURCES[@]}"; do
    IMGUI_OBJS="$IMGUI_OBJS $BUILD_DIR/imgui_$(basename "${src%.cpp}").o"
done
"$CXX" -o "$BUILD_DIR/mazc_gui" \
    "$PROJECT_DIR/mazc_gui.cpp" \
    "$BUILD_DIR/mazc.o" $IMGUI_OBJS "$BUILD_DIR/libglfw3.a" \
    -I"$IMGUI_DIR" -I"$IMGUI_DIR/backends" -I"$GLFW_INC" -I"$PROJECT_DIR" \
    -std=c++17 -O2 \
    -lGL -lX11 -lXrandr -lXinerama -lXcursor -lXi -lXext -lpthread -ldl -lm

echo ""
echo "=============================================="
echo "  构建成功！可执行文件: $BUILD_DIR/mazc_gui"
echo "=============================================="
