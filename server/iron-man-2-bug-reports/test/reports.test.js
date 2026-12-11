import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { DatabaseSync } from 'node:sqlite';
import { test } from 'node:test';
import { INCIDENT, incidentTicket } from '../src/incidents.js';
import { sha256Hex } from '../src/sha256.js';
import { START, fileReport, harness, hello, packageBody, tokenFor } from './support.js';

const OLD_SCHEMA = [
  `CREATE TABLE report_meta (k TEXT PRIMARY KEY, v TEXT NOT NULL)`,
  `CREATE TABLE incidents (ticket TEXT PRIMARY KEY, ms INTEGER NOT NULL, launcher_version TEXT NOT NULL, guest TEXT NOT NULL,
    platform TEXT NOT NULL, operating_system TEXT NOT NULL, runtime TEXT NOT NULL, description TEXT NOT NULL, log_file TEXT NOT NULL,
    log_clipped TEXT NOT NULL, log_text TEXT NOT NULL)`,
  `CREATE TABLE incident_quota (account_key TEXT NOT NULL, address_key TEXT NOT NULL, ms INTEGER NOT NULL)`,
  `CREATE TABLE incident_tracking (ticket TEXT PRIMARY KEY, receipt_hash TEXT NOT NULL, submitted_ms INTEGER NOT NULL,
    status TEXT NOT NULL, status_ms INTEGER NOT NULL, fixed_version TEXT NOT NULL, player_message TEXT NOT NULL)`,
  `CREATE TABLE incident_dumps (ticket TEXT PRIMARY KEY, file TEXT NOT NULL, bytes INTEGER NOT NULL, complete INTEGER NOT NULL, ms INTEGER NOT NULL)`,
  `CREATE TABLE incident_dump_chunks (ticket TEXT NOT NULL, pos INTEGER NOT NULL, data BLOB NOT NULL, PRIMARY KEY (ticket, pos))`,
];

function oldStore() {
  const db = new DatabaseSync(':memory:');
  for (const statement of OLD_SCHEMA) db.exec(statement);
  const salt = 'ab'.repeat(16);
  const receipt = '7'.repeat(64);
  db.prepare('INSERT INTO report_meta (k, v) VALUES (?, ?)').run('salt', salt);
  db.prepare(`INSERT INTO incidents VALUES ('IM2-HNKMPQ', ?, '0.0.1', 'Iron Man 2 (Xbox 360) 0.0.0.1 (53450836)', 'Windows', 'Windows 11',
    'ReXGlue SDK 0.10.0', 'An old report from before schema 2.', 'iron_man_2_001.log', 'no', 'old log line')`).run(START - 5000);
  db.prepare(`INSERT INTO incident_tracking VALUES ('IM2-HNKMPQ', ?, ?, 'investigating', ?, '', 'Looking into it.')`)
    .run(sha256Hex(`${salt}|receipt|${receipt}`), START - 5000, START - 1000);
  return { db, receipt };
}

test('a store from before schema 2 gains columns, keeps its rows and its receipts', (t) => {
  const { db, receipt } = oldStore();
  t.after(() => db.close());
  const env = harness(t, { database: db });
  const call = env.connect();
  const claim = { ticket: 'IM2-HNKMPQ', receipt };
  const status = call('incident.status', { reports: [claim] }).reports[0];
  assert.equal(status.status, 'investigating');
  assert.equal(status.player_message, 'Looking into it.');
  assert.equal(status.test_feedback, undefined);
  const read = call('incident.read', claim).report;
  assert.equal(read.description, 'An old report from before schema 2.');
  assert.equal(read.title_id, '');
  assert.equal(read.game_build, '');
  assert.equal(read.dump_status, 'none');
  const columns = db.prepare('PRAGMA table_info(incident_tracking)').all().map((c) => c.name);
  for (const name of ['feedback', 'feedback_revision', 'message_ms', 'request_hash', 'payload_hash']) assert.ok(columns.includes(name), name);
  assert.equal(env.hub.desk.list().incidents[0].player_feedback, '');
});

test('opening a store twice changes nothing and an old report still takes a status', (t) => {
  const { db, receipt } = oldStore();
  t.after(() => db.close());
  harness(t, { database: db });
  const env = harness(t, { database: db });
  const saved = env.hub.desk.setStatus('IM2-HNKMPQ', { status: 'awaiting_player_test', fixed_version: '', player_message: 'Please test.' }, START);
  assert.equal(saved.status, 'awaiting_player_test');
  const call = env.connect();
  const claim = { ticket: 'IM2-HNKMPQ', receipt };
  const answer = call('incident.feedback', { ...claim, revision: saved.status_updated_at, result: 'fixed', launcher_version: '0.2.0', game_build: '' });
  assert.equal(answer.code, 'ok');
  assert.equal(call('incident.status', { reports: [claim] }).reports[0].test_feedback, 'fixed');
});

test('a launcher that predates schema 2 files a report the new service accepts', (t) => {
  const env = harness(t);
  const call = env.connect();
  assert.equal(call('hello', { ...hello(tokenFor('a')), version: '0.0.1', platform: 'Windows' }).code, 'ok');
  const old = packageBody();
  for (const key of ['title_id', 'media_id', 'game_build', 'xex_sha256', 'request_id', 'dump_file']) assert.ok(!(key in old));
  const filed = call('incident.file', old);
  assert.equal(filed.code, 'ok');
  assert.equal(filed.dump_status, 'none');
  assert.equal(env.hub.desk.get(filed.ticket).title_id, '');
});

test('report retention keeps the newest reports and a status for longer than a log', (t) => {
  const env = harness(t);
  const desk = env.hub.desk;
  const file = (i) => {
    const ticket = incidentTicket(new Uint8Array([i % 32, (i >> 5) % 32, (i >> 10) % 32, 1, 2, 3]));
    desk.file({ ...packageBody(), title_id: '', media_id: '', game_build: '', xex_sha256: '' }, ticket, `acct${i}`, 'addr', START + i);
    desk.track(ticket, 'a'.repeat(64), START + i);
    return ticket;
  };
  const tickets = [];
  for (let i = 0; i < INCIDENT.kept + 5; i++) tickets.push(file(i));
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incidents').get().n, INCIDENT.kept);
  assert.equal(desk.get(tickets[0]), null);
  assert.ok(desk.get(tickets.at(-1)));
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_tracking').get().n, INCIDENT.kept + 5, 'statuses outlive their logs');
  assert.equal(desk.status(tickets[0]).status, 'new');
  assert.equal(desk.report({ ticket: tickets[0], receipt: 'a'.repeat(64) }), null);
});

test('quota rows and request keys expire on the synthetic clock', (t) => {
  const env = harness(t);
  fileReport(env, { request_id: 'a'.repeat(64) });
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_quota').get().n, 1);
  env.advance(24 * 3600 * 1000 + 1);
  env.hub.maintain(env.clock.now);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_quota').get().n, 0);
  assert.equal(env.db.prepare("SELECT request_hash FROM incident_tracking").get().request_hash, '');
});

test('the effective retention values are the documented ones', () => {
  assert.equal(INCIDENT.kept, 500);
  assert.equal(INCIDENT.statusKept, 5000);
  assert.equal(INCIDENT.dumpsKept, 100);
  assert.equal(INCIDENT.dumpPendingMs, 24 * 3600 * 1000);
  assert.equal(INCIDENT.requestKeyMs, 24 * 3600 * 1000);
  assert.equal(INCIDENT.dumpBytes, 8 * 1024 * 1024);
  assert.equal(INCIDENT.dumpChunkBytes, 64 * 1024);
  assert.equal(INCIDENT.logBytes, 64 * 1024);
});

test('the Worker configuration is dedicated, additive and carries no secret', () => {
  const toml = readFileSync(new URL('../wrangler.toml', import.meta.url), 'utf8');
  assert.match(toml, /^name = "iron-man-2-bug-reports"$/m);
  assert.match(toml, /main = "src\/worker\.js"/);
  assert.match(toml, /workers_dev = true/);
  assert.match(toml, /name = "REPORTS"\s*\nclass_name = "IronMan2Reports"/);
  assert.equal((toml.match(/\[\[migrations\]\]/g) ?? []).length, 1, 'no new Durable Object migration');
  assert.match(toml, /tag = "v1"\s*\nnew_sqlite_classes = \["IronMan2Reports"\]/);
  assert.doesNotMatch(toml, /IM2_DASHBOARD_TOKEN|secret|token\s*=|Bearer|account_id|zone_id|routes?\s*=|\[vars\]/i);
  for (const other of ['dragon', 'tmnt', 'turtles', 'ninja']) assert.ok(!toml.toLowerCase().includes(other), other);
});

test('another game cannot use this service', (t) => {
  const { connect } = harness(t);
  const call = connect();
  for (const game of ['dragon', 'tmnt', 'iron-man-3', '']) assert.equal(call('hello', { ...hello(tokenFor('a')), game }).code, 'bad_game');
});
