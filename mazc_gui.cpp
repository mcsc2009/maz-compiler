/*
 * mazc_gui.cpp - maz 编译器 Dear ImGui 图形界面 (C++17)
 *
 * 功能:
 *   - 源代码编辑器
 *   - 文件浏览器
 *   - 编译选项配置面板
 *   - 编译输出实时显示
 *   - 文件管理（新建/打开/保存/另存为）
 *   - 多编译模式（IR / 目标文件 / 可执行文件 / C代码）
 *
 * 编译依赖:
 *   - Dear ImGui (docking branch)
 *   - GLFW 3.x
 *   - OpenGL 3.x
 *   - mazc.o (C 编译器后端)
 */

#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "imgui_internal.h"
#include "mazc_gui_api.h"

#include <GLFW/glfw3.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <algorithm>
#include "maz_portable.h"
#include "maz_icon_rgba.h"
#include <sys/stat.h>
#include <dirent.h>

/* ========== 常量 ========== */
static constexpr size_t MAX_SOURCE_SIZE = 512 * 1024;  /* 512KB */
static constexpr int MAX_PATH_LEN = 512;
static constexpr const char *APP_TITLE = "maz 编译器 IDE";

/* ========== 字体加载 ========== */
/*
 * 加载内置中文字体（deps/fonts/maz_cn.ttf，覆盖 GB2312 常用汉字）。
 * 关键：中文字体（Droid Sans Fallback）不含 ASCII 字母数字字形，
 * 因此先加载 ImGui 默认字体作为主字体（含 ASCII），再用 MergeMode 把
 * 中文字体的 CJK 字形合并进主字体。这样 ASCII 与中文都有字形，
 * 避免直接用中文字体替换默认字体导致缺字形崩溃。
 * 字体从 exe 所在目录出发查找，兼顾「双击运行」与「命令行运行」两种场景。
 */
static std::string gui_exe_dir() {
    /* 统一复用跨平台兼容层的实现（Windows: GetModuleFileNameA / Linux: /proc/self/exe） */
    char buf[MAX_PATH_LEN] = {0};
    maz_exe_dir(buf, sizeof(buf));
    return std::string(buf);
}

static void load_gui_font(ImGuiIO &io) {
    /* 1) 主字体：ImGui 默认字体（不传 config，避免 1.93 的启发式断言），
     *    保证 ASCII / 数字 / 图标显示正常。 */
    io.Fonts->AddFontDefault();

    /* 2) 用 MergeMode 把中文字体的 CJK 字形合并进主字体。
     *    不指定 SizePixels（继承默认字体），避免 ImplicitRefSize 断言。 */
    std::string dir = gui_exe_dir();
    std::string paths[] = {
        dir + "/deps/fonts/maz_cn.ttf",
        dir + "/maz_cn.ttf",
        dir + "/../deps/fonts/maz_cn.ttf",
        std::string("deps/fonts/maz_cn.ttf"),
        std::string("maz_cn.ttf"),
    };
    ImFontConfig cn_cfg;
    cn_cfg.MergeMode = true;       /* 合并到默认字体，而非替换 */
    cn_cfg.PixelSnapH = true;
    for (const std::string &p : paths) {
        /* 必须先检查文件存在：AddFontFromFileTTF 加载失败会直接 assert 崩溃 */
        FILE *f = fopen(p.c_str(), "rb");
        if (!f) continue;
        fclose(f);
        /* size_pixels=0 -> 继承默认字体 size，避免 size 冲突断言 */
        io.Fonts->AddFontFromFileTTF(p.c_str(), 0.0f, &cn_cfg);
        return;
    }
}

/* ========== 编译模式名称 ========== */
/* 0=原生(直译后端, 主力) 1=WASM(直译后端) 2=LLVM IR 3=目标文件 4=EXE(C备选) 5=C代码 */
static const char *kCompileModeNames[] = {
    "原生机器码 (ELF/.exe) [主力]",
    "WebAssembly (.wasm) [主力]",
    "LLVM IR (.ll) [需 clang]",
    "目标文件 (.o) [需 clang]",
    "可执行文件 (C 工具链) [备选]",
    "C 代码 (.c)"
};

/* ========== 文件项 ========== */
struct FileEntry {
    std::string name;
    bool is_dir;
};

/* ========== 应用状态 ========== */
struct AppState {
    /* 编辑器 */
    char source[MAX_SOURCE_SIZE] = {};
    size_t source_len = 0;
    char file_path[MAX_PATH_LEN] = {};
    bool modified = false;

    /* 编译选项 */
    int compile_mode = 0;  /* 0=原生(主力) 1=WASM(主力) 2=IR 3=OBJ 4=EXE(C备选) 5=C */
    bool debug_enabled = false;
    int opt_level = 1;
    char target[64] = {};
    /* M2S12: 与 CLI 同源的信任/诊断选项, GUI 不再是"只能回退 C"的旁路 */
    bool allow_runtime = false;
    bool trust_me = false;
    bool diag_json = false;
    char output_path[MAX_PATH_LEN] = {};

    /* 编译输出 */
    char build_output[MAX_SOURCE_SIZE] = {};
    bool last_build_ok = false;

    /* 状态栏 */
    char status_msg[256] = {};
    double status_time = 0;

    /* 文件对话框 */
    char file_dialog_buf[MAX_PATH_LEN] = {};
    bool file_dialog_open = false;
    int file_dialog_mode = 0;  /* 1=打开, 2=另存为 */

    /* 文件浏览器 */
    char current_dir[MAX_PATH_LEN] = {};
    std::vector<FileEntry> dir_entries;
    bool dir_loaded = false;

    /* 窗口 */
    GLFWwindow *window = nullptr;
    int window_width = 1280;
    int window_height = 800;
};

static AppState g_app;

/* ========== 状态栏 ========== */
static void set_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_app.status_msg, sizeof(g_app.status_msg), fmt, ap);
    va_end(ap);
    g_app.status_time = glfwGetTime();
}

/* ========== 文件浏览器 ========== */
static void load_directory(const char *path) {
    g_app.dir_entries.clear();
    if (!path || !path[0]) {
        strncpy(g_app.current_dir, ".", MAX_PATH_LEN - 1);
    } else {
        strncpy(g_app.current_dir, path, MAX_PATH_LEN - 1);
    }
    g_app.current_dir[MAX_PATH_LEN - 1] = '\0';

    DIR *dir = opendir(g_app.current_dir);
    if (!dir) {
        g_app.dir_loaded = true;
        return;
    }

    /* 父目录 */
    if (strcmp(g_app.current_dir, "/") != 0) {
        g_app.dir_entries.push_back({"..", true});
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (strcmp(entry->d_name, ".") == 0) continue;

        /* 显示所有文件与目录：不再按扩展名过滤，也不再跳过隐藏文件 */
        /* 用 stat 判断是否为目录（MinGW 的 dirent 无 d_type/DT_DIR） */
        bool is_dir = false;
        {
            char full[MAX_PATH_LEN];
            snprintf(full, sizeof(full), "%s%c%s", g_app.current_dir, MAZ_PATH_SEP, entry->d_name);
            struct stat st;
            if (stat(full, &st) == 0) is_dir = S_ISDIR(st.st_mode);
        }
        g_app.dir_entries.push_back({entry->d_name, is_dir});
    }
    closedir(dir);

    std::sort(g_app.dir_entries.begin(), g_app.dir_entries.end(),
        [](const FileEntry &a, const FileEntry &b) {
            if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
            return a.name < b.name;
        });

    g_app.dir_loaded = true;
}

/* ========== 文件操作 ========== */
static void file_new() {
    g_app.source[0] = '\0';
    g_app.source_len = 0;
    g_app.file_path[0] = '\0';
    g_app.modified = false;
    set_status("新建文件");
}

static bool file_open(const char *path) {
    long size;
    char *content = mazc_gui_read_file(path, &size);
    if (!content) {
        set_status("编译器小姐[E3001]: 无法打开 %s (翻遍了抽屉也没有)", path);
        return false;
    }
    if (size >= (long)MAX_SOURCE_SIZE) {
        set_status("编译器小姐[E3009]: 文件太大了 (超过 %zu KB), 编译器小姐撑着了", MAX_SOURCE_SIZE / 1024);
        free(content);
        return false;
    }
    memcpy(g_app.source, content, size);
    g_app.source[size] = '\0';
    g_app.source_len = size;
    strncpy(g_app.file_path, path, MAX_PATH_LEN - 1);
    g_app.file_path[MAX_PATH_LEN - 1] = '\0';
    g_app.modified = false;
    free(content);
    set_status("已打开: %s", path);
    return true;
}

static bool file_save() {
    if (g_app.file_path[0] == '\0') return false;
    FILE *f = fopen(g_app.file_path, "w");
    if (!f) {
        set_status("编译器小姐[E3010]: 保存 %s 失败 (磁盘: 你礼貌吗)", g_app.file_path);
        return false;
    }
    fwrite(g_app.source, 1, g_app.source_len, f);
    fclose(f);
    g_app.modified = false;
    set_status("已保存: %s", g_app.file_path);
    return true;
}

static bool file_save_as(const char *path) {
    strncpy(g_app.file_path, path, MAX_PATH_LEN - 1);
    g_app.file_path[MAX_PATH_LEN - 1] = '\0';
    return file_save();
}

/* ========== 编译 ========== */
static void do_build() {
    if (g_app.modified) {
        if (!file_save()) {
            set_status("编译器小姐[E3011]: 编译前请先保存文件 (Ctrl+S 一下, 好吗)");
            return;
        }
    }

    if (g_app.file_path[0] == '\0') {
        maz_temp_path(g_app.file_path, MAX_PATH_LEN, "maz_gui", (int)maz_getpid(), ".txt");
        FILE *f = fopen(g_app.file_path, "w");
        if (!f) {
            set_status("编译器小姐[E3002]: 无法创建临时文件");
            return;
        }
        fwrite(g_app.source, 1, g_app.source_len, f);
        fclose(f);
    }

    char out_path[MAX_PATH_LEN];
    if (g_app.output_path[0]) {
        strncpy(out_path, g_app.output_path, MAX_PATH_LEN - 1);
        out_path[MAX_PATH_LEN - 1] = '\0';
    } else {
        strncpy(out_path, g_app.file_path, MAX_PATH_LEN - 1);
        out_path[MAX_PATH_LEN - 1] = '\0';
        char *dot = strrchr(out_path, '.');
        if (dot) {
            switch (g_app.compile_mode) {
                case 1: strcpy(dot, ".wasm"); break;
                case 2: strcpy(dot, ".ll"); break;
                case 3: strcpy(dot, ".o"); break;
                case 5: strcpy(dot, ".c"); break;
                default: *dot = '\0'; break;
            }
        } else {
            switch (g_app.compile_mode) {
                case 1: strcat(out_path, ".wasm"); break;
                case 2: strcat(out_path, ".ll"); break;
                case 3: strcat(out_path, ".o"); break;
                case 5: strcat(out_path, ".c"); break;
                default: break;
            }
        }
    }

    mazc_gui_free_output();
    g_app.build_output[0] = '\0';

    /* M2S12: GUI 与 CLI 走同一个 maz_cli_main —— 这里只负责把界面选项
     * 翻译成与命令行完全同形的 argv, 不再各自调 compile_file/compile_c_mode。
     * 于是语义检查 (S1)、诊断契约 (S2)、目标分派/产物头兜底 (S3)、
     * 标准库三态 (S9)、WASI 目标 (S11) 在两边逐字一致。 */
    char obuf[32];
    snprintf(obuf, sizeof(obuf), "-O%d", g_app.opt_level);
    const char *av[24];
    int n = 0;
    av[n++] = "mazc";
    switch (g_app.compile_mode) {
        case 2: av[n++] = "-S"; break;              /* LLVM IR (.ll) */
        case 3: av[n++] = "-c"; break;              /* 目标文件 (.o) */
        case 4: av[n++] = "--force-c"; break;       /* C 工具链备选 */
        case 5: av[n++] = "--emit-c-only"; break;   /* 仅导出 C 源码 */
        default: break;                             /* 0/1: 主力直译后端 */
    }
    if (g_app.debug_enabled) av[n++] = "-g";
    av[n++] = obuf;
    /* 模式 1 未显式填 target 时给出 wasm32; 显式 target 一律以用户输入为准 */
    if (g_app.target[0]) { av[n++] = "--target"; av[n++] = g_app.target; }
    else if (g_app.compile_mode == 1) { av[n++] = "--target"; av[n++] = "wasm32"; }
    if (g_app.allow_runtime) av[n++] = "--allow-runtime";
    if (g_app.trust_me)      av[n++] = "--trust-me";
    if (g_app.diag_json)     av[n++] = "--error-format=json";
    av[n++] = g_app.file_path;
    av[n++] = "-o"; av[n++] = out_path;

    int rc = mazc_gui_run_cli(n, av);

    const char *output = mazc_gui_get_output();
    if (output) {
        strncpy(g_app.build_output, output, MAX_SOURCE_SIZE - 1);
        g_app.build_output[MAX_SOURCE_SIZE - 1] = '\0';
    }

    g_app.last_build_ok = (rc == 0);
    if (rc == 0) {
        set_status("编译成功 -> %s", out_path);
    } else {
        set_status("编译失败 (退出码: %d)", rc);
    }
}

/* ========== 菜单栏 ========== */
static void show_menu_bar() {
    if (ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu("文件")) {
            if (ImGui::MenuItem("新建", "Ctrl+N")) file_new();
            if (ImGui::MenuItem("打开文件...", "Ctrl+O")) {
                g_app.file_dialog_open = true;
                g_app.file_dialog_mode = 1;
                g_app.file_dialog_buf[0] = '\0';
            }
            ImGui::Separator();
            if (ImGui::MenuItem("保存", "Ctrl+S", false, g_app.modified)) {
                if (g_app.file_path[0]) file_save();
                else {
                    g_app.file_dialog_open = true;
                    g_app.file_dialog_mode = 2;
                    g_app.file_dialog_buf[0] = '\0';
                }
            }
            if (ImGui::MenuItem("另存为...", "Ctrl+Shift+S")) {
                g_app.file_dialog_open = true;
                g_app.file_dialog_mode = 2;
                strncpy(g_app.file_dialog_buf, g_app.file_path, MAX_PATH_LEN - 1);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("退出", "Alt+F4")) {
                glfwSetWindowShouldClose(g_app.window, GLFW_TRUE);
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("编译")) {
            if (ImGui::MenuItem("编译运行", "F5")) do_build();
            ImGui::Separator();
            if (ImGui::MenuItem("清除输出")) {
                g_app.build_output[0] = '\0';
                mazc_gui_free_output();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("帮助")) {
            if (ImGui::MenuItem("关于 maz 编译器")) {
                set_status("%s", mazc_gui_version());
            }
            ImGui::EndMenu();
        }

        /* 右侧文件信息 */
        const char *fname = g_app.file_path[0] ? g_app.file_path : "未命名";
        char title[512];
        snprintf(title, sizeof(title), "%s%s", fname, g_app.modified ? " *" : "");
        float text_w = ImGui::CalcTextSize(title).x;
        ImGui::SameLine(ImGui::GetWindowWidth() - text_w - 20);
        ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "%s", title);

        ImGui::EndMainMenuBar();
    }
}

/* ========== 工具栏 ========== */
static void show_toolbar() {
    ImGui::Begin("##toolbar", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);

    /* 编译按钮 */
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.65f, 0.28f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.25f, 0.75f, 0.35f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.12f, 0.55f, 0.20f, 1.0f));
    if (ImGui::Button("  编译 (F5)  ")) do_build();
    ImGui::PopStyleColor(3);

    ImGui::SameLine();
    ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
    ImGui::SameLine();

    /* 编译模式 */
    ImGui::SetNextItemWidth(150);
    if (ImGui::Combo("##mode", &g_app.compile_mode, kCompileModeNames, 6)) {
        if (g_app.output_path[0]) {
            char *dot = strrchr(g_app.output_path, '.');
            if (dot) {
                switch (g_app.compile_mode) {
                    case 1: strcpy(dot, ".wasm"); break;
                    case 2: strcpy(dot, ".ll");   break;
                    case 3: strcpy(dot, ".o");    break;
                    case 5: strcpy(dot, ".c");    break;
                    default: *dot = '\0';        break;
                }
            }
        }
    }

    ImGui::SameLine();
    ImGui::Checkbox("调试(-g)", &g_app.debug_enabled);

    ImGui::SameLine();
    ImGui::SetNextItemWidth(50);
    ImGui::SliderInt("-O", &g_app.opt_level, 0, 3, "%d",
                     ImGuiSliderFlags_AlwaysClamp);

    ImGui::SameLine();
    ImGui::SetNextItemWidth(130);
    ImGui::InputTextWithHint("##target", "目标 (--target)", g_app.target, sizeof(g_app.target));

    ImGui::SameLine();
    ImGui::SetNextItemWidth(180);
    ImGui::InputTextWithHint("##output", "输出路径 (-o)", g_app.output_path, sizeof(g_app.output_path));

    /* 第二行: 信任与诊断选项, 与 CLI 标志一一对应 */
    ImGui::Checkbox("--allow-runtime", &g_app.allow_runtime);
    ImGui::SameLine();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("允许 set / let...run 调外部运行时; 默认关闭, 不复用 --trust-me");
    ImGui::Checkbox("--trust-me", &g_app.trust_me);
    ImGui::SameLine();
    ImGui::Checkbox("JSON 诊断", &g_app.diag_json);
    ImGui::SameLine();
    ImGui::TextDisabled("(同一源码 + 同一选项, GUI 与 CLI 产出与报错一致)");

    ImGui::End();
}

/* ========== 源代码编辑器 ========== */
static void show_editor() {
    ImGui::Begin("源代码编辑器", nullptr,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImGuiInputTextFlags flags = ImGuiInputTextFlags_AllowTabInput;

    ImVec2 avail = ImGui::GetContentRegionAvail();

    struct CallbackData {
        size_t *len;
        bool *modified;
    };
    CallbackData cb = { &g_app.source_len, &g_app.modified };

    auto callback = [](ImGuiInputTextCallbackData *data) -> int {
        auto *cd = static_cast<CallbackData*>(data->UserData);
        if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways) {
            *cd->len = strlen(cd->modified ? data->Buf : g_app.source);
        }
        return 0;
    };

    if (ImGui::InputTextMultiline("##editor", g_app.source, MAX_SOURCE_SIZE,
                                  ImVec2(avail.x - 45, avail.y),
                                  flags, callback, &cb)) {
        g_app.source_len = strlen(g_app.source);
        g_app.modified = true;
    }

    /* 行号面板 */
    ImGui::SameLine();
    ImGui::BeginChild("##linenums", ImVec2(40, 0), false,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 0.4f, 0.4f, 1.0f));
    int line_count = 1;
    for (size_t i = 0; i < g_app.source_len; i++) {
        if (g_app.source[i] == '\n') line_count++;
    }
    for (int i = 1; i <= line_count; i++) {
        ImGui::Text("%3d", i);
    }
    ImGui::PopStyleColor();
    ImGui::EndChild();

    ImGui::End();
}

/* ========== 编译输出面板 ========== */
static void show_output() {
    ImGui::Begin("编译输出", nullptr);

    if (ImGui::Button("清除")) {
        g_app.build_output[0] = '\0';
        mazc_gui_free_output();
    }
    ImGui::SameLine();

    if (g_app.build_output[0]) {
        if (g_app.last_build_ok) {
            ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.3f, 1.0f), " 编译成功");
        } else {
            ImGui::TextColored(ImVec4(0.9f, 0.3f, 0.3f, 1.0f), " 编译失败");
        }
    }

    ImGui::Separator();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::InputTextMultiline("##output", g_app.build_output,
                              sizeof(g_app.build_output),
                              ImVec2(avail.x, avail.y),
                              ImGuiInputTextFlags_ReadOnly);

    ImGui::End();
}

/* ========== 文件浏览器面板 ========== */
static void show_file_browser() {
    ImGui::Begin("文件浏览器", nullptr);

    /* 当前目录 */
    if (!g_app.dir_loaded) {
        load_directory(g_app.current_dir[0] ? g_app.current_dir : ".");
    }

    ImGui::Text("目录: %s", g_app.current_dir);

    /* 刷新按钮 */
    ImGui::SameLine();
    if (ImGui::Button("刷新")) {
        load_directory(g_app.current_dir);
    }

    ImGui::Separator();

    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::BeginChild("##filelist", avail, false,
        ImGuiWindowFlags_AlwaysVerticalScrollbar);

    for (size_t entry_idx = 0; entry_idx < g_app.dir_entries.size(); entry_idx++) {
        auto &entry = g_app.dir_entries[entry_idx];
        ImGuiTreeNodeFlags node_flags = ImGuiTreeNodeFlags_Leaf |
                                        ImGuiTreeNodeFlags_NoTreePushOnOpen |
                                        ImGuiTreeNodeFlags_SpanAvailWidth;
        if (entry.is_dir) {
            node_flags = ImGuiTreeNodeFlags_OpenOnArrow |
                         ImGuiTreeNodeFlags_SpanAvailWidth;
        }

        /* 用索引生成纯 ASCII 的 ID，避免中文/特殊字符文件名导致 ID 冲突或悬停异常 */
        char node_id[64];
        snprintf(node_id, sizeof(node_id), "##file_%d", (int)entry_idx);
        if (ImGui::TreeNodeEx(node_id, node_flags, "%s %s",
                              entry.is_dir ? "[D]" : "[F]", entry.name.c_str())) {
            if (ImGui::IsItemClicked() && !entry.is_dir) {
                /* 点击文件 -> 打开 */
                char full_path[MAX_PATH_LEN];
                snprintf(full_path, MAX_PATH_LEN, "%s/%s",
                         g_app.current_dir, entry.name.c_str());
                file_open(full_path);
            }
            if (entry.is_dir) {
                /* 双击目录 -> 进入 */
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
                    char new_dir[MAX_PATH_LEN];
                    if (strcmp(entry.name.c_str(), "..") == 0) {
                        char *slash = strrchr(g_app.current_dir, '/');
                        if (slash) *slash = '\0';
                        else strcpy(g_app.current_dir, "/");
                        if (g_app.current_dir[0] == '\0')
                            strcpy(g_app.current_dir, "/");
                    } else {
                        snprintf(new_dir, sizeof(new_dir), "%s/%s",
                                 g_app.current_dir, entry.name.c_str());
                        new_dir[MAX_PATH_LEN - 1] = '\0';
                        strncpy(g_app.current_dir, new_dir, MAX_PATH_LEN - 1);
                        g_app.current_dir[MAX_PATH_LEN - 1] = '\0';
                    }
                    load_directory(g_app.current_dir);
                }
                ImGui::TreePop();
            }
        }
    }

    ImGui::EndChild();
    ImGui::End();
}

/* ========== 文件对话框弹窗 ========== */
static void show_file_dialog() {
    if (!g_app.file_dialog_open) return;

    const char *title = (g_app.file_dialog_mode == 1) ? "打开文件" : "另存为";
    ImGui::OpenPopup(title);
    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(520, 150), ImGuiCond_Appearing);

    if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoResize)) {
        ImGui::Text("文件路径:");
        ImGui::SetNextItemWidth(480);
        ImGui::InputText("##filedlg", g_app.file_dialog_buf, MAX_PATH_LEN);
        ImGui::Spacing();

        if (ImGui::Button("确认", ImVec2(100, 0))) {
            if (g_app.file_dialog_buf[0]) {
                if (g_app.file_dialog_mode == 1) {
                    file_open(g_app.file_dialog_buf);
                } else {
                    file_save_as(g_app.file_dialog_buf);
                }
            }
            g_app.file_dialog_open = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("取消", ImVec2(100, 0))) {
            g_app.file_dialog_open = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

/* ========== 状态栏 ========== */
static void show_status_bar() {
    ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x, viewport->Pos.y + viewport->Size.y - 25));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, 25));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar |
                             ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::Begin("##statusbar", nullptr, flags);

    double now = glfwGetTime();
    if (now - g_app.status_time > 5.0) {
        ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "就绪");
    } else {
        ImGui::Text("%s", g_app.status_msg);
    }

    char info[128];
    int line_count = 1;
    for (size_t i = 0; i < g_app.source_len; i++) {
        if (g_app.source[i] == '\n') line_count++;
    }
    snprintf(info, sizeof(info), "行: %d | 大小: %zu 字节 | 模式: %s",
             line_count, g_app.source_len, kCompileModeNames[g_app.compile_mode]);
    float text_w = ImGui::CalcTextSize(info).x;
    ImGui::SameLine(ImGui::GetWindowWidth() - text_w - 10);
    ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "%s", info);

    ImGui::End();
}

/* ========== 快捷键 ========== */
static void handle_shortcuts() {
    ImGuiIO &io = ImGui::GetIO();

    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_N, false)) file_new();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        g_app.file_dialog_open = true;
        g_app.file_dialog_mode = 1;
        g_app.file_dialog_buf[0] = '\0';
    }
    if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        if (g_app.file_path[0]) file_save();
        else {
            g_app.file_dialog_open = true;
            g_app.file_dialog_mode = 2;
            g_app.file_dialog_buf[0] = '\0';
        }
    }
    if (io.KeyCtrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        g_app.file_dialog_open = true;
        g_app.file_dialog_mode = 2;
        strncpy(g_app.file_dialog_buf, g_app.file_path, MAX_PATH_LEN - 1);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) do_build();
}

/* ========== 主渲染 ========== */
static void render_frame() {
    handle_shortcuts();
    show_menu_bar();
    show_toolbar();

    ImGuiViewport *viewport = ImGui::GetMainViewport();
    float menu_h = ImGui::GetFrameHeight();
    float toolbar_h = 50;
    float status_h = 25;

    float avail_h = viewport->Size.y - menu_h - toolbar_h - status_h;
    float file_browser_w = 200;
    float editor_w = viewport->Size.x - file_browser_w;

    /* 左侧文件浏览器 */
    ImGui::SetNextWindowPos(ImVec2(0, menu_h + toolbar_h));
    ImGui::SetNextWindowSize(ImVec2(file_browser_w, avail_h * 0.6f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    show_file_browser();

    /* 编辑器 */
    ImGui::SetNextWindowPos(ImVec2(file_browser_w, menu_h + toolbar_h));
    ImGui::SetNextWindowSize(ImVec2(editor_w, avail_h * 0.65f));
    show_editor();

    /* 输出面板 */
    ImGui::SetNextWindowPos(ImVec2(0, menu_h + toolbar_h + avail_h * 0.65f));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, avail_h * 0.35f));
    show_output();
    ImGui::PopStyleVar();

    show_file_dialog();
    show_status_bar();
}

/* ========== 初始化 ========== */
static void init_app() {
    memset(&g_app, 0, sizeof(g_app));
    g_app.compile_mode = 0;
    g_app.opt_level = 1;
    g_app.window_width = 1280;
    g_app.window_height = 800;
    strcpy(g_app.status_msg, "欢迎使用 maz 编译器 IDE");
    g_app.status_time = glfwGetTime();

    /* 示例代码 */
    const char *sample =
        "main: {\n"
        "    \"Hello, maz!\" ==>txt\n"
        "    println\n"
        "}\n";
    strcpy(g_app.source, sample);
    g_app.source_len = strlen(g_app.source);

    /* 文件浏览器初始目录 */
    strcpy(g_app.current_dir, ".");
    load_directory(g_app.current_dir);
}

/* ========== GLFW 回调 ========== */
static void glfw_error_callback(int error, const char *description) {
    fprintf(stderr, "GLFW 错误 %d: %s\n", error, description);
}

/* ========== 主函数 ========== */
int main(int argc, char **argv) {
    init_app();

    glfwSetErrorCallback(glfw_error_callback);
    if (!glfwInit()) {
        fprintf(stderr, "错误: GLFW 初始化失败\n");
        return 1;
    }

    const char *glsl_version = "#version 150";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);

    GLFWwindow *window = glfwCreateWindow(g_app.window_width, g_app.window_height,
                                          APP_TITLE, nullptr, nullptr);
    if (!window) {
        fprintf(stderr, "错误: GLFW 窗口创建失败\n");
        glfwTerminate();
        return 1;
    }
    g_app.window = window;
    /* 窗口图标: 由 assets/maz-icon.svg 单源栅格化得到的 64x64 RGBA 数组,
       不引入 PNG 解码依赖; Linux 任务栏与 Windows 标题栏共用这一份。 */
    GLFWimage icon;
    icon.width = MAZ_ICON_W;
    icon.height = MAZ_ICON_H;
    icon.pixels = const_cast<unsigned char *>(maz_icon_rgba);
    glfwSetWindowIcon(window, 1, &icon);
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    /* Dear ImGui 初始化 */
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.IniFilename = nullptr;

    /* 加载内置中文字体（替换默认字体，避免中文显示为 ?） */
    load_gui_font(io);

    /* 暗色主题 */
    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.FrameRounding = 3.0f;
    style.GrabRounding = 3.0f;
    style.ScrollbarRounding = 3.0f;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.10f, 0.10f, 0.12f, 1.0f);
    style.Colors[ImGuiCol_Text] = ImVec4(0.90f, 0.90f, 0.90f, 1.0f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.20f, 0.20f, 0.22f, 1.0f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.16f, 0.18f, 1.0f);

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init(glsl_version);

    /* 主循环 */
    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        render_frame();

        ImGui::Render();
        int display_w, display_h;
        glfwGetFramebufferSize(window, &display_w, &display_h);
        glViewport(0, 0, display_w, display_h);
        glClearColor(0.10f, 0.10f, 0.12f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        glfwSwapBuffers(window);
    }

    /* 清理 */
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();

    mazc_gui_free_output();
    return 0;
}