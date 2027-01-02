# demo-project — 多模块示例

一个含 **4 个模块**的 maz 项目，演示 `maz.toml` 清单、`import` 内联模块、`use` 别名、
单命令构建与离线锁。模块分别放在 `lib/`（项目自身）与 `vendor/thirdparty/`（离线随仓库携带的第三方目录）。

```text
src/main.mz                     入口 ([package].entry)
lib/math.txt                    pub function triple
lib/format.txt                  pub function scale
lib/strings.txt                 模块内变量
vendor/thirdparty/greeting.txt  离线携带的第三方模块
maz.toml                        [package] / [modules] / [build]
maz.lock                        离线可复现锁 (随仓库交付)
```

工作流（**不需要 gcc/clang，不联网**）：

```bash
cd examples/demo-project
mazc --show-manifest            # 看清单解析结果与搜索路径
mazc build                     # 单命令构建 → bin/demo
mazc build --locked            # 严格复现: 校验锁后才编译
./bin/demo                     # demo / 6 / 6
```

`mazc build` 读清单后构造与 CLI 完全同形的 argv，走同一个驱动与直译后端：
`--manifest maz.toml --target linux-x86_64 -O2 -o bin/demo src/main.mz`。
模块靠 `import` 经 `[modules].paths` 内联 AST，不经过外部链接器。

**锁**：`maz.lock` 记录清单、入口与递归 `import` 到的每个模块文件的 size 与 FNV-1a 64 哈希，
路径一律相对清单所在目录，所以从别处 `mazc build --manifest examples/demo-project/maz.toml --locked`
也能复现。改动任一参与文件后 `build` / `build --locked` 会报 `E1098` 并拒绝编译；确认要刷新时跑
`mazc build --update-lock`。锁里同时记编译器版本、target 与优化档位。

S15 没有包管理器与在线 registry：依赖以本地目录（这里用 `vendor/thirdparty/`）离线携带，
版本与整体一致性由锁文件保证。
