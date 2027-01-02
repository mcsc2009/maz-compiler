#!/usr/bin/env python3
# M1S5: 中英双文文档断言 —— 能力矩阵三态、诊断表、版本口径、旧数字。
# 纯静态核对, 不编译任何东西; CI 可对文档状态做快照。
import os, sys, re, importlib.util

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def read(p):
    with open(os.path.join(ROOT, p), encoding='utf-8') as f:
        return f.read()


def main():
    ok = True

    def check(name, cond, detail=''):
        nonlocal ok
        ok &= bool(cond)
        print('%-66s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

    docs = {
        'zh': [read('README.md'), read('README_Windows.md'), read('docs/LANGUAGE.md')],
        'en': [read('README.en.md'), read('README_Windows.en.md'), read('docs/LANGUAGE.en.md')],
    }
    rz, re_ = read('README.md'), read('README.en.md')
    lz, le = read('docs/LANGUAGE.md'), read('docs/LANGUAGE.en.md')
    diag = read('docs/DIAGNOSTICS.md')
    csrc = read('mazc.c')
    ci = read('.github/workflows/ci.yml')

    # ci_run 清单 (runner 是唯一权威清单)
    spec = importlib.util.spec_from_file_location('ci_run', os.path.join(ROOT, 'tools', 'ci_run.py'))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    suite = m.TESTS

    # ---------- A. 六份文档与 M1 基线提示 ----------
    check('A01 中英双文 6 份文档齐备',
          all(len(x) > 1000 for d in docs.values() for x in d))
    check('A02 六份文档顶部均含 M1「可信」基线口径',
          all(x.count('M1') >= 1 for d in docs.values() for x in d))
    check('A03 中英双文版本状态指向 README 版本历史',
          'README 版本历史' in lz and 'README version history' in le)

    # ---------- B. 能力矩阵三态 ----------
    check('B01 README 中英都有三态定义 (原生支持 / 回退 C / 不支持)',
          '原生支持 / 回退 C / 不支持' in rz
          and 'native / C fallback / unsupported' in re_)
    check('B02 三态矩阵逐项绑定回归脚本 (中英各 ≥10 行)',
          len(re.findall(r'^\| .*\|.*`test_.*\.py`', rz, re.M)) >= 10
          and len(re.findall(r'^\| .*\|.*`test_.*\.py`', re_, re.M)) >= 10)
    for name in ('test_semantic_check.py', 'test_diagnostics.py',
                 'test_target_dispatch.py', 'test_doc_matrix.py',
                 'test_compile_cmd_https.py', 'test_icon_assets.py',
                 'test_code_size_limit.py', 'test_heap_builder.py',
                 'test_stdlib_matrix.py'):
        check('B03 三态绑定脚本 %s 在双文与 CI 清单中' % name,
              name in rz and name in re_ and name in suite)
    check('B04 三态边界由 E2001 / E1099 划定 (中英口径一致)',
          'E2001' in rz and 'E1099' in rz and 'E2001' in re_ and 'E1099' in re_)
    check('B05 LANGUAGE 中英四路径表补三态读法与绑定脚本',
          '原生支持 / 回退 C / 不支持' in lz and 'test_doc_matrix.py' in lz
          and 'native / C fallback / unsupported' in le and 'test_doc_matrix.py' in le)
    check('B06 CI 清单含 S1/S2/S3 critical 三项',
          m.CRITICAL <= set(suite) and 'ci_run.py --full' in ci)

    # ---------- C. 诊断表与稳定契约 ----------
    for tag, z, e in (('README', rz, re_), ('LANGUAGE', lz, le)):
        check('C01 %s 中英诊断表含 E1090–E1095 / E1099' % tag,
              all(x in z for x in ('E1090', 'E1094', 'E1095', 'E1099'))
              and all(x in e for x in ('E1090', 'E1094', 'E1095', 'E1099')))
        check('C02 %s 中英引用 --error-format=json 与 E 码索引文档' % tag,
              '--error-format=json' in z and 'docs/DIAGNOSTICS.md' in z
              and '--error-format=json' in e and 'docs/DIAGNOSTICS.md' in e)
        check('C03 %s 中英写明 severity 三值' % tag,
              'error` / `warning` / `note`' in z and '`error` / `warning` / `note`' in e)
    check('C04 默认文本契约示例 编译器小姐[error][E1090][3:20] 双文一致',
          '编译器小姐[error][E1090][3:20]' in rz and '编译器小姐[error][E1090][3:20]' in re_)
    check('C05 docs/DIAGNOSTICS.md 覆盖 g_ecodes[] 全部条目',
          all(('id="e%04d"' % int(c)) in diag
              for c in re.findall(r'\{\s*(\d+),\s*"', csrc[csrc.index('g_ecodes[]'):csrc.index('g_necodes')])))
    check('C06 诊断文档含 E1094/E1095 专属条目',
          'E1094 · 目标架构不支持' in diag and 'E1095 · 产物文件头' in diag)
    check('C07 沙雕文案永久保留、无 --fun 可用开关宣告',
          '恒定保留、无开关' in rz and 'always on with no switch' in re_
          and '--fun 趣味模式' not in rz and '--fun' not in ci)

    # ---------- D. 版本口径 ----------
    commits = ('35dc753', '84528c2', '082c959', '28e589c',
               'c4e9f12', '621973c', 'b437e37')
    check('D01 版本历史中英双文补齐 M1 七个提交',
          all(c in rz for c in commits) and all(c in re_ for c in commits))
    check('D02 状态口径段存在; Release 停更于 v1.1.0, 产物走 release/ 主干',
          '主线提交即视为已发布' in rz and 'GitHub Release 自 v1.1.0 起停更' in rz
          and 'v1.1.0 是最新、也是最后一个 GitHub Release' in rz and 'release/' in rz
          and 'a mainline commit is considered released' in re_
          and 'GitHub Releases are frozen at v1.1.0' in re_
          and 'the latest and last GitHub Release' in re_ and 'release/' in re_)
    check('D03 不出现「未发布 / unreleased / not yet released」字样',
          not re.search(r'未发布|unreleased|not yet released', '\n'.join([rz, re_, lz, le])))
    # GitHub Release 自 v1.1.0 起停更; v1.2.0 走 release/ 主干交付, 不是 Release。
    # 防线: 双文版本历史必须记 v1.2.0, 且不把它或后续里程碑
    # (v1.3.0 / v2.0.0) 写成 GitHub Release / 本次发布 / 最新 Release。
    # 规划性提及 (分步计划稿) 不在本断言范围内。
    check('D04 v1.2.0 走 release/ 主干; 不编造 v1.2.0/v1.3.0/v2.0.0 的 Release',
          '| **v1.2.0** | `master` |' in rz and '| **v1.2.0** | `master` |' in re_
          and '`5ebc4b5`' in rz and '`5ebc4b5`' in re_  # 历史资产提交栏 (S13)
          and not re.search(r'v1\.2\.0.{0,24}(是最新 GitHub Release|本次发布|已发布 Release)', rz)
          and not re.search(r'v1\.2\.0.{0,48}(is the latest GitHub Release|this release|is released)', re_)
          and not re.search(r'v1\.3\.0.{0,24}(已发布|本次发布|最新 GitHub Release)', rz)
          and not re.search(r'v2\.0\.0.{0,24}(已发布|本次发布|最新 GitHub Release)', rz)
          and not re.search(r'v1\.3\.0.{0,48}(is released|this release|the latest GitHub Release)', re_)
          and not re.search(r'v2\.0\.0.{0,48}(is released|this release|the latest GitHub Release)', re_))

    # ---------- E. 旧数字与 CI 清单一致性 ----------
    check('E01 回归套数 = ci_run 清单长度 (中英双文)',
          ('**%d 套回归脚本**' % len(suite)) in rz
          and ('**%d self-contained regression suites**' % len(suite)) in re_)
    check('E02 README 中英表格覆盖 CI 清单全部脚本',
          all(n in rz and n in re_ for n in suite))
    stale = ('16 套回归', '16 self-contained', '11 个宿主 import',
             '11 host imports', 'linux/windows/macos/arm64/riscv64')
    check('E03 无过时数字/目标清单表述',
          not any(x in '\n'.join([rz, re_, lz, le]) for x in stale))
    check('E04 WASM import 口径同步为 13',
          '13 个宿主 import' in rz and '13 host imports' in re_)
    check('E06 项目清单章节与 E1097/E1098 锚点 (S14)',
          '## 23. 项目清单与模块搜索路径' in rz and '## 23. Project Manifest' in re_
          and 'E1097' in rz and 'E1098' in rz
          and 'id="e1097"' in diag and 'id="e1098"' in diag
          and 'test_manifest.py' in suite)
    check('E07 S15 单命令 build / 离线锁 / 示例项目有文档与回归覆盖',
          '### 单命令 build 与离线锁（S15）' in rz
          and '### Single-command build and offline lock (S15)' in re_
          and 'maz.lock' in rz and 'maz.lock' in re_
          and 'mazc build --locked' in rz and 'mazc build --locked' in re_
          and 'test_project_build.py' in suite
          and os.path.exists(os.path.join(ROOT, 'examples', 'demo-project', 'maz.lock'))
          and os.path.exists(os.path.join(ROOT, 'examples', 'demo-project', 'README.md')))
    check('E05 --target 支持清单口径中英一致 (E1094 / E1095)',
          'linux-x86_64` / `windows-x86_64` / `wasm32`' in rz
          and 'E1094' in rz and 'E1095' in rz
          and 'E1094' in re_ and 'E1095' in re_)

    print('-' * 100)
    print('结果: %s —— M1S5 中英双文文档三态/诊断表/版本口径有静态断言覆盖'
          % ('全部通过' if ok else '有失败项'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
