#!/usr/bin/env python3
# compile_cmd 编译期挂点 + https_* 禁长链后交给直译后端 的回归。
# 自包含: 临时目录内编译 mazc / libmaz.a / 本地 HTTP server, 不污染仓库。
import os, sys, re, shutil, socketserver, threading, subprocess, tempfile
import http.server

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST_CC = 'gcc'
PY = sys.executable


def main():
    tmp = tempfile.mkdtemp(prefix='maz_cc_https_')
    ok = True
    skipped = []
    try:
        env = dict(os.environ)
        env['PATH'] = '/data/workspace/mingw-bin:/data/workspace/mingw-root/usr/bin:' + env.get('PATH', '')
        # C 回退路径要真链 libcurl (maz_portable.h 默认 MAZ_NET_LIBS),
        # 开发头与 .so 在离线解包目录里, 显式挂到编译器搜索路径。
        inc = '/data/workspace/rel_include/usr/include'
        lib = '/data/workspace/rel_include/usr/lib/x86_64-linux-gnu'
        if os.path.isdir(inc):
            env['CPATH'] = inc + ':' + inc + '/x86_64-linux-gnu' + ':' + env.get('CPATH', '')
            env['LIBRARY_PATH'] = lib + ':' + env.get('LIBRARY_PATH', '')

        def run(args, **kw):
            return subprocess.run(args, cwd=tmp, env=env, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, **kw)

        def w(name, text):
            with open(os.path.join(tmp, name), 'w', encoding='utf-8') as f:
                f.write(text)

        def check(name, cond, detail=''):
            nonlocal ok
            ok &= bool(cond)
            print('%-58s %-5s %s' % (name, 'OK' if cond else 'FAIL', detail))

        mazc = os.path.join(tmp, 'mazc')
        r = run([HOST_CC, '-O2', '-std=c99', '-w', '-D_GNU_SOURCE',
                 os.path.join(ROOT, 'mazc.c'), '-o', mazc, '-lm'])
        if r.returncode:
            print('编译 mazc 失败:\n' + r.stderr[-2000:]); return 1
        # C 回退用运行时库 (无 curl 时 https 桩会返回空, 该项记 SKIP)
        rt_o = os.path.join(tmp, 'maz_runtime.o')
        lib = os.path.join(tmp, 'libmaz.a')
        curl_ok = False
        r = run([HOST_CC, '-c', '-O2', '-std=gnu99', '-w', '-DMAZ_ENABLE_CURL=1',
                 '-DMAZ_ENABLE_OPENSSL=0', os.path.join(ROOT, 'maz_runtime.c'), '-o', rt_o])
        if r.returncode == 0:
            r2 = run(['ar', 'rcs', lib, rt_o])
            curl_ok = r2.returncode == 0
        if curl_ok:
            shutil.copy(os.path.join(ROOT, 'maz_runtime.h'), tmp)
            shutil.copy(os.path.join(ROOT, 'maz_runtime.c'), tmp)

        # ---------- 本地 HTTP server ----------
        class H(http.server.BaseHTTPRequestHandler):
            def _reply(self, b):
                self.send_response(200); self.send_header('Content-Length', str(len(b)))
                self.end_headers(); self.wfile.write(b)
            def do_GET(self): self._reply(b'MAZ-HTTPS-OK\n')
            def do_POST(self): self._reply(b'MAZ-POST-OK\n')
            def log_message(self, *a): pass
        srv = socketserver.TCPServer(('127.0.0.1', 0), H)
        port = srv.server_address[1]
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        url = 'http://127.0.0.1:%d/x' % port

        # ---------- A. compile_cmd 编译期挂点 ----------
        w('hello.c', '#include <stdio.h>\nint main(int c,char**v){(void)c;(void)v;'
                     'printf("7\\n8\\n3.5\\n");return 0;}\n')
        w('cc.sh', '#!/bin/sh\ntouch ' + os.path.join(tmp, 'sentinel') + '\n'
                   'gcc -x c "$1" -o "$2"\n')
        w('fail.sh', '#!/bin/sh\nexit 3\n')
        tmpl = 'sh ' + os.path.join(tmp, 'cc.sh') + ' %s %o'
        maz = '''set CC <== ("/usr/bin/gcc") ==> ("%s").
main {
  create a(int),a(long),a(double).
  let CC run ("%s") {
    in <== a(int) <== a(long) <== a(double).
  }
  out ==> a(int) ==> "," ==> a(long) ==> "," ==> a(double) ==> next.
}
''' % (tmpl, os.path.join(tmp, 'hello.c'))
        w('cc.maz', maz)

        def comp(src, out, extra=()):
            return run([mazc, '--allow-runtime', src, '-o', out, *extra])

        r = comp('cc.maz', 'cc_elf')
        check('A01 编译期编译挂点: 直译 ELF 编译成功, 无 E2001',
              r.returncode == 0 and 'E2001' not in r.stderr
              and os.path.exists(os.path.join(tmp, 'cc_elf')), r.stderr.strip()[:160])
        check('A02 编译步骤确实在编译期执行 (sentinel 落地)',
              os.path.exists(os.path.join(tmp, 'sentinel')))
        e = run(['./cc_elf'])
        check('A03 ELF 直译产物输出 7,8,3.5', e.stdout.strip() == '7,8,3.5',
              repr(e.stdout.strip()[:80]))
        if curl_ok:
            c = comp('cc.maz', 'cc_c', ('--force-c',))
            e2 = run(['./cc_c']) if c.returncode == 0 else None
            check('A04 C 回退同等输出', e2 is not None and e2.stdout.strip() == '7,8,3.5',
                  (c.stderr + (e2.stderr if e2 else ''))[-160:])
        else:
            skipped.append('A04 C 回退 (环境无 libcurl 开发库)')
        p = comp('cc.maz', 'cc_pe.exe', ('--target', 'windows-x86_64'))
        check('A05 PE 直译编译成功, 不回退 C',
              p.returncode == 0 and 'E2001' not in p.stderr
              and os.path.exists(os.path.join(tmp, 'cc_pe.exe')), p.stderr.strip()[:160])
        r2 = run([mazc, 'cc.maz', '-o', 'cc_no'])
        check('A06 无 --allow-runtime 仍 E1077',
              'E1077' in r2.stderr, r2.stderr.strip()[:120])
        w('bad_tmpl.maz', maz.replace('%s %o', '%s'))
        r3 = comp('bad_tmpl.maz', 'bad1')
        check('A07 模板缺 %o 报 E1088 且不连锁误报',
              'E1088' in r3.stderr and 'E1075' not in r3.stderr, r3.stderr.strip()[:160])
        w('fail.maz', maz.replace(tmpl, 'sh ' + os.path.join(tmp, 'fail.sh') + ' %s %o'))
        r4 = comp('fail.maz', 'bad2')
        check('A08 编译步骤失败报 E1089 + 真实退出码',
              'E1089' in r4.stderr and '返回 3' in r4.stderr, r4.stderr.strip()[:180])
        w('danger.maz', maz.replace(tmpl, 'gcc -x c %s -o %o ; rm -rf /'))
        r5 = comp('danger.maz', 'bad3')
        check('A09 危险字符模板 E1075, 未执行命令',
              'E1075' in r5.stderr, r5.stderr.strip()[:160])
        # 变量形式 run + 编译命令 → E1088
        w('var.maz', '''set CC <== ("/usr/bin/gcc") ==> ("%s").
main {
  create a(int),s(txt).
  s(txt) <== "x".
  let CC run (s(txt)) { in <== a(int). }
}
''' % tmpl)
        r6 = comp('var.maz', 'bad4')
        check('A10 编译命令模板下 run 变量形式报 E1088',
              'E1088' in r6.stderr, r6.stderr.strip()[:160])
        # 跨函数不可见 (变量形式 set 在 main 内, 别函数里 let run)
        w('scope.maz', '''main {
  create s(txt).
  set V <== (s(txt)).
}
function other() -> int {
  create a(int).
  let V run ("hello.c") { in <== a(int). }
  return a(int).
}
''')
        r7 = comp('scope.maz', 'bad5')
        check('A11 变量形式别名跨函数不可见 (E1070)',
              'E1070' in r7.stderr, r7.stderr.strip()[:160])
        csrc = open(os.path.join(ROOT, 'mazc.c'), encoding='utf-8').read()
        check('A12 挂点已实现: runtime_compile_step + 注册表存模板',
              'runtime_compile_step' in csrc
              and 'g_runtime_aliases[i].compile_cmd = compile_cmd' in csrc)
        check('A13 编译命令模板与路径审计同源 (path_is_safe)',
              re.search(r'runtime_compile_step[\s\S]{0,400}path_is_safe\(tmpl\)', csrc) is not None)

        # ---------- B. https_* 禁长链 + 直译后端 ----------
        def https_src(kind='https_get', chain='s(txt)'):
            return 'main {\n  create s(txt),t(txt).\n  %s "%s" <== %s.\n  out ==> s(txt) ==> next.\n}\n' % (kind, url, chain)
        w('h.maz', https_src())
        w('hp.maz', https_src('https_post'))
        r = run([mazc, 'h.maz', '-o', 'h_elf'])
        check('B01 https_get ELF 直译成功, 无 E2001',
              r.returncode == 0 and 'E2001' not in r.stderr, r.stderr.strip()[:160])
        e = run(['./h_elf'])
        check('B02 ELF 直译真发 HTTP 请求并回填 body',
              e.stdout.strip() == 'MAZ-HTTPS-OK', repr(e.stdout.strip()[:80]))
        r = run([mazc, 'hp.maz', '-o', 'hp_elf']); e = run(['./hp_elf'])
        check('B03 https_post ELF 直译输出 MAZ-POST-OK',
              r.returncode == 0 and e.stdout.strip() == 'MAZ-POST-OK',
              (r.stderr + e.stdout).strip()[:160])
        r = run([mazc, '--target', 'wasm', 'h.maz', '-o', 'h.wasm'])
        wasm_ok = r.returncode == 0 and os.path.exists(os.path.join(tmp, 'h.wasm'))
        check('B04 WASM 直译产出 .wasm', wasm_ok, r.stderr.strip()[:160])
        if wasm_ok:
            e = run(['node', os.path.join(ROOT, 'tools/run_wasm.js'), 'h.wasm'])
            check('B05 WASM 宿主 https_get 输出一致',
                  e.stdout.strip() == 'MAZ-HTTPS-OK', (e.stdout + e.stderr).strip()[:160])
            r = run([mazc, '--target', 'wasm', 'hp.maz', '-o', 'hp.wasm'])
            e = run(['node', os.path.join(ROOT, 'tools/run_wasm.js'), 'hp.wasm'])
            check('B06 WASM 宿主 https_post 输出一致',
                  r.returncode == 0 and e.stdout.strip() == 'MAZ-POST-OK',
                  (e.stdout + e.stderr).strip()[:160])
        r = run([mazc, '--target', 'windows-x86_64', 'h.maz', '-o', 'h.exe'])
        check('B07 PE 直译编译成功, 不回退 C',
              r.returncode == 0 and 'E2001' not in r.stderr, r.stderr.strip()[:160])
        if curl_ok:
            r = run([mazc, '--force-c', 'h.maz', '-o', 'h_c'])
            e = run(['./h_c']) if r.returncode == 0 else None
            check('B08 C 回退路径仍可用且输出一致',
                  e is not None and e.stdout.strip() == 'MAZ-HTTPS-OK',
                  (r.stderr[:120] + (e.stderr[:120] if e else '')))
        else:
            skipped.append('B08 C 回退 https (环境无 libcurl 开发库)')
        w('hl.maz', https_src(chain='s(txt) <== t(txt)'))
        r = run([mazc, 'hl.maz', '-o', 'hl'])
        check('B09 长链报 E1087, 不产出目标',
              'E1087' in r.stderr and not os.path.exists(os.path.join(tmp, 'hl')),
              r.stderr.strip()[:160])
        w('ht.maz', https_src(chain='s(int)'))
        r = run([mazc, 'ht.maz', '-o', 'ht'])
        check('B10 非 txt 类型项同样 E1087', 'E1087' in r.stderr, r.stderr.strip()[:160])
        native = open(os.path.join(ROOT, 'maz_native.h'), encoding='utf-8').read()
        hh = open(os.path.join(ROOT, 'maz_native_helpers.h'), encoding='utf-8').read()
        wh = open(os.path.join(ROOT, 'maz_native_helpers_win.h'), encoding='utf-8').read()
        js = open(os.path.join(ROOT, 'tools/run_wasm.js'), encoding='utf-8').read()
        check('B11 NW_IMPORTS 13 且宿主实现 https_get/post',
              '#define NW_IMPORTS 13' in native and 'wasmHttps' in js
              and '"https_get"' in native and '"https_post"' in native)
        check('B12 两份 blob 头 37 入口且 MH_IDX_HTTPS=26 (S8+ 7 项 + S10 3 项)',
              'MH_IDX_HTTPS = 26' in hh and 'MH_COUNT = 37' in hh
              and 'MAZ_HELPER_WIN_COUNT 37' in wh)
        check('B13 helper 源码含 mh_https (ELF 裸 syscall / PE 复用 IAT)',
              'mh_https' in open(os.path.join(ROOT, 'maz_native_helpers.c'), encoding='utf-8').read()
              and 'mh_https' in open(os.path.join(ROOT, 'maz_native_helpers_win.c'), encoding='utf-8').read())
        mh = re.search(r'case STMT_IN: case STMT_READFILE: case STMT_WRITEFILE:([\s\S]{0,1200}?)break;', native)
        check('B14 nc_check_stmt 允许 https, 不再回退 C',
              mh is not None and 'STMT_HTTPS_GET' in mh.group(0)
              and 'mh_https' in mh.group(0))
        check('B15 前端解析处登记 E1087 禁长链',
              re.search(r'parse_io_chain\(s, TOK_ARROW_L, 1\);[\s\S]{0,900}1087', csrc) is not None)
        # blob 头与当前 helper 源码重生成结果一致
        hobj = os.path.join(tmp, 'h.o'); hhdr = os.path.join(tmp, 'h.h')
        g1 = run([HOST_CC, '-c', '-O2', '-fno-builtin', '-fno-stack-protector', '-fno-pic',
                  '-mno-red-zone', '-ffunction-sections', '-fdata-sections',
                  '-fno-reorder-blocks-and-partition',
                  os.path.join(ROOT, 'maz_native_helpers.c'), '-o', hobj])
        if g1.returncode == 0:
            g1 = run([PY, os.path.join(ROOT, 'gen_helpers.py'), hobj, hhdr])
        check('B16 ELF blob 头与 helper 源码一致',
              g1.returncode == 0 and open(hhdr, 'rb').read()
              == open(os.path.join(ROOT, 'maz_native_helpers.h'), 'rb').read(),
              g1.stderr.strip()[:160])
        wobj = os.path.join(tmp, 'hw.o'); whdr = os.path.join(tmp, 'hw.h')
        gw = run(['x86_64-w64-mingw32-gcc', '-c', '-O2', '-fno-builtin', '-fno-stack-protector',
                  '-ffunction-sections', '-fdata-sections',
                  '-fno-reorder-blocks-and-partition',
                  os.path.join(ROOT, 'maz_native_helpers_win.c'), '-o', wobj])
        if gw.returncode == 0:
            gw = run([PY, os.path.join(ROOT, 'gen_helpers_win.py'), wobj, whdr])
        check('B17 PE blob 头与 helper 源码一致',
              gw.returncode == 0 and os.path.exists(whdr)
              and open(whdr, 'rb').read() == open(os.path.join(ROOT, 'maz_native_helpers_win.h'), 'rb').read(),
              gw.stderr.strip()[:160])

        srv.shutdown()
        print()
        if skipped:
            print('SKIP: ' + '; '.join(skipped))
        print('结果: ' + ('全部通过 —— compile_cmd 挂点与 https_* 直译有回归覆盖'
                        if ok else '有失败项'))
        return 0 if ok else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
