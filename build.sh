#!/bin/bash
# build.sh - maz 编译器 GUI 一键构建脚本（优化版）
# 改进:
#   - 自动生成 GLFW glfw_config.h
#   - 自动补丁 mazc_gui.cpp 缺少的 #include <GL/gl.h>
#   - 增量构建：每个阶段的 .o 独立缓存
#   - 安装运行时库检测
#   - 更清晰的错误诊断
set -e

PROJECT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$PROJECT_DIR/build"
DEPS_DIR="$PROJECT_DIR/deps"
X11_INC="/tmp/x11headers/usr/include"

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; NC='\033[0m'

echo "=============================================="
echo "  mazc GUI 编译器 — 构建脚本"
echo "  $(date '+%Y-%m-%d %H:%M:%S')"
echo "=============================================="

# ---- 跨平台系统库检测与安装 ----
# 支持: apt(deb), dnf/yum(rpm), pacman(arch), zypper(suse), apk(alpine)
# 自动检测 sudo 可用性，无 sudo 时尝试无特权安装或跳过
_check_system_libs() {
    local PKG_MGR="" PKG_INSTALL="" PKG_UPDATE="" HAS_SUDO="" CHECK_CMD=""
    local libs="" missing=""

    # 检测 sudo
    if command -v sudo &>/dev/null && sudo -n true 2>/dev/null; then
        HAS_SUDO="sudo"
    fi

    # 检测包管理器
    if     command -v apt-get &>/dev/null; then
        PKG_MGR="apt"; PKG_UPDATE="$HAS_SUDO apt-get update -qq"; PKG_INSTALL="$HAS_SUDO apt-get install -y -qq"
        CHECK_CMD="dpkg -s"; libs="libgl-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev libcurl4-openssl-dev"
    elif   command -v dnf &>/dev/null; then
        PKG_MGR="dnf"; PKG_UPDATE="$HAS_SUDO dnf check-update -q"; PKG_INSTALL="$HAS_SUDO dnf install -y -q"
        CHECK_CMD="rpm -q"; libs="libglvnd-devel libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel libXext-devel libcurl-devel"
    elif   command -v yum &>/dev/null; then
        PKG_MGR="yum"; PKG_UPDATE="$HAS_SUDO yum check-update -q"; PKG_INSTALL="$HAS_SUDO yum install -y -q"
        CHECK_CMD="rpm -q"; libs="libglvnd-devel libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel libXext-devel libcurl-devel"
    elif   command -v pacman &>/dev/null; then
        PKG_MGR="pacman"; PKG_UPDATE=""; PKG_INSTALL="$HAS_SUDO pacman -S --noconfirm"
        CHECK_CMD="pacman -Qi"; libs="libglvnd libx11 libxrandr libxinerama libxcursor libxi libxext curl"
    elif   command -v zypper &>/dev/null; then
        PKG_MGR="zypper"; PKG_UPDATE="$HAS_SUDO zypper refresh -q"; PKG_INSTALL="$HAS_SUDO zypper install -y"
        CHECK_CMD="rpm -q"; libs="libglvnd-devel libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel libXext-devel libcurl-devel"
    elif   command -v apk &>/dev/null; then
        PKG_MGR="apk"; PKG_UPDATE=""; PKG_INSTALL="$HAS_SUDO apk add"
        CHECK_CMD="apk info -e"; libs="mesa-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev curl-dev"
    else
        echo -e "  ${YELLOW}⚠ 未检测到支持的包管理器${NC}"
        echo -e "  ${YELLOW}  请手动安装依赖后重新运行构建${NC}"
        return
    fi

    echo "  包管理器: $PKG_MGR ($([ -n "$HAS_SUDO" ] && echo "sudo 可用" || echo "无 sudo"))"

    # 检查缺失的包
    for pkg in $libs; do
        $CHECK_CMD "$pkg" &>/dev/null || missing="$missing $pkg"
    done

    if [ -n "$missing" ]; then
        echo "  安装缺失的系统库:$missing"
        [ -n "$PKG_UPDATE" ] && eval "$PKG_UPDATE" 2>/dev/null || true
        if eval "$PKG_INSTALL $missing" 2>/dev/null; then
            echo "  ${GREEN}✓ 系统库安装完成${NC}"
        else
            echo -e "  ${YELLOW}⚠ 自动安装失败（可能缺少权限），请手动安装:${NC}"
            echo -e "  ${YELLOW}  $PKG_MGR: $missing${NC}"
        fi
    else
        echo "  ${GREEN}✓ 系统库已就绪${NC}"
    fi
}

_check_system_libs

mkdir -p "$BUILD_DIR" "$DEPS_DIR"

# ============================================================
# 步骤 1: 准备头文件 + 补充 GLFW 配置
# ============================================================
echo ""
echo -e "${GREEN}[1/5] 准备系统头文件...${NC}"

# 第 1 次运行下载头文件
if [ ! -d "$X11_INC/X11" ]; then
    echo "  首次运行，下载 X11 头文件..."
    bash "$PROJECT_DIR/setup_headers.sh"
fi

# 建立符号链接
mkdir -p "$DEPS_DIR/include"
for subdir in X11 GL KHR xcb; do
    if [ ! -L "$DEPS_DIR/include/$subdir" ] && [ -d "$X11_INC/$subdir" ]; then
        ln -sf "$X11_INC/$subdir" "$DEPS_DIR/include/$subdir"
    fi
done

# ---- 自动生成 glfw_config.h ----
GLFW_SRC="$DEPS_DIR/glfw/src"
GLFW_CONFIG="$GLFW_SRC/glfw_config.h"
if [ ! -f "$GLFW_CONFIG" ]; then
    # GLFW 还没克隆，先跳过，步骤 2 会处理
    :
fi

echo "  头文件就绪"

# ============================================================
# 步骤 2: 编译 GLFW
# ============================================================
echo ""
echo -e "${GREEN}[2/5] 编译 GLFW...${NC}"

GLFW_DIR="$DEPS_DIR/glfw"
if [ ! -d "$GLFW_DIR" ]; then
    echo "  克隆 GLFW 3.4..."
    git clone --depth 1 --branch 3.4 https://github.com/glfw/glfw.git "$GLFW_DIR" 2>&1 | tail -1
fi

# 确保 glfw_config.h 存在（GLFW 3.4 需要）
GLFW_SRC="$GLFW_DIR/src"
GLFW_CONFIG="$GLFW_SRC/glfw_config.h"
if [ ! -f "$GLFW_CONFIG" ]; then
    echo "  生成 glfw_config.h..."
    cat > "$GLFW_CONFIG" << 'EOF'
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
fi

# 增量编译 GLFW
if [ ! -f "$BUILD_DIR/libglfw3.a" ]; then
    echo "  编译 GLFW 源文件..."

    GLFW_SOURCES=(
        context.c init.c input.c monitor.c platform.c vulkan.c window.c
        egl_context.c osmesa_context.c null_joystick.c null_monitor.c
        null_init.c null_window.c
        x11_init.c x11_monitor.c x11_window.c x11_platform.c xkb_unicode.c
        glx_context.c linux_joystick.c posix_module.c
        posix_time.c posix_thread.c posix_poll.c
    )

    GLFW_CFLAGS="-D_GLFW_USE_CONFIG_H -D_GNU_SOURCE"

    OBJ_FILES=""
    for src in "${GLFW_SOURCES[@]}"; do
        obj="$BUILD_DIR/glfw_$(basename "$src" .c).o"
        obj="${obj%.m}.o"
        if [ -f "$GLFW_SRC/$src" ]; then
            gcc -c "$GLFW_SRC/$src" -o "$obj" \
                -I"$GLFW_DIR/include" -I"$GLFW_SRC" \
                -I"$DEPS_DIR/include" \
                $GLFW_CFLAGS -std=c99 -O2 -Wall -Wno-deprecated \
                -Wno-implicit-function-declaration -Wno-unused-function \
                -Wno-unused-parameter
            OBJ_FILES="$OBJ_FILES $obj"
        fi
    done

    ar rcs "$BUILD_DIR/libglfw3.a" $OBJ_FILES
    echo "  GLFW 编译完成 → $BUILD_DIR/libglfw3.a"
else
    echo "  GLFW 已缓存，跳过"
fi

# ============================================================
# 步骤 3: 编译 Dear ImGui
# ============================================================
echo ""
echo -e "${GREEN}[3/5] 编译 Dear ImGui...${NC}"

IMGUI_DIR="$DEPS_DIR/imgui"
if [ ! -d "$IMGUI_DIR" ]; then
    echo "  克隆 Dear ImGui (docking)..."
    git clone --depth 1 --branch docking https://github.com/ocornut/imgui.git "$IMGUI_DIR" 2>&1 | tail -1
fi

if [ ! -f "$BUILD_DIR/imgui.o" ]; then
    echo "  编译 Dear ImGui 核心..."

    for src in imgui.cpp imgui_draw.cpp imgui_widgets.cpp imgui_tables.cpp imgui_demo.cpp; do
        obj="$BUILD_DIR/$(basename "$src" .cpp).o"
        g++ -c "$IMGUI_DIR/$src" -o "$obj" \
            -I"$IMGUI_DIR" -I"$DEPS_DIR/include" \
            -std=c++17 -O2
    done

    g++ -c "$IMGUI_DIR/backends/imgui_impl_glfw.cpp" \
        -o "$BUILD_DIR/imgui_impl_glfw.o" \
        -I"$IMGUI_DIR" -I"$IMGUI_DIR/backends" \
        -I"$GLFW_DIR/include" -I"$DEPS_DIR/include" \
        -std=c++17 -O2

    g++ -c "$IMGUI_DIR/backends/imgui_impl_opengl3.cpp" \
        -o "$BUILD_DIR/imgui_impl_opengl3.o" \
        -I"$IMGUI_DIR" -I"$IMGUI_DIR/backends" \
        -I"$DEPS_DIR/include" \
        -std=c++17 -O2

    echo "  Dear ImGui 编译完成"
else
    echo "  Dear ImGui 已缓存，跳过"
fi

# ============================================================
# 步骤 4: 编译 mazc 编译器后端
# ============================================================
echo ""
echo -e "${GREEN}[4/5] 编译 mazc 编译器后端...${NC}"

if [ ! -f "$BUILD_DIR/mazc.o" ]; then
    gcc -c "$PROJECT_DIR/mazc.c" -o "$BUILD_DIR/mazc.o" \
        -DMAZC_AS_LIBRARY \
        -std=c99 -O2 -Wall -Wno-unused-function \
        -D_GNU_SOURCE
    echo "  mazc 编译完成"
else
    echo "  mazc 已缓存，跳过"
fi

# ============================================================
# 步骤 5: 链接
# ============================================================
echo ""
echo -e "${GREEN}[5/5] 链接 mazc GUI...${NC}"

# 自动补丁：如果 mazc_gui.cpp 缺少 #include <GL/gl.h>，则注入
GUI_CPP="$PROJECT_DIR/mazc_gui.cpp"
if ! grep -F '<GL/gl.h>' "$GUI_CPP" >/dev/null 2>&1; then
    echo "  自动补丁: 注入 #include <GL/gl.h>"
    sed -i '/^#include <GLFW\/glfw3.h>/a #include <GL/gl.h>' "$GUI_CPP"
fi

PLATFORM_LIBS="-lX11 -lXrandr -lXinerama -lXcursor -lXi -lXext -lpthread -ldl"

g++ -o "$BUILD_DIR/mazc_gui" \
    "$GUI_CPP" \
    "$BUILD_DIR/mazc.o" \
    "$BUILD_DIR/imgui.o" \
    "$BUILD_DIR/imgui_draw.o" \
    "$BUILD_DIR/imgui_widgets.o" \
    "$BUILD_DIR/imgui_tables.o" \
    "$BUILD_DIR/imgui_demo.o" \
    "$BUILD_DIR/imgui_impl_glfw.o" \
    "$BUILD_DIR/imgui_impl_opengl3.o" \
    "$BUILD_DIR/libglfw3.a" \
    -I"$IMGUI_DIR" -I"$IMGUI_DIR/backends" \
    -I"$GLFW_DIR/include" -I"$DEPS_DIR/include" \
    -I"$PROJECT_DIR" \
    -std=c++17 -O2 \
    -lGL $PLATFORM_LIBS -lm -lcurl

BIN_SIZE=$(du -h "$BUILD_DIR/mazc_gui" | cut -f1)

echo ""
echo "=============================================="
echo -e "  ${GREEN}构建成功！${NC}"
echo "  可执行文件: $BUILD_DIR/mazc_gui"
echo "  文件大小:   $BIN_SIZE"
echo "=============================================="