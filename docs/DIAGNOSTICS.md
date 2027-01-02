# maz 诊断码索引

> 本文件由 `mazc.c` 的稳定 E 码表 `g_ecodes[]` 导出, 是诊断契约的一部分。
> `mazc --list-error-codes` 输出同一份表; `--error-format=json` 的 `title`/`doc` 字段也取自它。

## 输出格式

默认文本格式 (**maz 特色文案 + severity 分级, 始终保留, 无开关**, 仍可正则解析):

```
编译器小姐[error][E1090][3:20]: 类型不匹配: 'x' 期望 int, 实际 txt
```

- `编译器小姐`: 固定前缀; 沙雕正文是本项目特色, 不做规范化、不降级为附注
- `[severity]`: `error` / `warning` / `note`, **恒定输出**, 是诊断严谨性底线
- `[E码]`: 稳定编号, 见下表
- `[行:列]`: 源码位置 (汇总行无位置)
- 消息: 具体原因, 类型错误含期望/实际类型

文本里的 `[severity]` 与 `--error-format=json` 的 `severity` 字段同源,
都由内部 `DiagSeverity` 枚举 (`error` / `warning` / `note`) 产生, 两处不会漂移。

`--error-format=json` 是显式结构化输出, 每行一个 JSON 对象, 字段固定:
`severity`, `code`, `line`, `col`, `message`, `title`, `doc`。
文本模式永远是上述人格化格式, 没有额外的趣味模式切换开关。

## 三类诊断

| 类别 | 码段 | 行为 |
|---|---|---|
| 用户代码错误 | E1001–E1092 | 非 0 退出, 不产产物, 不触发 C 回退 |
| 内部编译器错误 | E1099 | 带断言位置与最小复现提示, 请提交 issue |
| 后端不支持 | E2001 | 只对**合法但直译后端未实现**的构造, 明确写出原因并回退 C |
| 工具链/环境 | E3001–E5001 | 文件、工具链、链接、内存相关 |

## E 码表

| 码 | 标题 | severity (JSON) |
|---|---|---|
| [E0001](#e0001) | 错误条数超阈值 | error |
| [E1001](#e1001) | 词法/语法错误 | error |
| [E1002](#e1002) | 解析阶段错误汇总 | error |
| [E1011](#e1011) | 借用数量超限 | error |
| [E1012](#e1012) | 借用检查错误 | error |
| [E1013](#e1013) | 借用/解析警告 | warning |
| [E1014](#e1014) | 借用检查错误 | error |
| [E1015](#e1015) | 借用检查错误 | error |
| [E1016](#e1016) | 泛型未实现 | error |
| [E1042](#e1042) | 变量未声明 | error |
| [E1043](#e1043) | 重复声明 | error |
| [E1044](#e1044) | 函数未定义 | error |
| [E1045](#e1045) | 检查阶段错误汇总 | error |
| [E1046](#e1046) | 作用域检查错误 | error |
| [E1050](#e1050) | 原子操作地址语义错误 | error |
| [E1051](#e1051) | 模块导入错误 | error |
| [E1052](#e1052) | 模块解析错误 | error |
| [E1053](#e1053) | 语义检查错误 | error |
| [E1054](#e1054) | 语义检查错误 | error |
| [E1055](#e1055) | 语义检查错误 | error |
| [E1056](#e1056) | 语义检查错误 | error |
| [E1057](#e1057) | 语义检查错误 | error |
| [E1058](#e1058) | 语义检查错误 | error |
| [E1059](#e1059) | 字符串登记遗漏 (内部登记断言) | error |
| [E1060](#e1060) | 生成层登记遗漏 | error |
| [E1061](#e1061) | 生成层登记遗漏 (内部登记断言) | error |
| [E1070](#e1070) | 运行时别名未注册/重复 | error |
| [E1071](#e1071) | 通道协议值错误 | error |
| [E1072](#e1072) | 通道行数不足 | error |
| [E1073](#e1073) | 通道多余行 (警告) | warning |
| [E1074](#e1074) | 外部进程非零退出 | error |
| [E1075](#e1075) | 解释器/脚本/模板路径不安全 | error |
| [E1076](#e1076) | 通道块内禁止文件与网络 I/O | error |
| [E1077](#e1077) | 外部运行时编排未放行 | error |
| [E1078](#e1078) | 变量项类型后缀不匹配/未 create | error |
| [E1079](#e1079) | 运行期核心尚未接入 | error |
| [E1080](#e1080) | let 变换负数禁止 | error |
| [E1081](#e1081) | let 变换阈值位数超限 | error |
| [E1082](#e1082) | let 变换目标槽未声明 | error |
| [E1083](#e1083) | buf 下标越界 | error |
| [E1084](#e1084) | buf 容量非法 | error |
| [E1085](#e1085) | let 变换阈值格式错误 | error |
| [E1086](#e1086) | let 变换舍入规则错误 | error |
| [E1087](#e1087) | https_* 禁止长链 | error |
| [E1088](#e1088) | 编译命令模板非法 | error |
| [E1089](#e1089) | 编译步骤失败 | error |
| [E1090](#e1090) | 赋值类型不匹配 | error |
| [E1091](#e1091) | 函数实参个数不匹配 | error |
| [E1092](#e1092) | 结构体字段不存在 | error |
| [E1093](#e1093) | IR 生成层不支持的类型操作 | error |
| [E1094](#e1094) | 目标架构不支持或与输出格式冲突 | error |
| [E1095](#e1095) | 产物文件头与目标格式不符 | error |
| [E1096](#e1096) | 标准库/运行时能力目标不支持 | error |
| [E1097](#e1097) | 项目清单语法错误 | error |
| [E1098](#e1098) | 项目清单路径/语义错误 | error |
| [E1099](#e1099) | 内部编译器错误 | error |
| [E2001](#e2001) | 直译后端不支持该合法构造 (回退 C) | note |
| [E3001](#e3001) | 源文件打不开 | error |
| [E3002](#e3002) | 临时文件创建失败 | error |
| [E3003](#e3003) | 输出文件创建失败 | error |
| [E3004](#e3004) | 自动构建运行时库失败 | error |
| [E3005](#e3005) | 未知输入文件类型 | error |
| [E3006](#e3006) | 该模式只支持单个输入 | error |
| [E3007](#e3007) | 未知命令行选项 | error |
| [E3008](#e3008) | 路径不安全 | error |
| [E3010](#e3010) | WASM 沙箱不支持 freestanding 内核 | error |
| [E4001](#e4001) | C 工具链编译失败 | error |
| [E4002](#e4002) | LLVM/OBJ 后端工具缺失 | error |
| [E4003](#e4003) | 链接失败 | error |
| [E5001](#e5001) | 内存分配失败 | error |

## 条目

每条给出码、标题与定位方式; 具体消息文本由编译器输出, 不在本文件复制。

### <a id="e0001"></a>E0001 · 错误条数超阈值

- 严重级: `error`
- JSON: `{"code":"E0001","title":"错误条数超阈值","doc":"docs/DIAGNOSTICS.md#e0001"}`
- 查表: `mazc --list-error-codes | grep E0001`

### <a id="e1001"></a>E1001 · 词法/语法错误

- 严重级: `error`
- JSON: `{"code":"E1001","title":"词法/语法错误","doc":"docs/DIAGNOSTICS.md#e1001"}`
- 查表: `mazc --list-error-codes | grep E1001`

### <a id="e1002"></a>E1002 · 解析阶段错误汇总

- 严重级: `error`
- JSON: `{"code":"E1002","title":"解析阶段错误汇总","doc":"docs/DIAGNOSTICS.md#e1002"}`
- 查表: `mazc --list-error-codes | grep E1002`

### <a id="e1011"></a>E1011 · 借用数量超限

- 严重级: `error`
- JSON: `{"code":"E1011","title":"借用数量超限","doc":"docs/DIAGNOSTICS.md#e1011"}`
- 查表: `mazc --list-error-codes | grep E1011`

### <a id="e1012"></a>E1012 · 借用检查错误

- 严重级: `error`
- JSON: `{"code":"E1012","title":"借用检查错误","doc":"docs/DIAGNOSTICS.md#e1012"}`
- 查表: `mazc --list-error-codes | grep E1012`

### <a id="e1013"></a>E1013 · 借用/解析警告

- 严重级: `warning`
- JSON: `{"code":"E1013","title":"借用/解析警告","doc":"docs/DIAGNOSTICS.md#e1013"}`
- 查表: `mazc --list-error-codes | grep E1013`

### <a id="e1014"></a>E1014 · 借用检查错误

- 严重级: `error`
- JSON: `{"code":"E1014","title":"借用检查错误","doc":"docs/DIAGNOSTICS.md#e1014"}`
- 查表: `mazc --list-error-codes | grep E1014`

### <a id="e1015"></a>E1015 · 借用检查错误

- 严重级: `error`
- JSON: `{"code":"E1015","title":"借用检查错误","doc":"docs/DIAGNOSTICS.md#e1015"}`
- 查表: `mazc --list-error-codes | grep E1015`

### <a id="e1016"></a>E1016 · 泛型未实现

- 严重级: `error`
- JSON: `{"code":"E1016","title":"泛型未实现","doc":"docs/DIAGNOSTICS.md#e1016"}`
- 查表: `mazc --list-error-codes | grep E1016`

### <a id="e1042"></a>E1042 · 变量未声明

- 严重级: `error`
- JSON: `{"code":"E1042","title":"变量未声明","doc":"docs/DIAGNOSTICS.md#e1042"}`
- 查表: `mazc --list-error-codes | grep E1042`

### <a id="e1043"></a>E1043 · 重复声明

- 严重级: `error`
- JSON: `{"code":"E1043","title":"重复声明","doc":"docs/DIAGNOSTICS.md#e1043"}`
- 查表: `mazc --list-error-codes | grep E1043`

### <a id="e1044"></a>E1044 · 函数未定义

- 严重级: `error`
- JSON: `{"code":"E1044","title":"函数未定义","doc":"docs/DIAGNOSTICS.md#e1044"}`
- 查表: `mazc --list-error-codes | grep E1044`

### <a id="e1045"></a>E1045 · 检查阶段错误汇总

- 严重级: `error`
- JSON: `{"code":"E1045","title":"检查阶段错误汇总","doc":"docs/DIAGNOSTICS.md#e1045"}`
- 查表: `mazc --list-error-codes | grep E1045`

### <a id="e1046"></a>E1046 · 作用域检查错误

- 严重级: `error`
- JSON: `{"code":"E1046","title":"作用域检查错误","doc":"docs/DIAGNOSTICS.md#e1046"}`
- 查表: `mazc --list-error-codes | grep E1046`

### <a id="e1050"></a>E1050 · 原子操作地址语义错误

- 严重级: `error`
- JSON: `{"code":"E1050","title":"原子操作地址语义错误","doc":"docs/DIAGNOSTICS.md#e1050"}`
- 查表: `mazc --list-error-codes | grep E1050`

### <a id="e1051"></a>E1051 · 模块导入错误

- 严重级: `error`
- JSON: `{"code":"E1051","title":"模块导入错误","doc":"docs/DIAGNOSTICS.md#e1051"}`
- 查表: `mazc --list-error-codes | grep E1051`

### <a id="e1052"></a>E1052 · 模块解析错误

- 严重级: `error`
- JSON: `{"code":"E1052","title":"模块解析错误","doc":"docs/DIAGNOSTICS.md#e1052"}`
- 查表: `mazc --list-error-codes | grep E1052`

### <a id="e1053"></a>E1053 · 语义检查错误

- 严重级: `error`
- JSON: `{"code":"E1053","title":"语义检查错误","doc":"docs/DIAGNOSTICS.md#e1053"}`
- 查表: `mazc --list-error-codes | grep E1053`

### <a id="e1054"></a>E1054 · 语义检查错误

- 严重级: `error`
- JSON: `{"code":"E1054","title":"语义检查错误","doc":"docs/DIAGNOSTICS.md#e1054"}`
- 查表: `mazc --list-error-codes | grep E1054`

### <a id="e1055"></a>E1055 · 语义检查错误

- 严重级: `error`
- JSON: `{"code":"E1055","title":"语义检查错误","doc":"docs/DIAGNOSTICS.md#e1055"}`
- 查表: `mazc --list-error-codes | grep E1055`

### <a id="e1056"></a>E1056 · 语义检查错误

- 严重级: `error`
- JSON: `{"code":"E1056","title":"语义检查错误","doc":"docs/DIAGNOSTICS.md#e1056"}`
- 查表: `mazc --list-error-codes | grep E1056`

### <a id="e1057"></a>E1057 · 语义检查错误

- 严重级: `error`
- JSON: `{"code":"E1057","title":"语义检查错误","doc":"docs/DIAGNOSTICS.md#e1057"}`
- 查表: `mazc --list-error-codes | grep E1057`

### <a id="e1058"></a>E1058 · 语义检查错误

- 严重级: `error`
- JSON: `{"code":"E1058","title":"语义检查错误","doc":"docs/DIAGNOSTICS.md#e1058"}`
- 查表: `mazc --list-error-codes | grep E1058`

### <a id="e1059"></a>E1059 · 字符串登记遗漏 (内部登记断言)

- 严重级: `error`
- JSON: `{"code":"E1059","title":"字符串登记遗漏 (内部登记断言)","doc":"docs/DIAGNOSTICS.md#e1059"}`
- 查表: `mazc --list-error-codes | grep E1059`

### <a id="e1060"></a>E1060 · 生成层登记遗漏

- 严重级: `error`
- JSON: `{"code":"E1060","title":"生成层登记遗漏","doc":"docs/DIAGNOSTICS.md#e1060"}`
- 查表: `mazc --list-error-codes | grep E1060`

### <a id="e1061"></a>E1061 · 生成层登记遗漏 (内部登记断言)

- 严重级: `error`
- JSON: `{"code":"E1061","title":"生成层登记遗漏 (内部登记断言)","doc":"docs/DIAGNOSTICS.md#e1061"}`
- 查表: `mazc --list-error-codes | grep E1061`

### <a id="e1070"></a>E1070 · 运行时别名未注册/重复

- 严重级: `error`
- JSON: `{"code":"E1070","title":"运行时别名未注册/重复","doc":"docs/DIAGNOSTICS.md#e1070"}`
- 查表: `mazc --list-error-codes | grep E1070`

### <a id="e1071"></a>E1071 · 通道协议值错误

- 严重级: `error`
- JSON: `{"code":"E1071","title":"通道协议值错误","doc":"docs/DIAGNOSTICS.md#e1071"}`
- 查表: `mazc --list-error-codes | grep E1071`

### <a id="e1072"></a>E1072 · 通道行数不足

- 严重级: `error`
- JSON: `{"code":"E1072","title":"通道行数不足","doc":"docs/DIAGNOSTICS.md#e1072"}`
- 查表: `mazc --list-error-codes | grep E1072`

### <a id="e1073"></a>E1073 · 通道多余行 (警告)

- 严重级: `warning`
- JSON: `{"code":"E1073","title":"通道多余行 (警告)","doc":"docs/DIAGNOSTICS.md#e1073"}`
- 查表: `mazc --list-error-codes | grep E1073`

### <a id="e1074"></a>E1074 · 外部进程非零退出

- 严重级: `error`
- JSON: `{"code":"E1074","title":"外部进程非零退出","doc":"docs/DIAGNOSTICS.md#e1074"}`
- 查表: `mazc --list-error-codes | grep E1074`

### <a id="e1075"></a>E1075 · 解释器/脚本/模板路径不安全

- 严重级: `error`
- JSON: `{"code":"E1075","title":"解释器/脚本/模板路径不安全","doc":"docs/DIAGNOSTICS.md#e1075"}`
- 查表: `mazc --list-error-codes | grep E1075`

### <a id="e1076"></a>E1076 · 通道块内禁止文件与网络 I/O

- 严重级: `error`
- JSON: `{"code":"E1076","title":"通道块内禁止文件与网络 I/O","doc":"docs/DIAGNOSTICS.md#e1076"}`
- 查表: `mazc --list-error-codes | grep E1076`

### <a id="e1077"></a>E1077 · 外部运行时编排未放行

- 严重级: `error`
- JSON: `{"code":"E1077","title":"外部运行时编排未放行","doc":"docs/DIAGNOSTICS.md#e1077"}`
- 查表: `mazc --list-error-codes | grep E1077`

### <a id="e1078"></a>E1078 · 变量项类型后缀不匹配/未 create

- 严重级: `error`
- JSON: `{"code":"E1078","title":"变量项类型后缀不匹配/未 create","doc":"docs/DIAGNOSTICS.md#e1078"}`
- 查表: `mazc --list-error-codes | grep E1078`

### <a id="e1079"></a>E1079 · 运行期核心尚未接入

- 严重级: `error`
- JSON: `{"code":"E1079","title":"运行期核心尚未接入","doc":"docs/DIAGNOSTICS.md#e1079"}`
- 查表: `mazc --list-error-codes | grep E1079`

### <a id="e1080"></a>E1080 · let 变换负数禁止

- 严重级: `error`
- JSON: `{"code":"E1080","title":"let 变换负数禁止","doc":"docs/DIAGNOSTICS.md#e1080"}`
- 查表: `mazc --list-error-codes | grep E1080`

### <a id="e1081"></a>E1081 · let 变换阈值位数超限

- 严重级: `error`
- JSON: `{"code":"E1081","title":"let 变换阈值位数超限","doc":"docs/DIAGNOSTICS.md#e1081"}`
- 查表: `mazc --list-error-codes | grep E1081`

### <a id="e1082"></a>E1082 · let 变换目标槽未声明

- 严重级: `error`
- JSON: `{"code":"E1082","title":"let 变换目标槽未声明","doc":"docs/DIAGNOSTICS.md#e1082"}`
- 查表: `mazc --list-error-codes | grep E1082`

### <a id="e1083"></a>E1083 · buf 下标越界

- 严重级: `error`
- JSON: `{"code":"E1083","title":"buf 下标越界","doc":"docs/DIAGNOSTICS.md#e1083"}`
- 查表: `mazc --list-error-codes | grep E1083`

### <a id="e1084"></a>E1084 · buf 容量非法

- 严重级: `error`
- JSON: `{"code":"E1084","title":"buf 容量非法","doc":"docs/DIAGNOSTICS.md#e1084"}`
- 查表: `mazc --list-error-codes | grep E1084`

### <a id="e1085"></a>E1085 · let 变换阈值格式错误

- 严重级: `error`
- JSON: `{"code":"E1085","title":"let 变换阈值格式错误","doc":"docs/DIAGNOSTICS.md#e1085"}`
- 查表: `mazc --list-error-codes | grep E1085`

### <a id="e1086"></a>E1086 · let 变换舍入规则错误

- 严重级: `error`
- JSON: `{"code":"E1086","title":"let 变换舍入规则错误","doc":"docs/DIAGNOSTICS.md#e1086"}`
- 查表: `mazc --list-error-codes | grep E1086`

### <a id="e1087"></a>E1087 · https_* 禁止长链

- 严重级: `error`
- JSON: `{"code":"E1087","title":"https_* 禁止长链","doc":"docs/DIAGNOSTICS.md#e1087"}`
- 查表: `mazc --list-error-codes | grep E1087`

### <a id="e1088"></a>E1088 · 编译命令模板非法

- 严重级: `error`
- JSON: `{"code":"E1088","title":"编译命令模板非法","doc":"docs/DIAGNOSTICS.md#e1088"}`
- 查表: `mazc --list-error-codes | grep E1088`

### <a id="e1089"></a>E1089 · 编译步骤失败

- 严重级: `error`
- JSON: `{"code":"E1089","title":"编译步骤失败","doc":"docs/DIAGNOSTICS.md#e1089"}`
- 查表: `mazc --list-error-codes | grep E1089`

### <a id="e1090"></a>E1090 · 赋值类型不匹配

- 严重级: `error`
- JSON: `{"code":"E1090","title":"赋值类型不匹配","doc":"docs/DIAGNOSTICS.md#e1090"}`
- 查表: `mazc --list-error-codes | grep E1090`

### <a id="e1091"></a>E1091 · 函数实参个数不匹配

- 严重级: `error`
- JSON: `{"code":"E1091","title":"函数实参个数不匹配","doc":"docs/DIAGNOSTICS.md#e1091"}`
- 查表: `mazc --list-error-codes | grep E1091`

### <a id="e1092"></a>E1092 · 结构体字段不存在

- 严重级: `error`
- JSON: `{"code":"E1092","title":"结构体字段不存在","doc":"docs/DIAGNOSTICS.md#e1092"}`
- 查表: `mazc --list-error-codes | grep E1092`

### <a id="e1093"></a>E1093 · IR 生成层不支持的类型操作

- 严重级: `error`
- JSON: `{"code":"E1093","title":"IR 生成层不支持的类型操作","doc":"docs/DIAGNOSTICS.md#e1093"}`
- 查表: `mazc --list-error-codes | grep E1093`

### <a id="e1094"></a>E1094 · 目标架构不支持或与输出格式冲突

- 严重级: `error`
- 直译后端仅支持 `linux-x86_64` / `windows-x86_64` / `wasm32` (别名 `linux` / `windows` / `wasm`);
  `--target` 不在清单内、宿主架构不符、或显式 target 与 `-o` 后缀冲突时, 非 0 退出、不产产物
- JSON: `{"code":"E1094","title":"目标架构不支持或与输出格式冲突","doc":"docs/DIAGNOSTICS.md#e1094"}`
- 查表: `mazc --list-error-codes | grep E1094`

### <a id="e1095"></a>E1095 · 产物文件头与目标格式不符

- 严重级: `error`
- 直译成功分支读产物头兜底 (ELF `e_machine=62` / PE `Machine=0x8664` / WASM `\0asm` v1),
  不符则报 `E1095`、删除产物、不回退 C
- JSON: `{"code":"E1095","title":"产物文件头与目标格式不符","doc":"docs/DIAGNOSTICS.md#e1095"}`
- 查表: `mazc --list-error-codes | grep E1095`

### <a id="e1096"></a>E1096 · 标准库/运行时能力目标不支持

- 严重级: `error` (编译期专属码, 非 0 退出、不产产物、不回退 C)
- 触发: 源码调用了 `docs/STDLIB.md` 能力矩阵中标为 `unsupported` 的 API, 或在 WASM 目标使用外部运行时编排 / 进程能力
- 文案含 `[行:列]` 与具体替代方案; 三态 (native / fallback-c / unsupported) 见 `mazc --list-stdlib`
- JSON: `{"code":"E1096","title":"标准库/运行时能力目标不支持","doc":"docs/DIAGNOSTICS.md#e1096"}`
- 查表: `mazc --list-error-codes | grep E1096`

### <a id="e1097"></a>E1097 · 项目清单语法错误

- 严重级: `error` (清单解析失败, 非 0 退出、不产产物)
- 触发: `maz.toml` 出现不认识的节/键、缺 `=`、字符串未加双引号、`paths` 数组格式或尾逗号错误
- 文案带 `[行:列]`; 未知节只报一次, 不在节内每行连锁误报
- JSON: `{"code":"E1097","title":"项目清单语法错误","doc":"docs/DIAGNOSTICS.md#e1097"}`
- 查表: `mazc --list-error-codes | grep E1097`

### <a id="e1098"></a>E1098 · 项目清单路径/语义错误

- 严重级: `error`
- 触发: 清单搜索路径含 `..` 逃逸、空路径、控制字符、超过 16 项, `--manifest` 指向不存在的清单, 或 `maz.lock` 与磁盘不一致/缺条目/缺失 (`--locked`)
- 相对路径按清单所在目录解析, 与 cwd 无关; 锁不一致时诊断会提示 `--update-lock`; 详细格式见 README §23
- JSON: `{"code":"E1098","title":"项目清单路径/语义错误","doc":"docs/DIAGNOSTICS.md#e1098"}`
- 查表: `mazc --list-error-codes | grep E1098`

### <a id="e1099"></a>E1099 · 内部编译器错误

- 严重级: `error`
- JSON: `{"code":"E1099","title":"内部编译器错误","doc":"docs/DIAGNOSTICS.md#e1099"}`
- 查表: `mazc --list-error-codes | grep E1099`

### <a id="e2001"></a>E2001 · 直译后端不支持该合法构造 (回退 C)

- 严重级: `note (后端不支持见 E2001; 内部错误见 E1099)`
- JSON: `{"code":"E2001","title":"直译后端不支持该合法构造 (回退 C)","doc":"docs/DIAGNOSTICS.md#e2001"}`
- 查表: `mazc --list-error-codes | grep E2001`

### <a id="e3001"></a>E3001 · 源文件打不开

- 严重级: `error`
- JSON: `{"code":"E3001","title":"源文件打不开","doc":"docs/DIAGNOSTICS.md#e3001"}`
- 查表: `mazc --list-error-codes | grep E3001`

### <a id="e3002"></a>E3002 · 临时文件创建失败

- 严重级: `error`
- JSON: `{"code":"E3002","title":"临时文件创建失败","doc":"docs/DIAGNOSTICS.md#e3002"}`
- 查表: `mazc --list-error-codes | grep E3002`

### <a id="e3003"></a>E3003 · 输出文件创建失败

- 严重级: `error`
- JSON: `{"code":"E3003","title":"输出文件创建失败","doc":"docs/DIAGNOSTICS.md#e3003"}`
- 查表: `mazc --list-error-codes | grep E3003`

### <a id="e3004"></a>E3004 · 自动构建运行时库失败

- 严重级: `error`
- JSON: `{"code":"E3004","title":"自动构建运行时库失败","doc":"docs/DIAGNOSTICS.md#e3004"}`
- 查表: `mazc --list-error-codes | grep E3004`

### <a id="e3005"></a>E3005 · 未知输入文件类型

- 严重级: `error`
- JSON: `{"code":"E3005","title":"未知输入文件类型","doc":"docs/DIAGNOSTICS.md#e3005"}`
- 查表: `mazc --list-error-codes | grep E3005`

### <a id="e3006"></a>E3006 · 该模式只支持单个输入

- 严重级: `error`
- JSON: `{"code":"E3006","title":"该模式只支持单个输入","doc":"docs/DIAGNOSTICS.md#e3006"}`
- 查表: `mazc --list-error-codes | grep E3006`

### <a id="e3007"></a>E3007 · 未知命令行选项

- 严重级: `error`
- JSON: `{"code":"E3007","title":"未知命令行选项","doc":"docs/DIAGNOSTICS.md#e3007"}`
- 查表: `mazc --list-error-codes | grep E3007`

### <a id="e3008"></a>E3008 · 路径不安全

- 严重级: `error`
- JSON: `{"code":"E3008","title":"路径不安全","doc":"docs/DIAGNOSTICS.md#e3008"}`
- 查表: `mazc --list-error-codes | grep E3008`

### <a id="e3010"></a>E3010 · WASM 沙箱不支持 freestanding 内核

- 严重级: `error`
- JSON: `{"code":"E3010","title":"WASM 沙箱不支持 freestanding 内核","doc":"docs/DIAGNOSTICS.md#e3010"}`
- 查表: `mazc --list-error-codes | grep E3010`

### <a id="e4001"></a>E4001 · C 工具链编译失败

- 严重级: `error`
- JSON: `{"code":"E4001","title":"C 工具链编译失败","doc":"docs/DIAGNOSTICS.md#e4001"}`
- 查表: `mazc --list-error-codes | grep E4001`

### <a id="e4002"></a>E4002 · LLVM/OBJ 后端工具缺失

- 严重级: `error`
- JSON: `{"code":"E4002","title":"LLVM/OBJ 后端工具缺失","doc":"docs/DIAGNOSTICS.md#e4002"}`
- 查表: `mazc --list-error-codes | grep E4002`

### <a id="e4003"></a>E4003 · 链接失败

- 严重级: `error`
- JSON: `{"code":"E4003","title":"链接失败","doc":"docs/DIAGNOSTICS.md#e4003"}`
- 查表: `mazc --list-error-codes | grep E4003`

### <a id="e5001"></a>E5001 · 内存分配失败

- 严重级: `error`
- JSON: `{"code":"E5001","title":"内存分配失败","doc":"docs/DIAGNOSTICS.md#e5001"}`
- 查表: `mazc --list-error-codes | grep E5001`
