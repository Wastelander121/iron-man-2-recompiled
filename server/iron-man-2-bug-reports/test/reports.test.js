import assert from 'node:assert/strict';
import { DatabaseSync } from 'node:sqlite';
import { test } from 'node:test';
import { Script } from 'node:vm';
import { handleAdmin } from '../src/admin.js';
import { ADMIN_JS } from '../src/admin_page.js';
import { playerIdFor } from '../src/protocol.js';
import { ReportHub } from '../src/report_hub.js';

function harness(t) {
  const db = new DatabaseSync(':memory:');
  t.after(() => db.close());
  const sql = {
    all: (query, ...args) => db.prepare(query).all(...args),
    get: (query, ...args) => db.prepare(query).get(...args),
    run: (query, ...args) => db.prepare(query).run(...args),
  };
  let now = 1780000000000;
  const sockets = [];
  const hub = new ReportHub({
    sql,
    transaction(fn) {
      db.exec('BEGIN');
      try { fn(); db.exec('COMMIT'); } catch (error) { db.exec('ROLLBACK'); throw error; }
    },
    sockets: () => sockets,
    now: () => now,
    log: (message) => assert.fail(message),
  });
  function connect(ip = '192.0.2.1') {
    let attachment = hub.admit(ip);
    assert.ok(attachment);
    let answer;
    let seq = 0;
    const socket = {
      attachment: () => attachment,
      setAttachment: (value) => { attachment = value; },
      send: (text) => { answer = JSON.parse(text); },
    };
    sockets.push(socket);
    return (op, payload) => {
      hub.message(socket, JSON.stringify({ op, seq: ++seq, ...payload }));
      assert.equal(answer.re, seq);
      return answer;
    };
  }
  return { hub, connect, advance: (ms) => { now += ms; } };
}

const hello = (token) => ({
  proto: 4, game: 'iron-man-2', build: 1, guest: 'base', token, player: playerIdFor(token),
  presence: false, relay: false,
});

function packageBody(overrides = {}) {
  return {
    description: 'The launcher closes on the Play page.',
    launcher_version: '0.0.1',
    guest: 'Iron Man 2 (Xbox 360) 0.0.0.1 (53450836)',
    platform: 'Windows',
    operating_system: 'Windows 11',
    runtime: 'ReXGlue SDK 0.10.0',
    log_file: 'iron_man_2_003.log',
    log_clipped: 'no',
    log_text: 'Runtime configuration:\nRuntime OS: Windows 11\n',
    ...overrides,
  };
}

test('reports retain private receipts, status and player messages', async (t) => {
  const { hub, connect } = harness(t);
  const outgoing = connect();
  const token = 'a'.repeat(64);
  assert.equal(outgoing('incident.file', packageBody()).code, 'no_session');
  assert.equal(outgoing('hello', hello(token)).code, 'ok');
  const answer = outgoing('incident.file', packageBody({ log_text: 'line\n'.repeat(3000) }));
  assert.equal(answer.code, 'ok');
  assert.match(answer.ticket, /^IM2-[A-HJ-NP-Z2-9]{6}$/);
  assert.match(answer.receipt, /^[0-9a-f]{64}$/);
  const pull = connect('192.0.2.2');
  const claim = { ticket: answer.ticket, receipt: answer.receipt };
  const wrong = { ...claim, receipt: '0'.repeat(64) };
  assert.deepEqual(pull('incident.status', { reports: [wrong] }).reports, []);
  assert.equal(pull('incident.read', wrong).code, 'not_found');
  assert.equal(pull('incident.read', claim).report.log_text.length, 15000);
  const adminToken = 'test-token-for-report-admin';
  const api = (path, init = {}) => handleAdmin(new Request('https://local.invalid' + path, init),
    { ADMIN_TOKEN: adminToken }, {
      incidents: () => hub.desk.list(),
      incident: (id) => hub.incident(id),
      setIncidentStatus: (id, change) => hub.desk.setStatus(id, change, 1780000000010),
    });
  assert.equal((await api('/admin/api/incidents')).status, 401);
  const headers = { Authorization: 'Bearer ' + adminToken, 'Content-Type': 'application/json' };
  const result = await api('/admin/api/incidents/' + answer.ticket + '/status', {
    method: 'POST', headers, body: JSON.stringify({ status: 'investigating', player_message: 'We are checking this.' }),
  });
  assert.equal(result.status, 200);
  const reports = pull('incident.status', { reports: [claim] }).reports;
  assert.equal(reports[0].status, 'investigating');
  assert.equal(reports[0].player_message, 'We are checking this.');
  const log = await api('/admin/api/incidents/' + answer.ticket + '/log', { headers });
  assert.equal((await log.text()).length, 15000);
  assert.match(log.headers.get('Content-Disposition'), /iron_man_2_003\.log/);
});

test('worker rejects foreign identity, unsafe report fields and hourly overuse', (t) => {
  const { connect, advance } = harness(t);
  const call = connect();
  const identity = hello('b'.repeat(64));
  assert.equal(call('hello', { ...identity, game: 'foreign-title' }).code, 'bad_game');
  assert.equal(call('hello', identity).code, 'ok');
  assert.equal(call('incident.file', packageBody({ log_file: '../settings.log' })).code, 'bad_request');
  assert.equal(call('incident.file', packageBody()).code, 'ok');
  assert.equal(call('incident.file', packageBody()).code, 'ok');
  assert.equal(call('incident.file', packageBody()).code, 'incident_hourly_limit');
  advance(3600001);
  assert.equal(call('incident.file', packageBody()).code, 'ok');
});

test('admin is disabled until configured and the inline script parses', async () => {
  const response = await handleAdmin(new Request('https://local.invalid/admin'), {}, {});
  assert.equal(response.status, 404);
  assert.doesNotThrow(() => new Script(ADMIN_JS));
});
