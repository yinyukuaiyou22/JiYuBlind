// Generate an isolated test keypair and signed update manifests for test_update.c.
// Usage: node gen_update_vectors.js <x64|x86> <outdir>
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');

const arch = process.argv[2] || 'x64';
const outdir = process.argv[3];
if (!outdir) {
  console.error('usage: node gen_update_vectors.js <x64|x86> <outdir>');
  process.exit(2);
}

const { publicKey, privateKey } = crypto.generateKeyPairSync('ec', { namedCurve: 'prime256v1' });
const jwk = publicKey.export({ format: 'jwk' });
const pubX = Buffer.from(jwk.x, 'base64url').toString('hex');
const pubY = Buffer.from(jwk.y, 'base64url').toString('hex');

// Deterministic fake executable payload used by the download stub.
let exe = 'JYB-TEST-EXE-CONTENT-';
for (let i = 0; i < 512; i++) exe += String.fromCharCode(65 + (i % 26));
const exeBuf = Buffer.from(exe, 'utf8');
const exeSha = crypto.createHash('sha256').update(exeBuf).digest('hex');

// Read the release version independently of the production comparison code.
const headerPath = path.join(__dirname, '../NoMoreCapture-main/NoMoreCapture/telemetry.h');
const version = fs.readFileSync(headerPath, 'utf8')
  .match(/^#define\s+JYB_VERSION_STR\s+"(\d+\.\d+\.\d+)"/m)?.[1];
if (!version) throw new Error('expected a three-part JYB_VERSION_STR');
const [major, minor, patch] = version.split('.');
const next = [major, minor, Number(patch) + 1].join('.');

function makeManifest(overrides) {
  const obj = Object.assign({
    version: next,
    channel: 'friends',
    arch,
    sha256: exeSha,
    size: exeBuf.length,
    notice: '测试公告 v' + next,
    notes: 'test notes',
    check_interval_min: 60,
  }, overrides || {});
  return JSON.stringify(obj);
}

function signText(text) {
  const sig = crypto.sign('sha256', Buffer.from(text, 'utf8'), {
    key: privateKey,
    dsaEncoding: 'ieee-p1363',
  });
  return sig.toString('base64');
}

function cString(text) {
  return '"' + text
    .replace(/\\/g, '\\\\')
    .replace(/"/g, '\\"')
    .replace(/\r/g, '\\r')
    .replace(/\n/g, '\\n') + '"';
}

const mAvail = makeManifest({});
const mCurrent = makeManifest({ version, notice: 'current' });
const mWrongChannel = makeManifest({ channel: 'other' });
const mWrongArch = makeManifest({ arch: arch === 'x64' ? 'x86' : 'x64' });
const mBadSize = makeManifest({ size: 0 });
const mBadSha = makeManifest({ sha256: '00' });
const mMissing = JSON.stringify({ version: next, channel: 'friends', arch });
const badSig = Buffer.alloc(64, 0).toString('base64');

const vectors = [
  ['TEST_MANIFEST_AVAIL', mAvail, signText(mAvail)],
  ['TEST_MANIFEST_CURRENT', mCurrent, signText(mCurrent)],
  ['TEST_MANIFEST_WRONG_CHANNEL', mWrongChannel, signText(mWrongChannel)],
  ['TEST_MANIFEST_WRONG_ARCH', mWrongArch, signText(mWrongArch)],
  ['TEST_MANIFEST_BAD_SIZE', mBadSize, signText(mBadSize)],
  ['TEST_MANIFEST_BAD_SHA', mBadSha, signText(mBadSha)],
  ['TEST_MANIFEST_MISSING', mMissing, signText(mMissing)],
];

let header = '// Generated test vectors; not part of the product.\n#pragma once\n';
header += `#define TEST_NEXT_VERSION L"${next}"\n`;
header += `#define TEST_EXE_STR ${cString(exe)}\n`;
header += `#define TEST_EXE_SHA "${exeSha}"\n`;
header += `#define TEST_EXE_SIZE ${exeBuf.length}u\n`;
header += `#define TEST_BAD_SIG "${badSig}"\n`;
for (const [name, body, sig] of vectors) {
  header += `#define ${name}_BODY ${cString(body)}\n`;
  header += `#define ${name}_SIG ${cString(sig)}\n`;
}
fs.writeFileSync(path.join(outdir, 'test_update_vectors.h'), header, 'utf8');

const keys = `#pragma once\n#define JYB_UPDATE_PUBKEY_X "${pubX}"\n#define JYB_UPDATE_PUBKEY_Y "${pubY}"\n`;
fs.writeFileSync(path.join(outdir, 'update_keys.h'), keys, 'utf8');
console.log('generated test update vectors');
