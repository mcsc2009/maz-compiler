@echo off
chcp 65001 >nul
REM build_windows.bat - Windows 一键构建 mazc GUI
REM 依赖：MSYS2 的 UCRT64 或 MINGW64 工具链（提供 gcc/g++/ar）
REM 用法：双击本文件，或在 cmd 中执行 build_windows.bat

setlocal EnableDelayedExpansion
cd /d "%~dp0"

echo ==============================================
echo   mazc GUI 编译器 - Windows 一键构建
echo ==============================================
echo.

REM ---- 1. 定位 MSYS2 工具链 ----
set "MSYS_ROOT=C:\msys64"
set "PREFIX_BIN=ucrt64\bin"

if not exist "%MSYS_ROOT%\%PREFIX_BIN%\g++.exe" (
    if exist "%MSYS_ROOT%\mingw64\bin\g++.exe" (
        set "PREFIX_BIN=mingw64\bin"
    ) else (
        echo [错误] 未找到 MSYS2 的 g++。
        echo 请先安装 MSYS2 及工具链：
        echo   pacman -S mingw-w64-ucrt-x86_64-gcc
        echo 或把 gcc/g++/ar 所在目录加入 PATH 后重试。
        pause
        exit /b 1
    )
)

set "TOOLCHAIN=%MSYS_ROOT%\%PREFIX_BIN%"
set "PATH=%TOOLCHAIN%;%PATH%"
echo 使用工具链: %TOOLCHAIN%

REM ---- 2. 优先用 MSYS2 的 bash 运行构建脚本 ----
if exist "%MSYS_ROOT%\usr\bin\bash.exe" (
    echo 通过 MSYS2 bash 执行 build_msys2.sh ...
    "%MSYS_ROOT%\usr\bin\bash.exe" -lc "cd '%CD:\=/%'; bash build_msys2.sh"
    goto :done
)

REM ---- 3. 回退：无 bash 时直接用 cmd + gcc/g++ 编译 ----
echo 未找到 MSYS2 bash，使用 cmd 直接编译...
if not exist build mkdir build

set "CC=gcc"
set "CXX=g++"
set "AR=ar"
set "GLFW=deps\glfw"
set "IMGUI=deps\imgui"

echo [1/4] 编译 GLFW ...
set "GLFW_SRC=context.c init.c input.c monitor.c platform.c vulkan.c window.c wgl_context.c egl_context.c osmesa_context.c null_joystick.c null_monitor.c null_init.c null_window.c win32_init.c win32_joystick.c win32_module.c win32_monitor.c win32_thread.c win32_time.c win32_window.c"
set "OBJS="
for %%f in (%GLFW_SRC%) do (
    if not exist "build\glfw_%%~nf.o" (
        %CC% -c "%GLFW%\src\%%f" -o "build\glfw_%%~nf.o" -I"%GLFW%\include" -I"%GLFW%\src" -std=c99 -O2 -D_GLFW_USE_CONFIG_H
    )
    set "OBJS=!OBJS! build\glfw_%%~nf.o"
)
%AR% rcs build\libglfw3.a %OBJS%

echo [2/4] 编译 Dear ImGui ...
for %%f in (imgui.cpp imgui_draw.cpp imgui_widgets.cpp imgui_tables.cpp imgui_demo.cpp) do (
    if not exist "build\imgui_%%~nf.o" %CXX% -c "%IMGUI%\%%f" -o "build\imgui_%%~nf.o" -I"%IMGUI%" -std=c++17 -O2
)
if not exist "build\imgui_imgui_impl_glfw.o" %CXX% -c "%IMGUI%\backends\imgui_impl_glfw.cpp" -o "build\imgui_imgui_impl_glfw.o" -I"%IMGUI%" -I"%IMGUI%\backends" -I"%GLFW%\include" -std=c++17 -O2
if not exist "build\imgui_imgui_impl_opengl3.o" %CXX% -c "%IMGUI%\backends\imgui_impl_opengl3.cpp" -o "build\imgui_imgui_impl_opengl3.o" -I"%IMGUI%" -I"%IMGUI%\backends" -std=c++17 -O2

echo [3/4] 编译 mazc 后端 ...
if not exist "build\mazc.o" %CC% -c mazc.c -o build\mazc.o -DMAZC_AS_LIBRARY -std=c99 -O2

echo [4/4] 链接 mazc_gui.exe ...
%CXX% -o build\mazc_gui.exe mazc_gui.cpp build\mazc.o build\imgui_*.o build\libglfw3.a -I"%IMGUI%" -I"%IMGUI%\backends" -I"%GLFW%\include" -I. -std=c++17 -O2 -lopengl32 -lgdi32 -luser32 -lkernel32 -lws2_32 -lmsimg32 -lwinmm -lm

:done
echo.
echo ==============================================
echo   构建结束。可执行文件: build\mazc_gui.exe
echo ==============================================
pause
