'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const http = require('node:http');
const crypto = require('node:crypto');
const {
  loadConfig, normalizeConn, keyMatches, clientIp, RateLimiter,
  sanitizeEvent, parseIngestLines, parseSemver, cmpSemver, createServer,
} = require('./server.js');

function req(server, method, path, headers = {}, body = null) {
  return new Promise((resolve, reject) => {
    const addr = server.address();
    const r = http.request({
      host: '127.0.0.1', port: addr.port, method, path, headers,
    }, (res) => {
      const chunks = [];
      res.on('data', (c) => chunks.push(c));
      res.on('end', () => resolve({ status: res.statusCode, headers: res.headers, body: Buffer.concat(chunks) }));
    });
    r.on('error', reject);
    if (body != null) r.write(body);
    r.end();
  });
}

// 足够覆盖路由的假 pool：按 SQL 特征返回预设结果
function fakePool() {
  const store = {
    events: [],
    releases: [],
    diags: [],
    nextId: 1,
  };
  return {
    store,
    on() {},
    end() {},
    async query(sql, params = []) {
      const s = sql.replace(/\s+/g, ' ').trim();
      if (s.startsWith('CREATE ')) return { rows: [] };
      if (s.startsWith('INSERT INTO jyb_events')) {
        for (let i = 0; i < params.length; i++) store.events.push(JSON.parse(params[i]));
        return { rows: [] };
      }
      if (s.startsWith('INSERT INTO jyb_diag_bundles')) {
        const row = {
          id: store.nextId++, sid: params[0], raw_bytes: params[1], gz_bytes: params[2],
          first_t: params[3], last_t: params[4], payload: params[5], meta: params[6],
          received_at: new Date().toISOString(),
        };
        store.diags.push(row);
        return { rows: [row] };
      }
      if (s.startsWith('DELETE FROM jyb_diag_bundles')) return { rows: [] };
      if (s.startsWith('SELECT id, channel, arch, version, sha256, size, mandatory')) return { rows: [] };
      if (s.startsWith('SELECT id, version, sha256, manifest_body, signature, active FROM jyb_releases')) {
        const rows = store.releases.filter((r) => r.channel === params[0] && r.arch === params[1] && r.active);
        return { rows };
      }
      if (s.startsWith('SELECT sha256, size, exe, active FROM jyb_releases')) {
        const r = store.releases.find((x) => x.channel === params[0] && x.arch === params[1] && x.version === params[2]);
        return { rows: r ? [r] : [] };
      }
      if (s.startsWith('INSERT INTO jyb_releases')) {
        const row = {
          id: store.nextId++, channel: params[0], arch: params[1], version: params[2],
          sha256: params[3], size: params[4], exe: params[5], manifest_body: params[6],
          signature: params[7], mandatory: params[8], min_version: params[9], notes: params[10],
          active: true, created_at: new Date().toISOString(),
        };
        store.releases = store.releases.filter((r) => !(r.channel === row.channel && r.arch === row.arch && r.version === row.version));
        store.releases.push(row);
        return { rows: [row] };
      }
      if (s.startsWith('SELECT id, received_at, sid, raw_bytes, gz_bytes, first_t, last_t FROM jyb_diag_bundles')) {
        const rows = (params[0] ? store.diags.filter((d) => d.sid === params[0]) : store.diags).slice().reverse();
        return { rows: rows.slice(0, params[params.length - 1] || 20) };
      }
      if (s.startsWith('SELECT id, received_at, sid, raw_bytes, gz_bytes, first_t, last_t, payload FROM jyb_diag_bundles')) {
        const r = store.diags.find((d) => d.id === params[0]);
        return { rows: r ? [r] : [] };
      }
      // report 系列
      if (s.includes('FROM jyb_events WHERE received_at > now() - $1::interval AND') && s.includes('GROUP BY 1,2,3,4')) return { rows: [] };
      if (s.includes('FROM jyb_events WHERE received_at > now() - $1::interval') && s.includes('GROUP BY 1') && s.includes('AS ev')) return { rows: [] };
      if (s.includes('count(DISTINCT raw->>\'sid\')') && !s.includes('GROUP BY 1 ORDER BY max')) return { rows: [{ n: 0 }] };
      if (s.includes('GROUP BY 1,2 ORDER BY n DESC LIMIT 20')) return { rows: [] };
      if (s.includes('GROUP BY 1 ORDER BY max(received_at) DESC LIMIT 30')) return { rows: [] };
      if (s.includes('ORDER BY id DESC LIMIT 50')) return { rows: [] };
      if (s.includes('GROUP BY 1 ORDER BY n DESC LIMIT 50')) return { rows: [{ ev: 'app.start', n: 1, last: 'x', last_event: 'y' }] };
      if (s.includes('WHERE raw->>\'sid\' = $1 ORDER BY id ASC LIMIT 1000')) {
        return { rows: store.events.filter((e) => e.sid === params[0]).slice(0, 1000).map((raw) => ({
          received_at: new Date().toISOString(), event_time: raw.t || null, raw,
        })) };
      }
      return { rows: [] };
    },
  };
}

async function start(cfgExtra = {}) {
  const cfg = Object.assign(loadConfig({
    DATABASE_URL: 'postgres://u:p@localhost/db',
    JYB_INGEST_KEYS: 'oldkey,newkey',
    JYB_REPORT_KEY: 'reportkey',
    JYB_UPDATE_KEY: 'updatekey',
    JYB_ADMIN_KEY: 'adminkey',
    JYB_RATE_INGEST_RPM: '1000',
    JYB_RATE_UPDATE_DOWNLOAD_DAILY: '100',
    JYB_RATE_REPORT_RPM: '1000',
    JYB_RATE_ADMIN_RPM: '1000',
  }), cfgExtra);
  const pool = fakePool();
  const app = createServer({ config: cfg, pool });
  await new Promise((resolve) => app.server.listen(0, '127.0.0.1', resolve));
  return { app, pool, base: `http://127.0.0.1:${app.server.address().port}` };
}

test('config/keys/ip/schema/semver pure helpers', () => {
  assert.equal(normalizeConn('postgres://x?sslmode=require'), 'postgres://x?sslmode=verify-full');
  assert.ok(keyMatches('newkey', ['oldkey', 'newkey']));
  assert.ok(!keyMatches('oldkey', ['newkey']));
  assert.ok(!keyMatches('', ['']));
  const cfg = loadConfig({ JYB_INGEST_KEYS: ' a, b ,', JYB_REPORT_KEY: 'r' });
  assert.deepEqual(cfg.ingestKeys, ['a', 'b']);
  assert.equal(cfg.reportKey, 'r');
  assert.equal(clientIp({ headers: { 'cf-connecting-ip': '1.2.3.4' }, socket: { remoteAddress: '10.0.0.1' } }, cfg), '1.2.3.4');
  assert.equal(clientIp({ headers: { 'x-forwarded-for': '5.6.7.8, 10.0.0.1' }, socket: { remoteAddress: '10.0.0.1' } }, { trustProxy: true }), '5.6.7.8');
  assert.equal(clientIp({ headers: { 'cf-connecting-ip': '1.2.3.4' }, socket: { remoteAddress: '10.0.0.1' } }, { trustProxy: false }), '10.0.0.1');

  const e = sanitizeEvent({ ev: 'guard.job', sid: 's1', lvl: '2', pid: '12', msg: 'a\u0000b', evil: 'drop' });
  assert.equal(e.lvl, 2);
  assert.equal(e.pid, 12);
  assert.equal(e.evil, undefined);
  assert.ok(!e.msg.includes('\u0000'));
  assert.equal(sanitizeEvent({ sid: 's', lvl: 1 }), null);
  const docs = parseIngestLines('{"ev":"a","sid":"s"}\nnot-json\n{"ev":"b","sid":"s"}', 10);
  assert.equal(docs.length, 2);
  assert.throws(() => parseIngestLines('bad\nbad', 10), /bad_batch/);
  assert.deepEqual(parseSemver('1.2.3'), [1, 2, 3]);
  assert.equal(parseSemver('v1.2.3'), null);
  assert.ok(cmpSemver('1.2.10', '1.2.9') > 0);
  assert.equal(cmpSemver('1.2.3', '1.2.3'), 0);
});

test('rate limiter rpm and daily quota', () => {
  const cfg = { rates: { check: { rpm: 2 }, dl: { rpm: 100, daily: 1 } } };
  const rl = new RateLimiter(cfg);
  assert.equal(rl.check('check', '1.1.1.1').ok, true);
  assert.equal(rl.check('check', '1.1.1.1').ok, true);
  assert.equal(rl.check('check', '1.1.1.1').ok, false);
  assert.equal(rl.check('check', '2.2.2.2').ok, true);
  assert.equal(rl.check('dl', '1.1.1.1').ok, true);
  assert.equal(rl.check('dl', '1.1.1.1').ok, false);
});

test('ingest auth/validation and key isolation', async () => {
  const { app, base, pool } = await start();
  try {
    let r = await req(app.server, 'POST', '/ingest', { 'x-jyb-key': 'bad' }, '{"ev":"a","sid":"s1"}\n');
    assert.equal(r.status, 401);
    r = await req(app.server, 'POST', '/ingest', { 'x-jyb-key': 'newkey' }, '{"ev":"a","sid":"s1","lvl":2}\n');
    assert.equal(r.status, 200);
    assert.equal(pool.store.events.length, 1);
    r = await req(app.server, 'POST', '/ingest', { 'x-jyb-key': 'oldkey' }, '{"ev":"a","sid":"s2"}\n');
    assert.equal(r.status, 200);
    r = await req(app.server, 'POST', '/ingest', { 'x-jyb-key': 'reportkey' }, '{"ev":"a","sid":"s2"}\n');
    assert.equal(r.status, 401);
    r = await req(app.server, 'POST', '/ingest', { 'x-jyb-key': 'newkey' }, 'garbage');
    assert.equal(r.status, 400);
    // 报告接口不能接受 ingest key；旧 query key 仍可用于 report key
    r = await req(app.server, 'GET', '/report?hours=24', { 'x-jyb-report-key': 'newkey' });
    assert.equal(r.status, 401);
    r = await req(app.server, 'GET', '/report?hours=24&key=reportkey');
    assert.equal(r.status, 200);
    const rep = JSON.parse(r.body.toString());
    assert.equal(rep.window_hours, 24);
    r = await req(app.server, 'GET', '/timeline?sid=s1', { 'x-jyb-report-key': 'reportkey' });
    assert.equal(r.status, 200);
    const tl = JSON.parse(r.body.toString());
    assert.equal(tl.events[0].raw.sid, 's1');
    assert.ok(tl.events[0].event_time);
  } finally {
    await new Promise((resolve) => app.server.close(resolve));
  }
});

test('update publish/check/download and signature body passthrough', async () => {
  const { app, base, pool } = await start();
  try {
    const exe = Buffer.from('MZ fake exe payload');
    const sha = crypto.createHash('sha256').update(exe).digest('hex');
    const manifest = JSON.stringify({
      channel: 'friends', arch: 'x64', version: '1.2.1', sha256: sha,
      size: exe.length, mandatory: false, notes: 'test',
    });
    const body = {
      channel: 'friends', arch: 'x64', version: '1.2.1', sha256: sha, size: exe.length,
      manifest_body: manifest, signature: 'a'.repeat(88), exe_base64: exe.toString('base64'),
    };
    let r = await req(app.server, 'POST', '/admin/releases', { 'x-jyb-admin-key': 'updatekey', 'content-type': 'application/json' }, JSON.stringify(body));
    assert.equal(r.status, 401);
    r = await req(app.server, 'POST', '/admin/releases', { 'x-jyb-admin-key': 'adminkey', 'content-type': 'application/json' }, JSON.stringify(Object.assign({}, body, { sha256: '0'.repeat(64) })));
    assert.equal(r.status, 400);
    r = await req(app.server, 'POST', '/admin/releases', { 'x-jyb-admin-key': 'adminkey' }, JSON.stringify(body));
    assert.equal(r.status, 201);
    assert.equal(pool.store.releases.length, 1);

    r = await req(app.server, 'GET', '/update/check?channel=friends&arch=x64&version=1.2.0', { 'x-jyb-update-key': 'updatekey' });
    assert.equal(r.status, 200);
    assert.equal(r.body.toString(), manifest);
    assert.equal(r.headers['x-jyb-sig'], 'a'.repeat(88));
    assert.equal(r.headers.etag, '"' + crypto.createHash('sha256').update(manifest).digest('hex') + '"');

    r = await req(app.server, 'GET', '/update/check?channel=friends&arch=x64&version=1.2.0', { 'x-jyb-update-key': 'updatekey', 'if-none-match': r.headers.etag });
    assert.equal(r.status, 304);

    r = await req(app.server, 'GET', '/update/check?channel=friends&arch=x64&version=1.2.0', { 'x-jyb-update-key': 'bad' });
    assert.equal(r.status, 401);
    r = await req(app.server, 'GET', '/update/check?channel=friends&arch=arm&version=1.2.0', { 'x-jyb-update-key': 'updatekey' });
    assert.equal(r.status, 400);

    r = await req(app.server, 'GET', '/update/download?channel=friends&arch=x64&version=1.2.1', { 'x-jyb-update-key': 'updatekey' });
    assert.equal(r.status, 200);
    assert.equal(r.headers['content-type'], 'application/octet-stream');
    assert.ok(r.body.equals(exe));
    r = await req(app.server, 'GET', '/update/download?channel=friends&arch=x64&version=1.2.1', { 'x-jyb-update-key': 'updatekey', 'if-none-match': '"' + sha + '"' });
    assert.equal(r.status, 304);
    r = await req(app.server, 'GET', '/update/download?channel=friends&arch=x64&version=9.9.9', { 'x-jyb-update-key': 'updatekey' });
    assert.equal(r.status, 404);
  } finally {
    await new Promise((resolve) => app.server.close(resolve));
  }
});

test('diag upload/list/get gzip roundtrip and report key gate', async () => {
  const { app, pool } = await start();
  try {
    const nd = '{"t":"2026-12-17T05:00:00.000Z","sid":"s1","ev":"app.start","lvl":1}\n' +
      '{"t":"2026-12-17T05:00:01.000Z","sid":"s1","ev":"guard.summary","lvl":1}\n';
    let r = await req(app.server, 'POST', '/diag', { 'x-jyb-key': 'newkey' }, nd);
    assert.equal(r.status, 200);
    const up = JSON.parse(r.body.toString());
    assert.equal(pool.store.diags.length, 1);
    assert.ok(pool.store.diags[0].gz_bytes < Buffer.byteLength(nd) + 64);
    r = await req(app.server, 'POST', '/diag', { 'x-jyb-key': 'reportkey' }, nd);
    assert.equal(r.status, 401);
    r = await req(app.server, 'GET', '/diag/list?sid=s1', { 'x-jyb-report-key': 'reportkey' });
    assert.equal(r.status, 200);
    assert.equal(JSON.parse(r.body.toString()).bundles.length, 1);
    r = await req(app.server, 'GET', '/diag/get?id=' + up.id, { 'x-jyb-report-key': 'reportkey' });
    assert.equal(r.status, 200);
    assert.equal(r.body.toString(), nd);
    r = await req(app.server, 'GET', '/diag/get?id=' + up.id, { 'x-jyb-report-key': 'bad' });
    assert.equal(r.status, 401);
  } finally {
    await new Promise((resolve) => app.server.close(resolve));
  }
});
