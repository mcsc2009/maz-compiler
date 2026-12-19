#!/bin/bash
# setup_headers.sh - 下载 X11 和 OpenGL 开发头文件（优化版）
# 改进: 去掉 set -e、增加重试/回退、补全所有缺失头文件、自动校验 HTML 污染

DEST="/tmp/x11headers/usr/include"
mkdir -p "$DEST/X11" "$DEST/GL" "$DEST/KHR" "$DEST/xcb" "$DEST/X11/Xcursor" "$DEST/X11/extensions"

# ---- 工具函数 ----
# 带重试 + 校验的下载（拒绝 HTML 页面）
_curl_retry() {
    local url="$1" out="$2" attempt max_attempts=3
    for ((attempt=1; attempt<=max_attempts; attempt++)); do
        curl -sL --connect-timeout 15 --retry 2 "$url" -o "$out" 2>/dev/null
        if [ -f "$out" ] && [ -s "$out" ]; then
            if head -1 "$out" 2>/dev/null | grep -qi "<!DOCTYPE\|<html"; then
                rm -f "$out"
                return 1
            fi
            return 0
        fi
        sleep 1
    done
    return 1
}

_wget_dpkg() {
    local url="$1" name="$2" deb="/tmp/${name}.deb" tmpdir="/tmp/${name}_extract"
    wget -q --timeout=15 "$url" -O "$deb" 2>/dev/null || { rm -f "$deb"; return 1; }

    # 优先使用 dpkg，不可用时用 ar+tar 回退
    if command -v dpkg &>/dev/null; then
        dpkg -x "$deb" /tmp/x11headers 2>/dev/null && { rm -f "$deb"; return 0; }
    fi

    # 回退: ar 解压 .deb (ar 来自 binutils，几乎所有 Linux 都有)
    if command -v ar &>/dev/null && command -v tar &>/dev/null; then
        mkdir -p "$tmpdir"
        (
            cd "$tmpdir" || exit 1
            ar x "$deb" data.tar.xz data.tar.gz data.tar.zst 2>/dev/null
            for data in data.tar.xz data.tar.gz data.tar.zst; do
                if [ -f "$data" ]; then
                    tar xf "$data" -C /tmp/x11headers 2>/dev/null && break
                fi
            done
        )
        rm -rf "$tmpdir" "$deb"
        # 如果解出了东西就算成功
        [ -d /tmp/x11headers/usr/include ] && return 0
    fi

    rm -f "$deb"
    return 1
}

# 校验下载结果，失败则生成内联存根
_fetch_or_stub() {
    local url="$1" out="$2" stub_func="$3"
    if _curl_retry "$url" "$out"; then
        echo "  ✓ $(basename "$out")"
    else
        echo "  ⚠ $(basename "$out") 下载失败，生成存根 →"
        eval "$stub_func"
    fi
}

_check() { [ -f "$1" ] && [ -s "$1" ]; }

echo "=============================================="
echo "  mazc 编译器 - 头文件准备脚本"
echo "=============================================="

# ============================================================
# 阶段 1: OpenGL 核心头文件 (GitHub, 稳定可靠)
# ============================================================
echo ""
echo "[1/4] OpenGL 核心头文件..."

_curl_retry "https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/api/GL/glcorearb.h" \
    "$DEST/GL/glcorearb.h" && echo "  ✓ glcorearb.h" || echo "  ✗ glcorearb.h 失败"

_curl_retry "https://raw.githubusercontent.com/KhronosGroup/EGL-Registry/main/api/KHR/khrplatform.h" \
    "$DEST/KHR/khrplatform.h" && echo "  ✓ khrplatform.h" || echo "  ✗ khrplatform.h 失败"

# gl.h 包装 — 修复 GL_GLEXT_PROTOTYPES 定义顺序 bug
cat > "$DEST/GL/gl.h" << 'EOF'
#ifndef __gl_h_
#define __gl_h_

#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#endif
#include <GL/glcorearb.h>

#endif
EOF
echo "  ✓ gl.h (包装器, GL_GLEXT_PROTOTYPES 置前)"

# ============================================================
# 阶段 2: 从 Ubuntu .deb 包提取 X11 头文件
# ============================================================
echo ""
echo "[2/4] 从 Ubuntu 22.04 包提取 X11 头文件..."

declare -A DEB_PACKAGES=(
    ["libx11-dev"]="http://archive.ubuntu.com/ubuntu/pool/main/libx/libx11/libx11-dev_1.7.5-1ubuntu0.3_amd64.deb"
    ["libxrandr-dev"]="http://archive.ubuntu.com/ubuntu/pool/main/libx/libxrandr/libxrandr-dev_1.5.2-1build1_amd64.deb"
    ["libxinerama-dev"]="http://archive.ubuntu.com/ubuntu/pool/main/libx/libxinerama/libxinerama-dev_1.1.4-3_amd64.deb"
    ["libxi-dev"]="http://archive.ubuntu.com/ubuntu/pool/main/libx/libxi/libxi-dev_1.8-1build1_amd64.deb"
    ["libxext-dev"]="http://archive.ubuntu.com/ubuntu/pool/main/libx/libxext/libxext-dev_1.3.4-1build1_amd64.deb"
    ["libxrender-dev"]="http://archive.ubuntu.com/ubuntu/pool/main/libx/libxrender/libxrender-dev_0.9.10-1build4_amd64.deb"
    ["libxfixes-dev"]="http://archive.ubuntu.com/ubuntu/pool/main/libx/libxfixes/libxfixes-dev_6.0.0-1_amd64.deb"
    ["libglvnd-dev"]="http://archive.ubuntu.com/ubuntu/pool/main/libg/libglvnd/libglvnd-dev_1.4.0-1_amd64.deb"
)

for pkg in "${!DEB_PACKAGES[@]}"; do
    if _wget_dpkg "${DEB_PACKAGES[$pkg]}" "$pkg"; then
        echo "  ✓ $pkg"
    else
        echo "  ⚠ $pkg 下载失败 (可能非关键包)"
    fi
done

# ============================================================
# 阶段 3: 从 GitLab/xorgproto 补全所有缺失的协议头文件
# ============================================================
echo ""
echo "[3/4] 补全 xorgproto 协议头文件..."

XORG_BASE="https://gitlab.freedesktop.org/xorg/proto/xorgproto/-/raw/master/include/X11"
XEXT_BASE="$XORG_BASE/extensions"

# ---- X11 核心头文件 (从 .deb 包可能缺失) ----
X11_HEADERS=(
    "X.h" "Xdefs.h" "Xproto.h" "Xprotostr.h" "Xosdefs.h" "Xfuncs.h"
    "Xmd.h" "Xalloca.h" "Xthreads.h" "Xw32defs.h" "ap_keysym.h"
    "keysymdef.h" "keysym.h" "Xfuncproto.h" "Xatom.h"
)

for h in "${X11_HEADERS[@]}"; do
    if _check "$DEST/X11/$h"; then
        continue  # 已存在（来自 .deb）
    fi
    _fetch_or_stub "$XORG_BASE/$h" "$DEST/X11/$h" "_stub_X11_$h"
done

# Xpoll.h — 特殊处理：GitLab 常返回 HTML
if ! _check "$DEST/X11/Xpoll.h"; then
    if ! _curl_retry "$XORG_BASE/Xpoll.h" "$DEST/X11/Xpoll.h"; then
        cat > "$DEST/X11/Xpoll.h" << 'EOF'
#ifndef _XPOLL_H_
#define _XPOLL_H_
#include <sys/poll.h>
#include <sys/select.h>
#ifndef USE_POLL
#include <sys/select.h>
#endif
typedef struct { long fds_bits[1024/(8*sizeof(long))]; } xfd_set;
#endif
EOF
        echo "  ⚠ Xpoll.h → 存根"
    fi
fi

# Xos.h — 可能不存在，生成存根
if ! _check "$DEST/X11/Xos.h"; then
    cat > "$DEST/X11/Xos.h" << 'EOF'
#ifndef _XOS_H_
#define _XOS_H_
#include <X11/Xosdefs.h>
#include <X11/Xfuncproto.h>
#endif
EOF
    echo "  ⚠ Xos.h → 存根"
fi

# ---- extensions/ 协议头文件 (GLFW 编译链需要) ----
EXT_HEADERS=(
    "randr.h" "randrproto.h" "render.h" "renderproto.h"
    "xf86vmode.h" "xf86vmproto.h"
    "XKB.h" "XKBstr.h" "XKBproto.h" "XKBgeom.h"
    "dpmsconst.h" "dpmsproto.h"
    "XInput.h" "XI.h" "XIproto.h" "XI2.h"
    "xfixeswire.h" "ge.h" "geproto.h"
    "shapeconst.h" "syncconst.h" "shape.h" "sync.h"
)

for h in "${EXT_HEADERS[@]}"; do
    if _check "$DEST/X11/extensions/$h"; then
        continue
    fi
    _fetch_or_stub "$XEXT_BASE/$h" "$DEST/X11/extensions/$h" "_stub_ext_${h%.h}"
done

# ---- 为 GitLab 常返回 HTML 的扩展头文件补充存根 ----
_stub_ext_shape() {
    cat > "$DEST/X11/extensions/shape.h" << 'EOF'
#ifndef _SHAPE_H_
#define _SHAPE_H_
#include <X11/Xfuncproto.h>
#include <X11/extensions/shapeconst.h>
typedef unsigned long ShapeKind;
#endif
EOF
}

_stub_ext_sync() {
    cat > "$DEST/X11/extensions/sync.h" << 'EOF'
#ifndef _SYNC_H_
#define _SYNC_H_
#include <X11/Xfuncproto.h>
#include <X11/extensions/syncconst.h>
#endif
EOF
}

_stub_ext_xf86vmode() {
    cat > "$DEST/X11/extensions/xf86vmode.h" << 'EOF'
#ifndef _XF86VIDMODE_H_
#define _XF86VIDMODE_H_
#include <X11/Xfuncproto.h>
#include <X11/extensions/xf86vmproto.h>
typedef struct {
    unsigned short hdisplay,hsyncstart,hsyncend,htotal;
    unsigned short vdisplay,vsyncstart,vsyncend,vtotal;
    unsigned int flags; int privsize;
} XF86VidModeModeLine;
typedef struct {
    int dotclock;
    unsigned short hdisplay,hsyncstart,hsyncend,htotal;
    unsigned short hdisplay2,hsyncstart2,hsyncend2,htotal2;
    unsigned short vdisplay,vsyncstart,vsyncend,vtotal;
    unsigned int flags; int privsize;
} XF86VidModeModeInfo;
#endif
EOF
}

# 对前面可能失败的 shape/sync/xf86vmode 重新检查
if ! _check "$DEST/X11/extensions/shape.h"; then _stub_ext_shape; echo "  ⚠ shape.h → 存根"; fi
if ! _check "$DEST/X11/extensions/sync.h"; then _stub_ext_sync; echo "  ⚠ sync.h → 存根"; fi
if ! _check "$DEST/X11/extensions/xf86vmode.h"; then _stub_ext_xf86vmode; echo "  ⚠ xf86vmode.h → 存根"; fi

# ============================================================
# 阶段 4: GLX / XCB / Xcursor / Xlib-xcb
# ============================================================
echo ""
echo "[4/4] GLX / XCB / Xcursor / Xlib-xcb 头文件..."

# glx.h, glxext.h (Mesa)
for h in glx.h glxext.h; do
    if _check "$DEST/GL/$h"; then continue; fi
    _fetch_or_stub "https://gitlab.freedesktop.org/mesa/mesa/-/raw/main/include/GL/$h" \
        "$DEST/GL/$h" "_stub_gl_$h"
done

# xcb
for h in xcb.h xcbext.h; do
    if _check "$DEST/xcb/$h"; then continue; fi
    _fetch_or_stub "https://gitlab.freedesktop.org/xorg/lib/libxcb/-/raw/master/src/$h" \
        "$DEST/xcb/$h" "_stub_xcb_$h"
done

# Xlib-xcb.h
cat > "$DEST/X11/Xlib-xcb.h" << 'EOF'
#ifndef _XLIB_XCB_H_
#define _XLIB_XCB_H_
#include <X11/Xlib.h>
#include <xcb/xcb.h>
xcb_connection_t *XGetXCBConnection(Display *dpy);
void XSetEventQueueOwner(Display *dpy, int owner);
#endif
EOF
echo "  ✓ Xlib-xcb.h"

# Xcursor.h — GitLab 大概率返回 HTML，使用存根
if ! _check "$DEST/X11/Xcursor/Xcursor.h"; then
    if ! _curl_retry "https://gitlab.freedesktop.org/xorg/lib/libXcursor/-/raw/master/include/X11/Xcursor/Xcursor.h" \
        "$DEST/X11/Xcursor/Xcursor.h"; then
        cat > "$DEST/X11/Xcursor/Xcursor.h" << 'EOF'
#ifndef _XCURSOR_H_
#define _XCURSOR_H_
#include <stdio.h>
#include <X11/Xlib.h>
#include <X11/Xfuncproto.h>
typedef int XcursorDim;
typedef unsigned long XcursorPixel;
typedef struct _XcursorImage {
    XcursorDim size,width,height,xhot,yhot;
    XcursorPixel *pixels;
} XcursorImage;
typedef struct _XcursorImages {
    int nimage;
    XcursorImage **images;
    char *name;
} XcursorImages;
typedef struct _XcursorCursors {
    Display *dpy;
    int ref;
    Cursor *cursors;
    int ncursor;
} XcursorCursors;
XcursorImage *XcursorImageCreate(int,int);
void XcursorImageDestroy(XcursorImage*);
XcursorImages *XcursorImagesCreate(int);
void XcursorImagesDestroy(XcursorImages*);
XcursorImages *XcursorXcFileLoadImages(FILE*,int);
XcursorCursors *XcursorCursorsCreate(Display*,int);
void XcursorCursorsDestroy(XcursorCursors*);
Cursor XcursorImageLoadCursor(Display*,const XcursorImage*);
#endif
EOF
        echo "  ⚠ Xcursor.h → 存根"
    fi
fi

# 清理临时文件
rm -f /tmp/_x*.deb /tmp/_glv.deb

# ============================================================
# 汇总
# ============================================================
echo ""
echo "=============================================="
echo "  头文件准备完成"
echo "  X11:        $(find "$DEST/X11" -name '*.h' | wc -l) 个文件"
echo "  GL:         $(find "$DEST/GL" -name '*.h' | wc -l) 个文件"
echo "  extensions: $(find "$DEST/X11/extensions" -name '*.h' | wc -l) 个文件"
echo "  xcb:        $(find "$DEST/xcb" -name '*.h' | wc -l) 个文件"
echo "=============================================="