# v1.2.0 Release 资产（本地 git 保全）

本目录存放 **v1.2.0（M2「零依赖可用」）交付轮**的全部发布资产，纳入本地 git 跟踪，防止沙箱环境自动清理工作区顶层文件时丢失。

- 源码交付提交：`9f57ca0`（R2: v1.2.0 交付轮）；本目录是紧随其后的资产保全提交，发布时 tag `v1.2.0` 指向推送后的 `master` HEAD（即含本提交的交付状态）。
- 三份 zip 与 `release_notes` 中英双文均由本次交付源码同步生成；`release_120.sh` 上传时从本目录读取。
- 本目录是**资产保全副本**：工作区顶层 `/data/workspace/` 下同名文件仍保留，供 `test_p6_release.py` 等按 `--assets-dir` 习惯使用；两处内容一致。

| 文件 | 大小 (B) | SHA-256 |
|------|---------:|---------|
| `maz-linux.zip` | 6533284 | `54bc5aa733acfa10cd0583aeed3687301e54e7f17b3a35e847cb454aabe7b1c2` |
| `maz-windows.zip` | 6737068 | `50498eb589035e6cabdcbe040ae2e68407195e26b6f2b8313263f07a25e74aa1` |
| `maz-cli-linux.zip` | 225622 | `0693593513d3844e31e37348dbf343d55117df9449ce35672943de04ef5df1cd` |
| `release_notes.md` | 19706 | `04ee01eec84c982a8a80338ed95c101b6af284fe26f966e6dd5779e7abc05082` |
| `release_notes.en.md` | 21658 | `90de2c84954312f66a85ca89af63876575429b0f1756faba7badd73fe8de1eda` |

资产内容要点：

- Linux GUI `build-linux/mazc_gui` 用 `build_linux.sh` 按当前源码重建，内置版本串 `1.2.0`。
- Windows GUI `build/mazc_gui.exe` 用残留的 MinGW-w64 工具链经 `build_msys2.sh` 交叉重建，PE32+、`Machine=0x8664`、`.rsrc` 与 PNG 图标数据齐全，内置版本串 `1.2.0`；IAT 17 项。
- CLI 包 `mazc` 按当前 `mazc.c` 重编，与源码逐字节一致；`README-cli.txt`/`.en.txt` 已更新到 v1.2.0 口径（含 `wasm32-wasi`、`mazc build`、`--list-stdlib`）。
- 发布说明中英双文按 v1.2.0 改写：M2 七节主章节、验证口径 28 套 / 37 helper 入口、已知边界全面更新。
