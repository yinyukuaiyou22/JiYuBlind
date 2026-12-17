#!/usr/bin/env node
'use strict';
// JiYuBlind 发布/签名工具（只用 Node 内置模块，Node 20+）
//
// 用法:
//   node tools/jyb-release.js keygen --out .release-keys --header NoMoreCapture-main/NoMoreCapture/update_keys.h
//   node tools/jyb-release.js sign --exe dist/.../JiYuBlind.exe --version 1.2.0 --channel friends --arch x64 \
//        --key .release-keys/private.pem --out-dir .release/jyb-1.2.0-x64 [--min-version 1.2.0] [--notes "..."] [--notice "..."]
//   node tools/jyb-release.js publish --release-dir .release/jyb-1.2.0-x64 --exe dist/.../JiYuBlind.exe \
//        --base https://jyb-ingest.enzonic.dev --admin-key <key> [--dry-run]
//   node tools/jyb-release.js list --base ... --admin-key ...
//   node tools/jyb-release.js deactivate --base ... --admin-key ... --channel friends --arch x64 --version 1.2.0
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');

function argMap(argv) {
  const out = {};
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a.startsWith('--')) {
      const k = a.slice(2);
      const next = argv[i + 1];
      if (next === undefined || next.startsWith('--')) out[k] = true;
      else { out[k] = next; i++; }
    }
  }
  return out;
}

function die(msg) {
  console.error('错误: ' + msg);
  process.exit(1);
}

function sha256File(p) {
  const data = fs.readFileSync(p);
  return { sha256: crypto.createHash('sha256').update(data).digest('hex'), size: data.length, data };
}

function b64urlToHex(s, bytes = 32) {
  const buf = Buffer.from(s, 'base64url');
  if (buf.length !== bytes) die('公钥坐标长度不对: ' + buf.length);
  return buf.toString('hex');
}

function normalizeBase(base) {
  let b = String(base || '').trim().replace(/\/+$/, '');
  if (b.endsWith('/ingest')) b = b.slice(0, -'/ingest'.length);
  return b;
}

function validSemver(v) {
  return typeof v === 'string' && /^\d{1,6}\.\d{1,6}\.\d{1,6}$/.test(v);
}

function cmdKeygen(args) {
  const outDir = args.out || '.release-keys';
  fs.mkdirSync(outDir, { recursive: true });
  const { publicKey, privateKey } = crypto.generateKeyPairSync('ec', { namedCurve: 'prime256v1' });
  const privPem = privateKey.export({ type: 'pkcs8', format: 'pem' });
  const pubPem = publicKey.export({ type: 'spki', format: 'pem' });
  const jwk = publicKey.export({ format: 'jwk' });
  const xHex = b64urlToHex(jwk.x);
  const yHex = b64urlToHex(jwk.y);
  const privPath = path.join(outDir, 'private.pem');
  const pubPath = path.join(outDir, 'public.pem');
  if (fs.existsSync(privPath) || fs.existsSync(pubPath)) {
    if (!args.force) die(`已存在密钥文件 ${privPath}，如需覆盖加 --force`);
  }
  fs.writeFileSync(privPath, privPem, { mode: 0o600 });
  fs.writeFileSync(pubPath, pubPem);
  const header = `#pragma once
// 由 tools/jyb-release.js keygen 生成，只包含公钥。私钥在 .release-keys/ 不要提交。
// ECDSA P-256 (prime256v1) 公钥坐标，大端 32 字节 hex。
#define JYB_UPDATE_PUBKEY_X "${xHex}"
#define JYB_UPDATE_PUBKEY_Y "${yHex}"
`;
  const headerPath = args.header || path.join('NoMoreCapture-main', 'NoMoreCapture', 'update_keys.h');
  fs.mkdirSync(path.dirname(headerPath), { recursive: true });
  fs.writeFileSync(headerPath, header);
  console.log('已生成密钥:');
  console.log('  私钥(务必离线备份，不要提交):', privPath);
  console.log('  公钥:', pubPath);
  console.log('  公钥头文件:', headerPath);
}

function cmdSign(args) {
  const exe = args.exe;
  if (!exe) die('缺少 --exe');
  const version = args.version;
  const channel = args.channel || 'friends';
  const arch = args.arch || 'x64';
  const keyPath = args.key || path.join('.release-keys', 'private.pem');
  if (!validSemver(version)) die('--version 必须是 x.y.z');
  if (!/^[a-z0-9][a-z0-9_-]{0,31}$/.test(channel)) die('--channel 不合法');
  if (arch !== 'x64' && arch !== 'x86') die('--arch 仅支持 x64/x86');
  if (!fs.existsSync(keyPath)) die('找不到私钥: ' + keyPath);
  if (!fs.existsSync(exe)) die('找不到 exe: ' + exe);

  const { sha256, size } = sha256File(exe);
  const manifest = {
    channel,
    arch,
    version,
    sha256,
    size,
    min_version: args['min-version'] && args['min-version'] !== true ? String(args['min-version']) : null,
    mandatory: args.mandatory === true || args.mandatory === '1' || args.mandatory === 'true',
    notes: args.notes && args.notes !== true ? String(args.notes) : '',
    notice: args.notice && args.notice !== true ? String(args.notice) : '',
    check_interval_min: args['check-interval-min'] && args['check-interval-min'] !== true
      ? Number(args['check-interval-min']) : 360,
    published_at: new Date().toISOString(),
  };
  if (manifest.min_version && !validSemver(manifest.min_version)) die('--min-version 必须是 x.y.z');
  const manifestBody = JSON.stringify(manifest);
  if (Buffer.byteLength(manifestBody, 'utf8') > 16384) die('清单过大');
  const privateKey = crypto.createPrivateKey(fs.readFileSync(keyPath));
  const sigBuf = crypto.sign('sha256', Buffer.from(manifestBody, 'utf8'), {
    key: privateKey,
    dsaEncoding: 'ieee-p1363',
  });
  const signature = sigBuf.toString('base64');
  const outDir = args['out-dir'] || path.join('.release', `jyb-${version}-${arch}`);
  fs.mkdirSync(outDir, { recursive: true });
  fs.writeFileSync(path.join(outDir, 'manifest.json'), manifestBody);
  fs.writeFileSync(path.join(outDir, 'signature.txt'), signature + '\n');
  // 记录 exe 绝对路径与相对路径，publish 用
  fs.writeFileSync(path.join(outDir, 'release.json'), JSON.stringify({
    exe: path.resolve(exe),
    manifest_body: manifestBody,
    signature,
  }, null, 2));
  console.log('已生成签名清单:', outDir);
  console.log('  version:', version, channel, arch, 'size:', size, 'sha256:', sha256);
  console.log('  signature:', signature);
}

async function adminRequest(base, adminKey, method, pathSuffix, body) {
  const url = normalizeBase(base) + pathSuffix;
  const headers = { 'X-JYB-Admin-Key': adminKey, 'Accept': 'application/json' };
  if (body !== undefined) headers['Content-Type'] = 'application/json';
  const res = await fetch(url, { method, headers, body: body !== undefined ? JSON.stringify(body) : undefined });
  const text = await res.text();
  if (!res.ok) die(`HTTP ${res.status}: ${text.slice(0, 500)}`);
  try { return JSON.parse(text); } catch { return text; }
}

async function cmdPublish(args) {
  const dir = args['release-dir'];
  const base = args.base || process.env.JYB_REPORT_BASE || '';
  const adminKey = args['admin-key'] || process.env.JYB_ADMIN_KEY || '';
  if (!dir) die('缺少 --release-dir');
  if (!base) die('缺少 --base 或 JYB_REPORT_BASE');
  if (!adminKey) die('缺少 --admin-key 或 JYB_ADMIN_KEY');
  const manifestBody = fs.readFileSync(path.join(dir, 'manifest.json'), 'utf8');
  const signature = fs.readFileSync(path.join(dir, 'signature.txt'), 'utf8').trim();
  const rel = JSON.parse(fs.readFileSync(path.join(dir, 'release.json'), 'utf8'));
  const exePath = args.exe || rel.exe;
  if (!fs.existsSync(exePath)) die('找不到 exe: ' + exePath);
  const manifest = JSON.parse(manifestBody);
  const { sha256, size, data } = sha256File(exePath);
  if (manifest.sha256 !== sha256 || Number(manifest.size) !== size) die('exe 与清单不一致，请重新 sign');
  const payload = {
    channel: manifest.channel,
    arch: manifest.arch,
    version: manifest.version,
    sha256,
    size,
    manifest_body: manifestBody,
    signature,
    exe_base64: data.toString('base64'),
  };
  if (args['dry-run']) {
    console.log('dry-run: 不上传。payload bytes=', JSON.stringify(payload).length,
      'version=', manifest.version, manifest.channel, manifest.arch, 'size=', size);
    return;
  }
  const r = await adminRequest(base, adminKey, 'POST', '/admin/releases', payload);
  console.log('发布成功:', JSON.stringify(r));
}

async function cmdList(args) {
  const base = args.base || process.env.JYB_REPORT_BASE || '';
  const adminKey = args['admin-key'] || process.env.JYB_ADMIN_KEY || '';
  if (!base || !adminKey) die('缺少 --base/--admin-key');
  const r = await adminRequest(base, adminKey, 'GET', '/admin/releases');
  console.log(JSON.stringify(r, null, 2));
}

async function cmdDeactivate(args) {
  const base = args.base || process.env.JYB_REPORT_BASE || '';
  const adminKey = args['admin-key'] || process.env.JYB_ADMIN_KEY || '';
  if (!base || !adminKey) die('缺少 --base/--admin-key');
  const { channel, arch, version } = args;
  if (!channel || !arch || !version) die('需要 --channel --arch --version');
  const r = await adminRequest(base, adminKey, 'PATCH', '/admin/releases', { channel, arch, version, active: false });
  console.log(JSON.stringify(r, null, 2));
}

async function main() {
  const [cmd, ...rest] = process.argv.slice(2);
  const args = argMap(rest);
  if (cmd === 'keygen') return cmdKeygen(args);
  if (cmd === 'sign') return cmdSign(args);
  if (cmd === 'publish') return cmdPublish(args);
  if (cmd === 'list') return cmdList(args);
  if (cmd === 'deactivate') return cmdDeactivate(args);
  die('用法: node tools/jyb-release.js <keygen|sign|publish|list|deactivate> [args]');
}

main().catch((e) => die(e.message));
