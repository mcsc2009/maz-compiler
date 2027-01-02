# v1.2.0 编译产物（`release/` 主干交付）

本目录是**今后编译产物的固定交付位置**：随主干 `release/` 纳入 git 跟踪，推送 `master` 即完成交付；**GitHub Release 自 v1.1.0 起停更**，不再打 tag、不建 Release、不上传资产。当前存放 **v1.2.0（M2「零依赖可用」）交付轮**的全部产物，也避免沙箱环境清理工作区顶层文件时丢失。

- 源码交付提交：`9f57ca0`（R2: v1.2.0 交付轮）；`6ef0f64` 是本目录的资产保全提交。无 `v1.2.0` tag；最后一个 tag 是 `v1.1.0` → `b6c31cc`。
- 三份 zip 与 `release_notes` 中英双文均由本次交付源码同步生成；历史发布脚本已停用，交付不再依赖设备码授权。
- 工作区顶层 `/data/workspace/` 下的同名文件是同步副本，供 `test_p6_release.py` 等按 `--assets-dir` 习惯使用；两处内容一致，以本目录为准。
- 后续交付流程：重建产物 → 更新本目录文件与下表 SHA-256 → 跑 `test_p6_release.py --assets-dir release` → 本地提交 → 推送 `master`。

| 文件 | 大小 (B) | SHA-256 |
|------|---------:|---------|
| `maz-linux.zip` | 6534606 | `0b41a7088a7d5ecd600298ee3a40013588b216e5b72c8b1e42fac202606aa60c` |
| `maz-windows.zip` | 6738390 | `a1e8a3fd96667a4d197ea24e8f96be1a6b336a387c8e7bbfd9e6bbce5099adf8` |
| `maz-cli-linux.zip` | 225788 | `fa8ea9e522f46dffcc10097f52c6736447e25010e8689bb53a8498e1665c15e0` |
| `release_notes.md` | 20475 | `3f3464246e3173ecf02b5c54926ed0b6c455761d533e06022b5d3ccd586f86ba` |
| `release_notes.en.md` | 22507 | `d4634b0b9d7d6ac7b877d39a3cd40e0233003a3f9c178ec630c47178a1abf6e7` |

资产内容要点：

- Linux GUI `build-linux/mazc_gui` 用 `build_linux.sh` 按当前源码重建，内置版本串 `1.2.0`。
- Windows GUI `build/mazc_gui.exe` 用残留的 MinGW-w64 工具链经 `build_msys2.sh` 交叉重建，PE32+、`Machine=0x8664`、`.rsrc` 与 PNG 图标数据齐全，内置版本串 `1.2.0`；IAT 17 项。
- CLI 包 `mazc` 按当前 `mazc.c` 重编，与源码逐字节一致；`README-cli.txt`/`.en.txt` 已更新到 v1.2.0 口径（含 `wasm32-wasi`、`mazc build`、`--list-stdlib`）。
- 发布说明中英双文按 v1.2.0 改写：M2 七节主章节、验证口径 28 套 / 37 helper 入口、已知边界全面更新。
