/*
 * mazc_gui_api.h - maz 编译器 GUI 公开接口
 * 供 C++ Dear ImGui 前端调用的 C 语言接口
 */
#ifndef MAZC_GUI_API_H
#define MAZC_GUI_API_H

#ifdef __cplusplus
extern "C" {
#endif

/* 编译模式 */
#define MAZC_MODE_IR  0   /* LLVM IR (.ll) */
#define MAZC_MODE_OBJ 1   /* 目标文件 (.o) */
#define MAZC_MODE_EXE 2   /* 可执行文件 */
#define MAZC_MODE_C   3   /* C 代码 (.c) */

/* M2S12 统一入口: 传与 CLI 完全同形的 argv, 走同一个选项解析/语义检查/
 * 目标分派/后端选择/诊断输出; 返回 CLI 退出码, 输出由 get_output 取。
 * GUI 不再各自调 compile_file / compile_c_mode, 能力边界与 CLI 一致。 */
int mazc_gui_run_cli(int argc, const char *const *argv);

/* 获取上次编译的 stdout+stderr 输出 */
const char* mazc_gui_get_output(void);

/* 释放输出缓冲区 */
void mazc_gui_free_output(void);

/* 编译源码：各模式 */
int mazc_gui_compile_to_ir(const char *input_path, const char *output_path,
                           int debug, int opt_level, const char *target_str);

int mazc_gui_compile_to_obj(const char *input_path, const char *output_path,
                             int debug, int opt_level, const char *target_str);

int mazc_gui_compile_to_exe(const char *input_path, const char *output_path,
                             int debug, int opt_level, const char *target_str);

int mazc_gui_emit_c(const char *input_path, const char *output_path,
                     int debug, int opt_level, const char *target_str);

/* 读取文件内容（返回 malloc 的字符串，调用者需 free） */
char* mazc_gui_read_file(const char *path, long *size_out);

/* 编译器版本信息 */
const char* mazc_gui_version(void);

#ifdef __cplusplus
}
#endif

#endif /* MAZC_GUI_API_H */