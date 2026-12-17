'use strict';
// JiYuBlind 诊断接收 + 签名热更新 + 诊断包服务
// 路由:
//   POST /ingest            X-JYB-Key           NDJSON 诊断事件
//   POST /diag              X-JYB-Key           增量诊断包（NDJSON）
//   GET  /update/check      X-JYB-Update-Key    返回最新签名清单原始字节 + X-JYB-Sig
//   GET  /update/download   X-JYB-Update-Key    下载指定版本 exe
//   POST /admin/releases    X-JYB-Admin-Key     发布/下线版本（JSON，exe 用 base64）
//   GET  /report|/timeline|/stats  X-JYB-Report-Key（兼容旧 query key=）
//   GET  /healthz, /        公开
const http = require('node:http');
const crypto = require('node:crypto');
const zlib = require('node:zlib');

const DEFAULT_RATES = {
  ingest: { rpm: 120 },
  diag: { rpm: 10 },
  update_check: { rpm: 30 },
  update_download: { rpm: 6, daily: 20 },
  report: { rpm: 30 },
  admin: { rpm: 30 },
};

const MAX_LINE = 8 * 1024;
const MAX_INGEST_LINES = 2000;

function envInt(env, name, fallback) {
  const n = Number(env[name]);
  return Number.isFinite(n) && n >= 0 ? Math.floor(n) : fallback;
}

function splitKeys(v) {
  return String(v || '').split(',').map((s) => s.trim()).filter(Boolean);
}

function loadConfig(env = process.env) {
  const keys = env.JYB_INGEST_KEYS !== undefined
    ? splitKeys(env.JYB_INGEST_KEYS)
    : splitKeys(env.JYB_INGEST_KEY || '');
  const rates = {};
  for (const [k, v] of Object.entries(DEFAULT_RATES)) {
    const envName = 'JYB_RATE_' + k.toUpperCase();
    const rpm = envInt(env, envName + '_RPM', envInt(env, envName, v.rpm));
    rates[k] = { rpm, daily: v.daily ? envInt(env, envName + '_DAILY', v.daily) : 0 };
  }
  return {
    port: envInt(env, 'PORT', 3000),
    connRaw: env.DATABASE_URL || env.DATABASE_URL_UNPOOLED || '',
    ingestKeys: keys,
    reportKey: env.JYB_REPORT_KEY || '',
    updateKey: env.JYB_UPDATE_KEY || '',
    adminKey: env.JYB_ADMIN_KEY || '',
    trustProxy: env.TRUST_PROXY !== '0',
    maxIngestBody: envInt(env, 'JYB_MAX_INGEST_BODY', 256 * 1024),
    maxDiagBody: envInt(env, 'JYB_MAX_DIAG_BODY', 1024 * 1024),
    maxAdminBody: envInt(env, 'JYB_MAX_ADMIN_BODY', 12 * 1024 * 1024),
    maxConcurrent: envInt(env, 'JYB_MAX_CONCURRENT', 64),
    maxDownloadConcurrent: envInt(env, 'JYB_MAX_DOWNLOAD_CONCURRENT', 8),
    requestTimeoutMs: envInt(env, 'JYB_REQUEST_TIMEOUT_MS', 30000),
    headersTimeoutMs: envInt(env, 'JYB_HEADERS_TIMEOUT_MS', 10000),
    statementTimeoutMs: envInt(env, 'PG_STATEMENT_TIMEOUT_MS', 15000),
    retentionDays: envInt(env, 'JYB_RETENTION_DAYS', 0),
    diagRetentionDays: envInt(env, 'JYB_DIAG_RETENTION_DAYS', 14),
    diagMaxPerSid: envInt(env, 'JYB_DIAG_MAX_PER_SID', 50),
    rates,
  };
}

// Enzonic 给的是 sslmode=require。pg v8 会警告：require/prefer/verify-ca 目前被当作
// verify-full 的别名，pg v9 起会改成更弱的 libpq 语义。这里直接归一成 verify-full：
// 证书是 *.db.enzonic.com 的公开 CA 证书，严格校验可过，既消除警告也真正校验主机名。
function normalizeConn(raw) {
  return String(raw || '').replace(
    /([?&])sslmode=(require|prefer|verify-ca)(?=&|$)/,
    '$1sslmode=verify-full'
  );
}

function makePool(cfg) {
  // 延迟加载 pg：便于本地单测用假 pool 测纯逻辑，部署时正常安装依赖
  const { Pool } = require('pg');
  return new Pool({
    connectionString: normalizeConn(cfg.connRaw),
    max: 4,
    statement_timeout: cfg.statementTimeoutMs,
    query_timeout: cfg.statementTimeoutMs,
  });
}

// ---------------------------------------------------------------------------
// 鉴权：先 SHA-256 再恒定时间比较，避免长度/前缀时序泄漏
// ---------------------------------------------------------------------------
function keyDigest(s) {
  return crypto.createHash('sha256').update(String(s || ''), 'utf8').digest();
}

function keyMatches(provided, allowedList) {
  if (!provided || !allowedList || !allowedList.length) return false;
  const got = keyDigest(provided);
  let ok = false;
  for (const k of allowedList) {
    if (!k) continue;
    const want = keyDigest(k);
    if (crypto.timingSafeEqual(got, want)) ok = true;
  }
  return ok;
}

function headerKey(req, name) {
  const v = req.headers[name];
  return typeof v === 'string' ? v : '';
}

// ---------------------------------------------------------------------------
// IP 提取 + 内存令牌桶/日配额
// ---------------------------------------------------------------------------
function clientIp(req, cfg) {
  if (cfg.trustProxy) {
    const cf = req.headers['cf-connecting-ip'];
    if (typeof cf === 'string' && cf.trim()) return cf.trim().slice(0, 64);
    const xff = req.headers['x-forwarded-for'];
    if (typeof xff === 'string' && xff.trim()) return xff.split(',')[0].trim().slice(0, 64);
  }
  let ip = (req.socket && req.socket.remoteAddress) || 'unknown';
  if (ip.startsWith('::ffff:')) ip = ip.slice(7);
  return ip.slice(0, 64);
}

class RateLimiter {
  constructor(cfg) {
    this.cfg = cfg;
    this.buckets = new Map();
    this.daily = new Map();
    this.maxEntries = 8000;
  }

  prune(map, max) {
    if (map.size <= max) return;
    const drop = map.size - max;
    let i = 0;
    for (const k of map.keys()) {
      map.delete(k);
      if (++i >= drop) break;
    }
  }

  check(route, ip) {
    const lim = this.cfg.rates[route];
    if (!lim || !lim.rpm) return { ok: true };
    const now = Date.now();
    const key = route + '|' + ip;
    let b = this.buckets.get(key);
    if (!b) {
      b = { tokens: lim.rpm, last: now };
      this.buckets.set(key, b);
      this.prune(this.buckets, this.maxEntries);
    } else {
      const elapsed = Math.max(0, now - b.last);
      b.tokens = Math.min(lim.rpm, b.tokens + elapsed * (lim.rpm / 60000));
      b.last = now;
    }
    if (b.tokens < 1) {
      const waitMs = Math.ceil((1 - b.tokens) * 60000 / lim.rpm);
      return { ok: false, retryAfter: Math.max(1, Math.ceil(waitMs / 1000)) };
    }
    b.tokens -= 1;

    if (lim.daily) {
      const day = new Date(now).toISOString().slice(0, 10);
      const dkey = key + '|' + day;
      const used = this.daily.get(dkey) || 0;
      if (used >= lim.daily) return { ok: false, retryAfter: 3600 };
      this.daily.set(dkey, used + 1);
      this.prune(this.daily, this.maxEntries);
    }
    return { ok: true };
  }
}

// ---------------------------------------------------------------------------
// 请求体与响应
// ---------------------------------------------------------------------------
class HttpError extends Error {
  constructor(status, code) {
    super(code);
    this.status = status;
    this.code = code;
  }
}

function readBody(req, maxBytes) {
  return new Promise((resolve, reject) => {
    const cl = Number(req.headers['content-length']);
    if (Number.isFinite(cl) && cl > maxBytes) {
      reject(new HttpError(413, 'too_large'));
      req.resume();
      return;
    }
    const chunks = [];
    let size = 0;
    let done = false;
    req.on('data', (c) => {
      if (done) return;
      size += c.length;
      if (size > maxBytes) {
        done = true;
        reject(new HttpError(413, 'too_large'));
        req.resume();
        return;
      }
      chunks.push(c);
    });
    req.on('end', () => {
      if (done) return;
      done = true;
      resolve(Buffer.concat(chunks));
    });
    req.on('error', (e) => {
      if (done) return;
      done = true;
      reject(e);
    });
  });
}

function send(res, code, obj, extraHeaders) {
  const body = JSON.stringify(obj);
  res.writeHead(code, Object.assign({
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
  }, extraHeaders || {}));
  res.end(body);
}

function sendText(res, code, text, contentType, extraHeaders) {
  res.writeHead(code, Object.assign({
    'content-type': contentType,
    'cache-control': 'no-store',
  }, extraHeaders || {}));
  res.end(text);
}

function tooMany(res, retryAfter) {
  return send(res, 429, { error: 'rate_limited' }, { 'retry-after': String(retryAfter || 60) });
}

// ---------------------------------------------------------------------------
// 事件 schema 清洗
// ---------------------------------------------------------------------------
const STRING_FIELDS = { t: 40, sid: 64, ver: 32, os: 32, arch: 8, comp: 4, ev: 40, img: 80, msg: 300 };
const NUMBER_FIELDS = new Set(['lvl', 'pid', 'a', 'b', 'c', 'code', 'addr']);

function clipStr(v, max) {
  let s = String(v);
  // 去掉控制字符，避免日志注入
  s = s.replace(/[\x00-\x1f\x7f]/g, ' ');
  if (s.length > max) s = s.slice(0, max);
  return s;
}

function sanitizeEvent(o) {
  if (o === null || typeof o !== 'object' || Array.isArray(o)) return null;
  const ev = o.ev;
  const sid = o.sid;
  if (typeof ev !== 'string' || !ev || ev.length > 64) return null;
  if (typeof sid !== 'string' || !sid) return null;
  const out = {};
  for (const [k, max] of Object.entries(STRING_FIELDS)) {
    if (o[k] === undefined || o[k] === null) continue;
    if (typeof o[k] !== 'string' && typeof o[k] !== 'number') continue;
    out[k] = clipStr(o[k], max);
  }
  out.ev = clipStr(ev, 40);
  out.sid = clipStr(sid, 64);
  for (const k of NUMBER_FIELDS) {
    if (o[k] === undefined || o[k] === null) continue;
    const n = Number(o[k]);
    if (!Number.isFinite(n)) continue;
    out[k] = Math.trunc(n);
  }
  return out;
}

function parseIngestLines(text, maxLines) {
  const rawLines = text.split('\n');
  if (rawLines.length > maxLines + 1) throw new HttpError(400, 'too_many_lines');
  const docs = [];
  let nonEmpty = 0;
  let bad = 0;
  for (const line of rawLines) {
    const t = line.trim();
    if (!t) continue;
    nonEmpty++;
    if (t.length > MAX_LINE) { bad++; continue; }
    let o;
    try { o = JSON.parse(t); } catch { bad++; continue; }
    const clean = sanitizeEvent(o);
    if (!clean) { bad++; continue; }
    docs.push(clean);
  }
  if (nonEmpty === 0) return [];
  if (docs.length === 0) throw new HttpError(400, 'bad_batch');
  if (bad > Math.max(5, Math.floor(nonEmpty * 0.2))) throw new HttpError(400, 'bad_batch');
  return docs;
}

async function insertEvents(pool, docs) {
  for (let i = 0; i < docs.length; i += 100) {
    const part = docs.slice(i, i + 100);
    const params = [];
    const values = part.map((d, n) => {
      params.push(JSON.stringify(d));
      return `($${n + 1}::jsonb)`;
    });
    await pool.query(`INSERT INTO jyb_events (raw) VALUES ${values.join(',')}`, params);
  }
  return docs.length;
}

// ---------------------------------------------------------------------------
// 数据库 schema
// ---------------------------------------------------------------------------
async function ensureSchema(pool, state) {
  if (state.schemaReady) return;
  await pool.query(`CREATE TABLE IF NOT EXISTS jyb_events (
    id bigserial PRIMARY KEY,
    received_at timestamptz NOT NULL DEFAULT now(),
    raw jsonb NOT NULL
  )`);
  await pool.query(`CREATE INDEX IF NOT EXISTS jyb_events_ev_idx ON jyb_events ((raw->>'ev'))`);
  await pool.query(`CREATE INDEX IF NOT EXISTS jyb_events_sid_idx ON jyb_events ((raw->>'sid'))`);
  await pool.query(`CREATE INDEX IF NOT EXISTS jyb_events_received_idx ON jyb_events (received_at)`);
  await pool.query(`CREATE TABLE IF NOT EXISTS jyb_releases (
    id bigserial PRIMARY KEY,
    channel text NOT NULL,
    arch text NOT NULL,
    version text NOT NULL,
    sha256 text NOT NULL,
    size bigint NOT NULL,
    exe bytea NOT NULL,
    manifest_body text NOT NULL,
    signature text NOT NULL,
    mandatory boolean NOT NULL DEFAULT false,
    min_version text,
    notes text,
    active boolean NOT NULL DEFAULT true,
    created_at timestamptz NOT NULL DEFAULT now(),
    UNIQUE (channel, arch, version)
  )`);
  await pool.query(`CREATE TABLE IF NOT EXISTS jyb_diag_bundles (
    id bigserial PRIMARY KEY,
    received_at timestamptz NOT NULL DEFAULT now(),
    sid text NOT NULL,
    raw_bytes int NOT NULL,
    gz_bytes int NOT NULL,
    first_t text,
    last_t text,
    payload bytea NOT NULL,
    meta jsonb NOT NULL DEFAULT '{}'::jsonb
  )`);
  await pool.query(`CREATE INDEX IF NOT EXISTS jyb_diag_sid_idx ON jyb_diag_bundles (sid, id DESC)`);
  await pool.query(`CREATE INDEX IF NOT EXISTS jyb_diag_received_idx ON jyb_diag_bundles (received_at)`);
  state.schemaReady = true;
}

async function maybeRetention(pool, cfg, state) {
  const now = Date.now();
  if (state.lastRetention && now - state.lastRetention < 6 * 3600 * 1000) return;
  state.lastRetention = now;
  try {
    if (cfg.retentionDays > 0) {
      await pool.query(
        `DELETE FROM jyb_events WHERE received_at < now() - ($1::int * interval '1 day')`,
        [cfg.retentionDays]
      );
    }
    if (cfg.diagRetentionDays > 0) {
      await pool.query(
        `DELETE FROM jyb_diag_bundles WHERE received_at < now() - ($1::int * interval '1 day')`,
        [cfg.diagRetentionDays]
      );
    }
  } catch { /* retention 失败不影响主流程 */ }
}

// ---------------------------------------------------------------------------
// 版本号比较
// ---------------------------------------------------------------------------
function parseSemver(v) {
  if (typeof v !== 'string') return null;
  const m = /^(\d{1,6})\.(\d{1,6})\.(\d{1,6})$/.exec(v.trim());
  if (!m) return null;
  const nums = [Number(m[1]), Number(m[2]), Number(m[3])];
  if (nums.some((n) => !Number.isInteger(n) || n < 0)) return null;
  return nums;
}

function cmpSemver(a, b) {
  const pa = parseSemver(a);
  const pb = parseSemver(b);
  if (!pa || !pb) return 0;
  for (let i = 0; i < 3; i++) {
    if (pa[i] !== pb[i]) return pa[i] < pb[i] ? -1 : 1;
  }
  return 0;
}

function validChannel(v) {
  return typeof v === 'string' && /^[a-z0-9][a-z0-9_-]{0,31}$/.test(v);
}
function validArch(v) {
  return v === 'x64' || v === 'x86';
}

// ---------------------------------------------------------------------------
// 路由实现
// ---------------------------------------------------------------------------
const UI_HTML = `<!doctype html>
<html lang="zh"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>JiYuBlind 诊断</title>
<style>
:root{color-scheme:dark}
body{margin:0;padding:24px;background:#0b0d10;color:#e6e6e6;font:14px/1.5 ui-sans-serif,system-ui,"Segoe UI",sans-serif}
h1{font-size:20px;margin:0 0 16px}h2{font-size:15px;margin:28px 0 8px;color:#9fd3ff}
#bar{display:flex;gap:8px;flex-wrap:wrap;margin-bottom:16px}
input,select,button{background:#15181d;color:#e6e6e6;border:1px solid #2a2f37;border-radius:8px;padding:8px 10px;font:inherit}
input{min-width:320px}button{cursor:pointer;background:#1d2530}
button:hover{background:#243040}
table{width:100%;border-collapse:collapse;margin-top:6px;font-size:13px}
th,td{text-align:left;padding:6px 8px;border-bottom:1px solid #1d222a;vertical-align:top}
th{color:#8b949e;font-weight:600;position:sticky;top:0;background:#0b0d10}
tr.err td{color:#ffb4b4}
.card{display:inline-block;background:#12161c;border:1px solid #222831;border-radius:10px;padding:12px 16px;margin:0 10px 10px 0;min-width:120px}
.card b{display:block;font-size:22px}
a{color:#7cc4ff;cursor:pointer;text-decoration:none}a:hover{text-decoration:underline}
.muted{color:#8b949e}.msg{margin:8px 0;color:#9fd3ff}
pre{white-space:pre-wrap;word-break:break-all;background:#12161c;border:1px solid #222831;border-radius:8px;padding:10px;font-size:12px;margin:6px 0}
</style></head><body>
<h1>JiYuBlind 诊断报告</h1>
<div id="bar">
  <input id="key" placeholder="X-JYB-Report-Key（报告专用密钥）">
  <select id="hours"><option value="24">最近 24 小时</option><option value="72">最近 3 天</option><option value="168">最近 7 天</option><option value="720">最近 30 天</option></select>
  <button onclick="load()">查询</button>
</div>
<div id="msg" class="msg"></div>
<div id="summary"></div>
<div id="failures"></div>
<div id="ev"></div>
<div id="builds"></div>
<div id="sessions"></div>
<div id="errors"></div>
<div id="timeline"></div>
<script>
var keyEl=document.getElementById('key');
var q=new URLSearchParams(location.search);
keyEl.value=q.get('key')||localStorage.getItem('jyb_key')||'';
function esc(s){return String(s==null?'':s).replace(/[&<>"]/g,function(c){return {'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]})}
function table(title,rows,cols){
  if(!rows||!rows.length) return '<h2>'+esc(title)+'</h2><div class="muted">无数据</div>';
  var h='<h2>'+esc(title)+'</h2><table><tr>'+cols.map(function(c){return '<th>'+esc(c)+'</th>'}).join('')+'</tr>';
  rows.forEach(function(r){
    h+='<tr class="'+(Number(r.lvl)>=2?'err':'')+'">'+cols.map(function(c){
      var v=r[c];
      if(c==='sid') return '<td><a onclick="openSid(\\''+esc(v)+'\\')">'+esc(v)+'</a></td>';
      if(c==='raw') return '<td><pre>'+esc(JSON.stringify(v))+'</pre></td>';
      return '<td>'+esc(v)+'</td>';
    }).join('')+'</tr>';
  });
  return h+'</table>';
}
function reportHeaders(k){return {'X-JYB-Report-Key':k}}
function load(){
  var k=keyEl.value.trim(); localStorage.setItem('jyb_key',k);
  var h=document.getElementById('hours').value;
  document.getElementById('msg').textContent='查询中…（数据库休眠时第一次会慢几秒）';
  fetch('/report?hours='+h,{headers:reportHeaders(k)}).then(function(r){return r.json()}).then(function(d){
    if(d.error){document.getElementById('msg').textContent='查询失败：'+d.error;return}
    document.getElementById('msg').textContent='';
    document.getElementById('summary').innerHTML=
      '<div class="card"><span class="muted">会话数</span><b>'+d.sessions+'</b></div>'+
      '<div class="card"><span class="muted">事件总数</span><b>'+d.by_ev.reduce(function(a,b){return a+b.n},0)+'</b></div>'+
      '<div class="card"><span class="muted">错误种类</span><b>'+d.failures.length+'</b></div>';
    document.getElementById('failures').innerHTML=table('失败/告警分组（按 事件+程序+细节 聚合）',d.failures,['ev','img','msg','a','n','last','last_event']);
    document.getElementById('ev').innerHTML=table('事件分布',d.by_ev,['ev','n','last','last_event']);
    document.getElementById('builds').innerHTML=table('版本 / 系统',d.builds,['ver','os','sessions','n']);
    document.getElementById('sessions').innerHTML=table('最近会话（点 sid 看时间线）',d.recent_sessions,['sid','ver','os','n','errors','first','last','last_event']);
    var errs=(d.recent_errors||[]).map(function(r){var o=Object.assign({},r.raw);o.received_at=r.received_at;o.event_time=r.event_time;return o});
    document.getElementById('errors').innerHTML=table('最近错误原文',errs,['event_time','received_at','sid','ev','lvl','img','msg','a','b','c']);
  }).catch(function(e){document.getElementById('msg').textContent='请求失败：'+e});
}
function openSid(sid){
  var k=keyEl.value.trim();
  fetch('/timeline?sid='+encodeURIComponent(sid),{headers:reportHeaders(k)}).then(function(r){return r.json()}).then(function(d){
    if(d.error){document.getElementById('timeline').innerHTML='<h2>会话 '+esc(sid)+'</h2><div class="muted">'+esc(d.error)+'</div>';return}
    var rows=d.events.map(function(e){var o=Object.assign({},e.raw);o.received_at=e.received_at;o.event_time=e.event_time;return o});
    document.getElementById('timeline').innerHTML=table('会话时间线 '+sid,rows,['event_time','received_at','ev','lvl','img','msg','a','b','c']);
    document.getElementById('timeline').scrollIntoView({behavior:'smooth'});
  });
}
if(keyEl.value) load();
</script></body></html>`;

function hasHeaderMatch(req, etag) {
  const inm = req.headers['if-none-match'];
  return typeof inm === 'string' && inm.split(',').some((v) => v.trim() === etag);
}

function jsonBody(buf, maxBytes) {
  if (buf.length > maxBytes) throw new HttpError(413, 'too_large');
  try {
    return JSON.parse(buf.toString('utf8'));
  } catch {
    throw new HttpError(400, 'bad_json');
  }
}

function hashBuffer(buf) {
  return crypto.createHash('sha256').update(buf).digest('hex');
}

async function handleIngest(req, res, cfg, pool, state) {
  if (!keyMatches(headerKey(req, 'x-jyb-key'), cfg.ingestKeys)) {
    return send(res, 401, { error: 'unauthorized' });
  }
  const body = await readBody(req, cfg.maxIngestBody);
  const docs = parseIngestLines(body.toString('utf8'), MAX_INGEST_LINES);
  await ensureSchema(pool, state);
  const n = await insertEvents(pool, docs);
  return send(res, 200, { ok: true, n });
}

async function handleDiagUpload(req, res, cfg, pool, state) {
  if (!keyMatches(headerKey(req, 'x-jyb-key'), cfg.ingestKeys)) {
    return send(res, 401, { error: 'unauthorized' });
  }
  const body = await readBody(req, cfg.maxDiagBody);
  if (!body.length) throw new HttpError(400, 'empty_bundle');
  const text = body.toString('utf8');
  const lines = text.split('\n').filter((l) => l.trim());
  if (lines.length > 10000) throw new HttpError(400, 'too_many_lines');
  let sid = '';
  let firstT = '';
  let lastT = '';
  let parsed = 0;
  for (const line of lines) {
    let o;
    try { o = JSON.parse(line); } catch { continue; }
    if (!o || typeof o !== 'object' || Array.isArray(o)) continue;
    parsed++;
    if (!sid && typeof o.sid === 'string') sid = o.sid.slice(0, 64);
    if (typeof o.t === 'string' && o.t) {
      if (!firstT || o.t < firstT) firstT = o.t;
      if (!lastT || o.t > lastT) lastT = o.t;
    }
  }
  if (!parsed) throw new HttpError(400, 'bad_bundle');
  if (!sid) sid = 'unknown';
  const gz = zlib.gzipSync(body);
  await ensureSchema(pool, state);
  const r = await pool.query(
    `INSERT INTO jyb_diag_bundles (sid, raw_bytes, gz_bytes, first_t, last_t, payload, meta)
     VALUES ($1, $2, $3, $4, $5, $6, $7::jsonb)
     RETURNING id, received_at`,
    [sid, body.length, gz.length, firstT || null, lastT || null, gz,
      JSON.stringify({ lines: lines.length, parsed, client: lines[0] ? 'ndjson' : '' })]
  );
  if (cfg.diagMaxPerSid > 0) {
    await pool.query(
      `DELETE FROM jyb_diag_bundles
        WHERE sid = $1 AND id NOT IN (
          SELECT id FROM jyb_diag_bundles WHERE sid = $1 ORDER BY id DESC LIMIT $2
        )`,
      [sid, cfg.diagMaxPerSid]
    );
  }
  return send(res, 200, { ok: true, id: r.rows[0].id, received_at: r.rows[0].received_at });
}

async function handleUpdateCheck(req, res, cfg, pool, state, qs) {
  if (!keyMatches(headerKey(req, 'x-jyb-update-key'), [cfg.updateKey])) {
    return send(res, 401, { error: 'unauthorized' });
  }
  const channel = qs.get('channel') || '';
  const arch = qs.get('arch') || '';
  const version = qs.get('version') || '';
  if (!validChannel(channel) || !validArch(arch) || !parseSemver(version)) {
    return send(res, 400, { error: 'bad_params' });
  }
  await ensureSchema(pool, state);
  const r = await pool.query(
    `SELECT id, version, sha256, manifest_body, signature, active
       FROM jyb_releases WHERE channel = $1 AND arch = $2 AND active = true`,
    [channel, arch]
  );
  let best = null;
  for (const row of r.rows) {
    if (!best || cmpSemver(row.version, best.version) > 0) best = row;
  }
  if (!best) {
    res.writeHead(204, { 'cache-control': 'no-store' });
    return res.end();
  }
  const body = Buffer.from(best.manifest_body, 'utf8');
  const etag = '"' + hashBuffer(body) + '"';
  if (hasHeaderMatch(req, etag)) {
    res.writeHead(304, { etag, 'cache-control': 'no-store' });
    return res.end();
  }
  res.writeHead(200, {
    'content-type': 'application/json; charset=utf-8',
    'content-length': body.length,
    'cache-control': 'no-store',
    'x-jyb-sig': best.signature,
    'x-jyb-release-sha256': best.sha256,
    etag,
  });
  return res.end(body);
}

async function handleUpdateDownload(req, res, cfg, pool, state, qs) {
  if (!keyMatches(headerKey(req, 'x-jyb-update-key'), [cfg.updateKey])) {
    return send(res, 401, { error: 'unauthorized' });
  }
  const channel = qs.get('channel') || '';
  const arch = qs.get('arch') || '';
  const version = qs.get('version') || '';
  if (!validChannel(channel) || !validArch(arch) || !parseSemver(version)) {
    return send(res, 400, { error: 'bad_params' });
  }
  await ensureSchema(pool, state);
  const r = await pool.query(
    `SELECT sha256, size, exe, active FROM jyb_releases
      WHERE channel = $1 AND arch = $2 AND version = $3`,
    [channel, arch, version]
  );
  const row = r.rows[0];
  if (!row || !row.active) return send(res, 404, { error: 'not_found' });
  const buf = Buffer.isBuffer(row.exe) ? row.exe : Buffer.from(row.exe || []);
  const etag = '"' + row.sha256 + '"';
  if (hasHeaderMatch(req, etag)) {
    res.writeHead(304, { etag, 'cache-control': 'no-store' });
    return res.end();
  }
  if (state.activeDownloads >= cfg.maxDownloadConcurrent) {
    return send(res, 429, { error: 'busy' }, { 'retry-after': '5' });
  }
  state.activeDownloads++;
  try {
    res.writeHead(200, {
      'content-type': 'application/octet-stream',
      'content-length': buf.length,
      'cache-control': 'no-store',
      'x-jyb-sha256': row.sha256,
      etag,
    });
    res.end(buf);
  } finally {
    state.activeDownloads--;
  }
}

async function handleAdminReleases(req, res, cfg, pool, state, qs) {
  if (!keyMatches(headerKey(req, 'x-jyb-admin-key'), [cfg.adminKey])) {
    return send(res, 401, { error: 'unauthorized' });
  }
  await ensureSchema(pool, state);
  if (req.method === 'GET') {
    const r = await pool.query(
      `SELECT id, channel, arch, version, sha256, size, mandatory, min_version, notes,
              active, created_at
         FROM jyb_releases ORDER BY created_at DESC LIMIT 100`
    );
    return send(res, 200, { releases: r.rows });
  }
  const bodyBuf = await readBody(req, cfg.maxAdminBody);
  const body = jsonBody(bodyBuf, cfg.maxAdminBody);
  if (req.method === 'PATCH') {
    const channel = body.channel;
    const arch = body.arch;
    const version = body.version;
    if (!validChannel(channel) || !validArch(arch) || !parseSemver(version) || typeof body.active !== 'boolean') {
      return send(res, 400, { error: 'bad_params' });
    }
    const r = await pool.query(
      `UPDATE jyb_releases SET active = $1
        WHERE channel = $2 AND arch = $3 AND version = $4
        RETURNING id, channel, arch, version, active`,
      [body.active, channel, arch, version]
    );
    if (!r.rows.length) return send(res, 404, { error: 'not_found' });
    return send(res, 200, { ok: true, release: r.rows[0] });
  }
  if (req.method !== 'POST') return send(res, 405, { error: 'method_not_allowed' });

  const { channel, arch, version, sha256, size, manifest_body, signature, exe_base64 } = body || {};
  if (!validChannel(channel) || !validArch(arch) || !parseSemver(version)) {
    return send(res, 400, { error: 'bad_meta' });
  }
  if (typeof sha256 !== 'string' || !/^[0-9a-f]{64}$/.test(sha256)) {
    return send(res, 400, { error: 'bad_sha256' });
  }
  if (!Number.isSafeInteger(size) || size <= 0 || size > Math.floor(cfg.maxAdminBody * 3 / 4)) {
    return send(res, 400, { error: 'bad_size' });
  }
  if (typeof manifest_body !== 'string' || manifest_body.length === 0 || manifest_body.length > 16384) {
    return send(res, 400, { error: 'bad_manifest' });
  }
  if (typeof signature !== 'string' || signature.length < 16 || signature.length > 512) {
    return send(res, 400, { error: 'bad_signature' });
  }
  let manifest;
  try { manifest = JSON.parse(manifest_body); } catch { return send(res, 400, { error: 'bad_manifest' }); }
  if (!manifest || typeof manifest !== 'object' ||
      manifest.channel !== channel || manifest.arch !== arch ||
      manifest.version !== version || manifest.sha256 !== sha256 || Number(manifest.size) !== size) {
    return send(res, 400, { error: 'manifest_mismatch' });
  }
  if (typeof exe_base64 !== 'string' || exe_base64.length > Math.ceil(cfg.maxAdminBody * 4 / 3) + 1024) {
    return send(res, 413, { error: 'too_large' });
  }
  let exe;
  try { exe = Buffer.from(exe_base64, 'base64'); } catch { return send(res, 400, { error: 'bad_exe' }); }
  if (exe.length !== size) return send(res, 400, { error: 'size_mismatch' });
  if (hashBuffer(exe) !== sha256) return send(res, 400, { error: 'sha256_mismatch' });

  const r = await pool.query(
    `INSERT INTO jyb_releases
       (channel, arch, version, sha256, size, exe, manifest_body, signature, mandatory, min_version, notes, active)
     VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,true)
     ON CONFLICT (channel, arch, version) DO UPDATE SET
       sha256 = EXCLUDED.sha256, size = EXCLUDED.size, exe = EXCLUDED.exe,
       manifest_body = EXCLUDED.manifest_body, signature = EXCLUDED.signature,
       mandatory = EXCLUDED.mandatory, min_version = EXCLUDED.min_version,
       notes = EXCLUDED.notes, active = true, created_at = now()
     RETURNING id, channel, arch, version, sha256, size, active, created_at`,
    [channel, arch, version, sha256, size, exe, manifest_body, signature,
      !!manifest.mandatory, manifest.min_version || null, manifest.notes || null]
  );
  return send(res, 201, { ok: true, release: r.rows[0] });
}

async function handleDiagList(req, res, cfg, pool, state, qs) {
  if (!keyMatches(headerKey(req, 'x-jyb-report-key') || qs.get('key'), [cfg.reportKey])) {
    return send(res, 401, { error: 'unauthorized' });
  }
  await ensureSchema(pool, state);
  const sid = qs.get('sid') || '';
  const limit = Math.min(Math.max(Number(qs.get('limit') || 20) || 20, 1), 50);
  const r = sid
    ? await pool.query(
      `SELECT id, received_at, sid, raw_bytes, gz_bytes, first_t, last_t
         FROM jyb_diag_bundles WHERE sid = $1 ORDER BY id DESC LIMIT $2`, [sid, limit])
    : await pool.query(
      `SELECT id, received_at, sid, raw_bytes, gz_bytes, first_t, last_t
         FROM jyb_diag_bundles ORDER BY id DESC LIMIT $1`, [limit]);
  return send(res, 200, { bundles: r.rows });
}

async function handleDiagGet(req, res, cfg, pool, state, qs) {
  if (!keyMatches(headerKey(req, 'x-jyb-report-key') || qs.get('key'), [cfg.reportKey])) {
    return send(res, 401, { error: 'unauthorized' });
  }
  const id = Number(qs.get('id'));
  if (!Number.isSafeInteger(id) || id <= 0) return send(res, 400, { error: 'bad_id' });
  await ensureSchema(pool, state);
  const r = await pool.query(
    `SELECT id, received_at, sid, raw_bytes, gz_bytes, first_t, last_t, payload
       FROM jyb_diag_bundles WHERE id = $1`, [id]);
  const row = r.rows[0];
  if (!row) return send(res, 404, { error: 'not_found' });
  const gz = Buffer.isBuffer(row.payload) ? row.payload : Buffer.from(row.payload || []);
  if (qs.get('raw') === '1') {
    res.writeHead(200, {
      'content-type': 'application/gzip',
      'content-length': gz.length,
      'cache-control': 'no-store',
      'x-jyb-sid': row.sid,
    });
    return res.end(gz);
  }
  let raw;
  try { raw = zlib.gunzipSync(gz); } catch { return send(res, 500, { error: 'bad_bundle' }); }
  res.writeHead(200, {
    'content-type': 'application/x-ndjson; charset=utf-8',
    'content-length': raw.length,
    'cache-control': 'no-store',
    'x-jyb-sid': row.sid,
    'x-jyb-first-t': row.first_t || '',
    'x-jyb-last-t': row.last_t || '',
  });
  return res.end(raw);
}

async function handleReport(req, res, pool, state, qs, which) {
  await ensureSchema(pool, state);
  if (which === 'stats') {
    const r = await pool.query(
      `SELECT raw->>'ev' AS ev, count(*)::int AS n, max(received_at) AS last,
              max(nullif(raw->>'t','')) AS last_event
         FROM jyb_events GROUP BY 1 ORDER BY n DESC LIMIT 50`);
    return send(res, 200, { ev: r.rows });
  }
  if (which === 'report') {
    const hours = Math.min(Math.max(Number(qs.get('hours') || 24) || 24, 1), 720);
    const win = `${hours} hours`;
    const lvl = `CASE WHEN raw->>'lvl' ~ '^[0-9]+$' THEN (raw->>'lvl')::int ELSE 0 END`;
    const [byEv, fails, recent, sessions, builds, sessList] = await Promise.all([
      pool.query(
        `SELECT raw->>'ev' AS ev, count(*)::int AS n, max(received_at) AS last,
                max(nullif(raw->>'t','')) AS last_event
           FROM jyb_events WHERE received_at > now() - $1::interval
          GROUP BY 1 ORDER BY n DESC LIMIT 50`, [win]),
      pool.query(
        `SELECT raw->>'ev' AS ev, coalesce(raw->>'img','') AS img,
                coalesce(raw->>'msg','') AS msg, coalesce(raw->>'a','') AS a,
                count(*)::int AS n, max(received_at) AS last,
                max(nullif(raw->>'t','')) AS last_event
           FROM jyb_events
          WHERE received_at > now() - $1::interval AND ${lvl} >= 2
          GROUP BY 1,2,3,4 ORDER BY n DESC LIMIT 50`, [win]),
      pool.query(
        `SELECT received_at, raw, nullif(raw->>'t','') AS event_time FROM jyb_events
          WHERE received_at > now() - $1::interval AND ${lvl} >= 2
          ORDER BY id DESC LIMIT 50`, [win]),
      pool.query(
        `SELECT count(DISTINCT raw->>'sid')::int AS n FROM jyb_events
          WHERE received_at > now() - $1::interval`, [win]),
      pool.query(
        `SELECT coalesce(raw->>'ver','?') AS ver, coalesce(raw->>'os','?') AS os,
                count(*)::int AS n, count(DISTINCT raw->>'sid')::int AS sessions
           FROM jyb_events WHERE received_at > now() - $1::interval
          GROUP BY 1,2 ORDER BY n DESC LIMIT 20`, [win]),
      pool.query(
        `SELECT raw->>'sid' AS sid, max(raw->>'ver') AS ver, max(raw->>'os') AS os,
                count(*)::int AS n, min(received_at) AS first, max(received_at) AS last,
                min(nullif(raw->>'t','')) AS first_event, max(nullif(raw->>'t','')) AS last_event,
                count(*) FILTER (WHERE ${lvl} >= 2)::int AS errors
           FROM jyb_events
          WHERE received_at > now() - $1::interval AND raw->>'sid' IS NOT NULL
          GROUP BY 1 ORDER BY max(received_at) DESC LIMIT 30`, [win]),
    ]);
    const recentErrors = recent.rows.map((r) => ({
      received_at: r.received_at,
      event_time: r.event_time || r.received_at,
      raw: r.raw,
    }));
    return send(res, 200, {
      window_hours: hours,
      sessions: sessions.rows[0].n,
      by_ev: byEv.rows,
      failures: fails.rows,
      builds: builds.rows,
      recent_sessions: sessList.rows,
      recent_errors: recentErrors,
    });
  }
  // timeline
  const sid = qs.get('sid');
  if (!sid) return send(res, 400, { error: 'sid_required' });
  const r = await pool.query(
    `SELECT received_at, raw, nullif(raw->>'t','') AS event_time FROM jyb_events
      WHERE raw->>'sid' = $1 ORDER BY id ASC LIMIT 1000`, [sid]);
  return send(res, 200, {
    sid,
    events: r.rows.map((row) => ({
      received_at: row.received_at,
      event_time: row.event_time || row.received_at,
      raw: row.raw,
    })),
  });
}

function routeName(req, url, qs) {
  if (req.method === 'POST' && url === '/ingest') return 'ingest';
  if (req.method === 'POST' && url === '/diag') return 'diag';
  if (req.method === 'GET' && url === '/update/check') return 'update_check';
  if (req.method === 'GET' && url === '/update/download') return 'update_download';
  if (url.startsWith('/admin/releases')) return 'admin';
  if (req.method === 'GET' && (url === '/report' || url === '/timeline' || url === '/stats')) return 'report';
  if (req.method === 'GET' && (url === '/diag/list' || url === '/diag/get')) return 'report';
  return null;
}

async function handleRequest(req, res, ctx) {
  const { cfg, pool, state, limiter } = ctx;
  const url = (req.url || '/').split('?')[0];
  const qs = new URL(req.url || '/', 'http://x').searchParams;

  try {
    if (req.method === 'GET' && url === '/healthz') {
      return send(res, 200, { ok: true, service: 'jyb-ingest' });
    }
    if (req.method === 'GET' && url === '/') {
      return sendText(res, 200, UI_HTML, 'text/html; charset=utf-8');
    }

    if (state.activeRequests >= cfg.maxConcurrent) {
      return tooMany(res, 1);
    }
    state.activeRequests++;
    try {
      const route = routeName(req, url, qs);
      if (route) {
        const rl = limiter.check(route, clientIp(req, cfg));
        if (!rl.ok) return tooMany(res, rl.retryAfter);
      }
      if (route === 'ingest') return await handleIngest(req, res, cfg, pool, state);
      if (route === 'diag') return await handleDiagUpload(req, res, cfg, pool, state);
      if (route === 'update_check') return await handleUpdateCheck(req, res, cfg, pool, state, qs);
      if (route === 'update_download') return await handleUpdateDownload(req, res, cfg, pool, state, qs);
      if (route === 'admin') return await handleAdminReleases(req, res, cfg, pool, state, qs);
      if (req.method === 'GET' && url === '/diag/list') return await handleDiagList(req, res, cfg, pool, state, qs);
      if (req.method === 'GET' && url === '/diag/get') return await handleDiagGet(req, res, cfg, pool, state, qs);
      if (req.method === 'GET' && (url === '/report' || url === '/timeline' || url === '/stats')) {
        if (!keyMatches(headerKey(req, 'x-jyb-report-key') || qs.get('key'), [cfg.reportKey])) {
          return send(res, 401, { error: 'unauthorized' });
        }
        const which = url === '/stats' ? 'stats' : (url === '/report' ? 'report' : 'timeline');
        return await handleReport(req, res, pool, state, qs, which);
      }
      return send(res, 404, { error: 'not_found' });
    } finally {
      state.activeRequests--;
    }
  } catch (e) {
    if (e instanceof HttpError) {
      return send(res, e.status, { error: e.code });
    }
    return send(res, 503, { error: 'db_unavailable' });
  }
}

function createServer(opts = {}) {
  const cfg = opts.config || loadConfig(opts.env || process.env);
  const pool = opts.pool || makePool(cfg);
  const state = {
    schemaReady: false,
    activeRequests: 0,
    activeDownloads: 0,
    lastRetention: 0,
  };
  const limiter = new RateLimiter(cfg);
  if (pool && typeof pool.on === 'function') {
    pool.on('error', () => { state.schemaReady = false; });
  }
  const ctx = { cfg, pool, state, limiter };
  const server = http.createServer((req, res) => {
    handleRequest(req, res, ctx).catch(() => {
      if (!res.headersSent) send(res, 503, { error: 'internal' });
      else res.end();
    });
  });
  server.requestTimeout = cfg.requestTimeoutMs;
  server.headersTimeout = cfg.headersTimeoutMs;
  return { server, ctx, cfg, pool, state, limiter };
}

if (require.main === module) {
  const cfg = loadConfig(process.env);
  const app = createServer({ config: cfg });
  ensureSchema(app.pool, app.state)
    .then(() => {
      app.server.listen(cfg.port, () => console.log(`jyb-ingest listening on ${cfg.port}`));
    })
    .catch((e) => {
      console.error('schema init failed:', e.message);
      app.server.listen(cfg.port, () => console.log(`jyb-ingest listening on ${cfg.port} (schema pending)`));
    });
  if (cfg.retentionDays > 0 || cfg.diagRetentionDays > 0) {
    const timer = setInterval(() => {
      maybeRetention(app.pool, cfg, app.state).catch(() => {});
    }, 6 * 3600 * 1000);
    if (timer.unref) timer.unref();
  }
  process.on('SIGTERM', () => app.server.close(() => app.pool.end()));
}

module.exports = {
  loadConfig,
  normalizeConn,
  keyMatches,
  clientIp,
  RateLimiter,
  sanitizeEvent,
  parseIngestLines,
  parseSemver,
  cmpSemver,
  ensureSchema,
  insertEvents,
  createServer,
  HttpError,
  zlib,
};
