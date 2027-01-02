// maz wasm32-wasi 最小运行器 (M2S11)
// 用法: node tools/maz_wasi_run.js <module.wasm> [--dir=<preopen>]
// 与 tools/run_wasm.js 的区别: 本运行器不注入任何自定义 env import,
// 只提供标准 wasi_snapshot_preview1 —— 等价于 wasmtime/wasmer 的运行环境。
const fs = require('fs');
const path = require('path');
const { WASI } = require('wasi');

const file = process.argv[2];
if (!file) { console.error('用法: node maz_wasi_run.js <module.wasm> [--dir=...]'); process.exit(2); }
const buf = fs.readFileSync(file);
const dirArg = process.argv.find(a => a.startsWith('--dir='));
const dir = dirArg ? dirArg.slice(6) : process.cwd();

const mod = new WebAssembly.Module(buf);
// ABI 校验: custom section "maz_abi" 首字节为版本号
const abi = WebAssembly.Module.customSections(mod, 'maz_abi');
if (abi.length !== 1 || Buffer.from(abi[0])[0] !== 1) {
  console.error('maz: ABI 版本不匹配 (期望 maz_abi v1), 拒绝运行');
  process.exit(2);
}
const abiName = Buffer.from(abi[0]).slice(1).toString('utf8');
if (abiName !== 'wasi_snapshot_preview1') {
  console.error('maz: 该产物是 ' + abiName + ' 模式, 请用 tools/run_wasm.js');
  process.exit(2);
}

const wasi = new WASI({
  version: 'preview1',
  args: [file],
  env: {},
  preopens: { '.': path.resolve(dir) },
  returnOnExit: true,
});
const inst = new WebAssembly.Instance(mod, wasi.getImportObject());
// maz 导出 "main" (()->i32) 而非 WASI 的 "_start": 走 reactor 式 initialize
if (typeof wasi.initialize === 'function') wasi.initialize(inst);
const rc = inst.exports.main();
process.exitCode = rc | 0;
