// maz WASM 宿主 (供 tools/test_kernel.py 等回归脚本使用)
// 用法: node tools/run_wasm.js <module.wasm> [stdin...]
const fs = require('fs');
const file = process.argv[2];
const buf = fs.readFileSync(file);
let mem = null;
let stdinBuf = null, stdinPos = 0;
try { stdinBuf = fs.readFileSync(0); } catch (e) { stdinBuf = Buffer.alloc(0); }
function readLine() {
  if (stdinPos >= stdinBuf.length) return null;
  let end = stdinPos;
  while (end < stdinBuf.length && stdinBuf[end] !== 0x0A) end++;
  let s = stdinBuf.slice(stdinPos, end).toString('utf8');
  stdinPos = end < stdinBuf.length ? end + 1 : end;
  if (s.endsWith('\r')) s = s.slice(0, -1);
  return s;
}
function writeStr(addr, str) {
  const b = Buffer.from(str, 'utf8');
  b.copy(Buffer.from(mem.buffer), Number(addr));
  return b.length;
}
const imports = { env: {
  print_i64: (v) => process.stdout.write(String(BigInt.asIntN(64, v))),
  print_str: (p, l) => process.stdout.write(Buffer.from(mem.buffer, Number(p), Number(l)).toString('utf8')),
  newline: () => process.stdout.write('\n'),
  print_f64: (v) => process.stdout.write(String(v)),
  scan_str: (p, cap) => {
    const line = readLine();
    return line === null ? -1n : BigInt(writeStr(p, line));
  },
  scan_int: () => {
    const line = readLine();
    if (line === null) return 0n;
    return BigInt.asIntN(64, BigInt(parseInt(line.trim(), 10) || 0));
  },
  readfile: (pp, pl, bp, cap) => {
    const path = Buffer.from(mem.buffer, Number(pp), Number(pl)).toString('utf8');
    try {
      const data = fs.readFileSync(path);
      const n = Math.min(data.length, Number(cap));
      data.slice(0, n).copy(Buffer.from(mem.buffer), Number(bp));
      return BigInt(n);
    } catch (e) { return -1n; }
  },
  writefile: (pp, pl, vp, vl) => {
    const path = Buffer.from(mem.buffer, Number(pp), Number(pl)).toString('utf8');
    /* P0.5 writefile 长链: vl==-1 表示链首截断, 其余调用追加 (依次写入各项) */
    if (vl === -1n) { fs.writeFileSync(path, Buffer.alloc(0)); return; }
    const val = Buffer.from(mem.buffer, Number(vp), Number(vl));
    fs.appendFileSync(path, val);
  },
  itoa: (v, bp, cap) => BigInt(writeStr(bp, String(BigInt.asIntN(64, v)))),
  ftoa: (v, bp, cap) => BigInt(writeStr(bp, String(v))),
  https_get: (pp, pl, bp, cap) => wasmHttps('GET', pp, pl, bp, cap),
  https_post: (pp, pl, bp, cap) => wasmHttps('POST', pp, pl, bp, cap),
  filesize: (pp, pl) => {
    const path = Buffer.from(mem.buffer, Number(pp), Number(pl)).toString('utf8');
    try { return BigInt(fs.statSync(path).size); } catch (e) { return 0n; }
  },
}};
// https_* 直译后端的宿主通道: 与 readfile/writefile 同构, 由宿主发真实 HTTP 请求,
// 把响应体写进线性内存缓冲并返回长度 (WASM 沙箱本身不开 socket)。
function wasmHttps(method, pp, pl, bp, cap) {
  const url = Buffer.from(mem.buffer, Number(pp), Number(pl)).toString('utf8');
  // 同步请求: WASM import 必须是同步的, 用子进程 curl 完成; 失败返回 0。
  try {
    const out = require('child_process').execFileSync('curl',
      ['-sS', '-L', '-X', method, url], { maxBuffer: Number(cap) });
    const n = Math.min(out.length, Number(cap));
    out.slice(0, n).copy(Buffer.from(mem.buffer), Number(bp));
    return BigInt(n);
  } catch (e) { return 0n; }
}
const mod = new WebAssembly.Module(buf);
const inst = new WebAssembly.Instance(mod, imports);
mem = inst.exports.memory;
inst.exports.main();
