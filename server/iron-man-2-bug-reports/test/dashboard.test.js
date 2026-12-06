import assert from 'node:assert/strict';
import { test } from 'node:test';
import { Script } from 'node:vm';
import { ADMIN_LIMITS, adminGuard, handleAdmin, isAdminPath } from '../src/admin.js';
import { ADMIN_CSP, ADMIN_HTML, ADMIN_JS } from '../src/admin_page.js';
import { INCIDENT } from '../src/incidents.js';
import { ADMIN_TOKEN, chunkFrame, dumpFields, fileReport, harness, syntheticDump, uploadDump } from './support.js';

const auth = { Authorization: `Bearer ${ADMIN_TOKEN}`, 'Content-Type': 'application/json' };
const ROUTES = [
  ['GET', '/admin/api/incidents'],
  ['GET', '/admin/api/incidents/IM2-AAAAAA'],
  ['DELETE', '/admin/api/incidents/IM2-AAAAAA'],
  ['GET', '/admin/api/incidents/IM2-AAAAAA/log'],
  ['GET', '/admin/api/incidents/IM2-AAAAAA/dump'],
  ['POST', '/admin/api/incidents/IM2-AAAAAA/status'],
];

test('the dashboard and its API answer 404 until a token is configured', async () => {
  for (const [method, path] of [['GET', '/admin'], ...ROUTES]) {
    const response = await handleAdmin(new Request(`https://local.invalid${path}`, { method }), {}, {});
    assert.equal(response.status, 404, `${method} ${path}`);
    const short = await handleAdmin(new Request(`https://local.invalid${path}`, { method }), { ADMIN_TOKEN: 'short' }, {});
    assert.equal(short.status, 404);
  }
});

test('every API route needs the bearer token, and a token in the URL does not count', async (t) => {
  const env = harness(t);
  const { answer } = fileReport(env);
  for (const [method, template] of ROUTES) {
    const path = template.replace('IM2-AAAAAA', answer.ticket);
    assert.equal((await env.adminApi(path, { method })).status, 401, `${method} ${path}`);
    assert.equal((await env.adminApi(path, { method, headers: { Authorization: 'Bearer wrong-token-for-report-admin' } })).status, 401);
    assert.equal((await env.adminApi(`${path}?token=${ADMIN_TOKEN}`, { method })).status, 401);
    assert.equal((await env.adminApi(path, { method, headers: { Authorization: ADMIN_TOKEN } })).status, 401);
  }
  assert.equal((await env.adminApi(`/admin/api/incidents/${answer.ticket}`, { headers: auth })).status, 200);
});

test('cookies are not accepted as authentication, so no CSRF surface exists', async (t) => {
  const env = harness(t);
  const response = await env.adminApi('/admin/api/incidents', { headers: { Cookie: `token=${ADMIN_TOKEN}` } });
  assert.equal(response.status, 401);
});

test('wrong tokens are limited per address, and the right token is never counted', async (t) => {
  const env = harness(t);
  const guard = adminGuard();
  const wrong = { headers: { Authorization: 'Bearer wrong-token-for-report-admin', 'CF-Connecting-IP': '198.51.100.7' } };
  for (let i = 0; i < ADMIN_LIMITS.failures.burst; i++) assert.equal((await env.adminApi('/admin/api/incidents', wrong, guard)).status, 401);
  assert.equal((await env.adminApi('/admin/api/incidents', wrong, guard)).status, 429);
  const right = { headers: { ...auth, 'CF-Connecting-IP': '198.51.100.7' } };
  assert.equal((await env.adminApi('/admin/api/incidents', right, guard)).status, 429, 'a blocked address stays blocked until it refills');
  const other = { headers: { ...auth, 'CF-Connecting-IP': '203.0.113.7' } };
  assert.equal((await env.adminApi('/admin/api/incidents', other, guard)).status, 200);
  env.advance(11 * 60 * 1000);
  assert.equal((await env.adminApi('/admin/api/incidents', right, guard)).status, 200);
});

test('operations are limited per address', async (t) => {
  const env = harness(t);
  const guard = adminGuard();
  const request = { headers: { ...auth, 'CF-Connecting-IP': '198.51.100.8' } };
  let refused = 0;
  for (let i = 0; i < ADMIN_LIMITS.operations.burst + 10; i++) {
    if ((await env.adminApi('/admin/api/incidents', request, guard)).status === 429) refused += 1;
  }
  assert.equal(refused, 10);
});

test('the list is paged with real counts and validates its parameters', async (t) => {
  const env = harness(t);
  for (let i = 0; i < 5; i++) {
    fileReport(env, {}, { token: String(i).repeat(64), ip: `192.0.2.${10 + i}` });
    env.advance(10);
  }
  const first = await (await env.adminApi('/admin/api/incidents?limit=2&offset=0', { headers: auth })).json();
  assert.equal(first.incidents.length, 2);
  assert.equal(first.total, 5);
  assert.equal(first.counts.new, 5);
  const second = await (await env.adminApi('/admin/api/incidents?limit=2&offset=2', { headers: auth })).json();
  assert.equal(second.incidents.length, 2);
  assert.notEqual(second.incidents[0].ticket, first.incidents[0].ticket);
  const all = await (await env.adminApi('/admin/api/incidents', { headers: auth })).json();
  assert.equal(all.incidents.length, 5);
  assert.ok(all.incidents[0].ms >= all.incidents[4].ms);
  for (const query of ['limit=0', 'limit=501', 'limit=-1', 'limit=abc', 'offset=-1', 'offset=1e3', 'limit=1.5', `offset=${INCIDENT.kept + 1}`]) {
    assert.equal((await env.adminApi(`/admin/api/incidents?${query}`, { headers: auth })).status, 400, query);
  }
});

test('the list counts New by the real status and shows the feedback and dump state', async (t) => {
  const env = harness(t);
  const bytes = syntheticDump(100000);
  const a = fileReport(env, dumpFields(bytes), { token: 'a'.repeat(64) });
  uploadDump(a.call, a.claim, bytes);
  const b = fileReport(env, {}, { token: 'b'.repeat(64), ip: '192.0.2.2' });
  const c = fileReport(env, dumpFields(bytes), { token: 'c'.repeat(64), ip: '192.0.2.3' });
  c.call('incident.dump', c.claim);
  await env.adminApi(`/admin/api/incidents/${b.answer.ticket}/status`, { method: 'POST', headers: auth, body: JSON.stringify({ status: 'investigating' }) });
  const list = await (await env.adminApi('/admin/api/incidents', { headers: auth })).json();
  assert.equal(list.counts.new, 2);
  assert.equal(list.counts.investigating, 1);
  const byTicket = Object.fromEntries(list.incidents.map((r) => [r.ticket, r]));
  assert.equal(byTicket[a.answer.ticket].dump_status, 'stored');
  assert.equal(byTicket[b.answer.ticket].dump_status, 'none');
  assert.equal(byTicket[c.answer.ticket].dump_status, 'uploading');
});

test('the report detail carries the build facts, the status and the dump summary', async (t) => {
  const env = harness(t);
  const { answer } = fileReport(env, {
    title_id: '53450836', media_id: '2DF670B9', game_build: 'Iron Man 2 0.0.0.1', xex_sha256: 'A'.repeat(64),
    log_text: 'Build diagnostics: schema=im2-build-diagnostics/1\nBuild diagnostics: locator=none\nother line\n',
  });
  const detail = await (await env.adminApi(`/admin/api/incidents/${answer.ticket}`, { headers: auth })).json();
  assert.equal(detail.title_id, '53450836');
  assert.equal(detail.media_id, '2DF670B9');
  assert.equal(detail.xex_sha256, 'A'.repeat(64));
  assert.equal(detail.status, 'new');
  assert.equal(detail.dump_status, 'none');
  assert.match(detail.log_text, /Build diagnostics: locator=none/);
  assert.equal((await env.adminApi('/admin/api/incidents/IM2-ZZZZZZ', { headers: auth })).status, 404);
  assert.equal((await env.adminApi('/admin/api/incidents/not-a-ticket', { headers: auth })).status, 400);
});

test('a finished dump downloads as a safe attachment and an unfinished one does not', async (t) => {
  const env = harness(t);
  const bytes = syntheticDump(120000);
  const { call, claim } = fileReport(env, dumpFields(bytes));
  const early = await env.adminApi(`/admin/api/incidents/${claim.ticket}/dump`, { headers: auth });
  assert.equal(early.status, 404);
  call('incident.dump', claim);
  call.chunk(chunkFrame(0, bytes.subarray(0, 65536)));
  assert.equal((await env.adminApi(`/admin/api/incidents/${claim.ticket}/dump`, { headers: auth })).status, 404);
  uploadDump(call, claim, bytes);
  const response = await env.adminApi(`/admin/api/incidents/${claim.ticket}/dump`, { headers: auth });
  assert.equal(response.status, 200);
  assert.equal(response.headers.get('Content-Type'), 'application/octet-stream');
  assert.equal(response.headers.get('Cache-Control'), 'no-store');
  assert.equal(response.headers.get('X-Content-Type-Options'), 'nosniff');
  assert.equal(response.headers.get('Content-Disposition'), `attachment; filename="${claim.ticket}-iron_man_2_003.dmp"`);
  assert.deepEqual(new Uint8Array(await response.arrayBuffer()), bytes);
});

test('the download name is built from validated parts only', async () => {
  const { dumpDownloadName, logDownloadName } = await import('../src/incidents.js');
  const incident = { ticket: 'IM2-AAAAAA' };
  assert.equal(dumpDownloadName(incident, 'iron_man_2_003.dmp'), 'IM2-AAAAAA-iron_man_2_003.dmp');
  assert.equal(dumpDownloadName(incident, '../evil"\r\nX: y.dmp'), 'IM2-AAAAAA.dmp');
  assert.equal(dumpDownloadName({ ticket: 'x"\r\n' }, 'iron_man_2_003.dmp'), 'iron-man-2-crash-report.dmp');
  assert.equal(logDownloadName({ ticket: 'IM2-AAAAAA', log_file: 'a"b.log' }), 'IM2-AAAAAA.log');
});

test('deleting a report removes everything stored for it, and only after authentication', async (t) => {
  const env = harness(t);
  const bytes = syntheticDump(120000);
  const keep = fileReport(env, {}, { token: 'b'.repeat(64), ip: '192.0.2.2' });
  const { call, claim, answer } = fileReport(env, dumpFields(bytes));
  uploadDump(call, claim, bytes);
  await env.adminApi(`/admin/api/incidents/${answer.ticket}/status`, { method: 'POST', headers: auth, body: JSON.stringify({ status: 'awaiting_player_test' }) });
  assert.equal((await env.adminApi(`/admin/api/incidents/${answer.ticket}`, { method: 'DELETE' })).status, 401);
  assert.ok(env.hub.desk.get(answer.ticket));
  const deleted = await env.adminApi(`/admin/api/incidents/${answer.ticket}`, { method: 'DELETE', headers: auth });
  assert.equal(deleted.status, 200);
  assert.deepEqual(await deleted.json(), { deleted: true });
  for (const [table, column] of [['incidents', 'ticket'], ['incident_tracking', 'ticket'], ['incident_dumps', 'ticket'], ['incident_dump_chunks', 'ticket']]) {
    assert.equal(env.db.prepare(`SELECT COUNT(*) AS n FROM ${table} WHERE ${column} = ?`).get(answer.ticket).n, 0, table);
  }
  assert.equal((await env.adminApi(`/admin/api/incidents/${answer.ticket}`, { method: 'DELETE', headers: auth })).status, 404);
  assert.equal(call('incident.read', claim).code, 'not_found');
  assert.deepEqual(call('incident.status', { reports: [claim] }).reports, []);
  assert.equal((await env.adminApi(`/admin/api/incidents/${answer.ticket}/dump`, { headers: auth })).status, 404);
  assert.equal(keep.call('incident.read', keep.claim).code, 'ok');
});

test('a rolled back delete leaves the report whole', (t) => {
  const env = harness(t);
  const { claim, answer } = fileReport(env);
  const original = env.hub.desk.sql.run;
  env.hub.desk.sql.run = (query, ...args) => {
    if (query.startsWith('DELETE FROM incident_dumps WHERE ticket')) throw new Error('disk failed');
    return original(query, ...args);
  };
  assert.throws(() => env.hub.desk.remove(answer.ticket), /disk failed/);
  env.hub.desk.sql.run = original;
  assert.ok(env.hub.desk.get(answer.ticket));
  assert.equal(env.hub.desk.claimed(claim).ticket, answer.ticket);
});

test('the admin can ask for a new test and the request gets its own revision', async (t) => {
  const env = harness(t);
  const { answer, call, claim } = fileReport(env);
  const post = (body) => env.adminApi(`/admin/api/incidents/${answer.ticket}/status`, { method: 'POST', headers: auth, body: JSON.stringify(body) });
  const first = await (await post({ status: 'awaiting_player_test', player_message: 'Try 0.2.0.' })).json();
  env.advance(1000);
  const same = await (await post({ status: 'awaiting_player_test', player_message: 'Try 0.2.0.' })).json();
  assert.equal(same.status_updated_at, first.status_updated_at);
  const again = await (await post({ status: 'awaiting_player_test', player_message: 'Try 0.2.0.', retest: true })).json();
  assert.ok(again.status_updated_at > first.status_updated_at);
  assert.equal(call('incident.status', { reports: [claim] }).reports[0].test_feedback, 'pending');
  assert.equal((await post({ status: 'fixed', retest: true })).status, 400);
  assert.equal((await post({ status: 'nope' })).status, 400);
  assert.equal((await env.adminApi('/admin/api/incidents/IM2-ZZZZZZ/status', { method: 'POST', headers: auth, body: JSON.stringify({ status: 'closed' }) })).status, 404);
  assert.equal((await env.adminApi(`/admin/api/incidents/${answer.ticket}/status`, { method: 'POST', headers: auth, body: `{"status":"closed","pad":"${'x'.repeat(9000)}"}` })).status, 413);
  assert.equal((await env.adminApi(`/admin/api/incidents/${answer.ticket}/status`, { method: 'POST', headers: auth, body: '{bad' })).status, 400);
});

test('wrong methods and unknown paths answer without leaking', async (t) => {
  const env = harness(t);
  const { answer } = fileReport(env);
  assert.equal((await env.adminApi(`/admin/api/incidents/${answer.ticket}`, { method: 'PUT', headers: auth })).status, 405);
  assert.equal((await env.adminApi(`/admin/api/incidents/${answer.ticket}/dump`, { method: 'DELETE', headers: auth })).status, 405);
  assert.equal((await env.adminApi('/admin/api/other', { headers: auth })).status, 404);
  assert.equal((await env.adminApi('/admin/api/incidents/a/b/c', { headers: auth })).status, 404);
  assert.equal(isAdminPath('/admin'), true);
  assert.equal(isAdminPath('/administrator'), false);
});

test('an unavailable store answers 502 and not an error page', async (t) => {
  const env = harness(t);
  const response = await handleAdmin(new Request('https://local.invalid/admin/api/incidents', { headers: auth }), { ADMIN_TOKEN }, {
    incidents: () => { throw new Error('boom'); },
  }, () => {}, adminGuard());
  assert.equal(response.status, 502);
  assert.equal(env.hub.desk.counts().total, 0);
});

test('the page embeds no token, loads nothing from outside and renders reports as text', () => {
  assert.ok(!ADMIN_HTML.includes(ADMIN_TOKEN));
  assert.doesNotThrow(() => new Script(ADMIN_JS));
  assert.ok(!/innerHTML|outerHTML|insertAdjacentHTML|document\.write|eval\(|new Function/.test(ADMIN_JS));
  assert.ok(!/<script[^>]+src=|<link[^>]+href=|@import|https?:\/\//.test(ADMIN_HTML.replace(/https?:\/\/www\.w3\.org[^"']*/g, '')));
  assert.match(ADMIN_CSP, /default-src 'none'/);
  assert.match(ADMIN_CSP, /script-src 'sha256-[A-Za-z0-9+/=]+'/);
  assert.match(ADMIN_CSP, /connect-src 'self'/);
  assert.match(ADMIN_CSP, /frame-ancestors 'none'/);
  assert.doesNotMatch(ADMIN_CSP, /unsafe-inline|unsafe-eval/);
  assert.doesNotMatch(ADMIN_JS, /\?token=|[?&]access_token=|document\.cookie/);
  assert.match(ADMIN_JS, /credentials: 'omit'/);
});

test('the page offers feedback filters, a dump download, a delete confirmation and a new test request', () => {
  for (const id of ['bug-feedback-filter', 'bug-dump', 'bug-delete', 'bug-delete-confirm', 'bug-delete-yes', 'bug-retest', 'bug-more', 'bug-new', 'bug-diagnostics']) {
    assert.match(ADMIN_HTML, new RegExp(`id="${id}"`), id);
  }
  for (const text of ['Awaiting response', 'Player confirmed fixed', 'Still happening', 'Awaiting player test', 'Ask for a new test', 'Download crash dump']) {
    assert.ok(ADMIN_HTML.includes(text), text);
  }
  assert.match(ADMIN_JS, /method: 'DELETE'/);
  assert.match(ADMIN_JS, /retest = true/);
});

test('the page script shows untrusted text only through textContent', () => {
  const calls = [];
  const elements = new Map();
  const make = (tag) => ({
    tag, children: [], style: {}, dataset: {}, hidden: false, value: '', className: '',
    set textContent(value) { calls.push(['text', value]); this.text = value; },
    get textContent() { return this.text; },
    appendChild(child) { this.children.push(child); return child; },
    removeChild(child) { this.children.splice(this.children.indexOf(child), 1); },
    get firstChild() { return this.children[0] ?? null; },
    addEventListener() {},
    focus() {},
  });
  const document = {
    getElementById: (id) => { if (!elements.has(id)) elements.set(id, make('x')); return elements.get(id); },
    createElement: (tag) => make(tag),
    hidden: false,
  };
  const payload = '<img src=x onerror=alert(1)>';
  const sandbox = {
    document, window: {}, sessionStorage: { getItem: () => 'token-for-test-only-123', setItem() {}, removeItem() {} },
    navigator: {}, Intl, URL, setTimeout, setInterval: () => 0, clearInterval() {}, Object, Array, Number, String, Promise, JSON, Math, Error,
    fetch: (path) => Promise.resolve({
      ok: true, status: 200, headers: { get: () => 'application/json' },
      json: () => Promise.resolve({
        incidents: [{ ticket: 'IM2-AAAAAA', ms: 1780000000000, launcher_version: payload, guest: payload, platform: payload, operating_system: payload,
          preview: payload, status: 'new', player_feedback: '', dump_status: 'none', game_build: payload }],
        total: 1, counts: { new: 1 }, awaiting_response: 0, path,
      }),
    }),
  };
  new Script(ADMIN_JS).runInNewContext(sandbox);
  return new Promise((resolve) => setTimeout(resolve, 20)).then(() => {
    assert.ok(calls.some(([, value]) => value === payload), 'the payload reached the page');
    assert.ok(calls.every(([, value]) => typeof value === 'string'));
  });
});
