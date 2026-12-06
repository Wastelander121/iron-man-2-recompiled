import assert from 'node:assert/strict';
import { test } from 'node:test';
import { INCIDENT } from '../src/incidents.js';
import { OPERATION_LIMITS } from '../src/report_hub.js';
import { GUEST, fileReport, harness, hello, packageBody, requestId, tokenFor } from './support.js';

test('hello announces what the service can do', (t) => {
  const { connect } = harness(t);
  const call = connect();
  const answer = call('hello', hello(tokenFor('a')));
  assert.equal(answer.code, 'ok');
  assert.deepEqual(answer.capabilities, {
    bug_reports: true,
    report_schema: 2,
    incident_feedback: true,
    incident_dump: true,
    incident_idempotent: true,
    dump_chunk_bytes: 65536,
    dump_max_bytes: 8 * 1024 * 1024,
  });
});

test('a report is filed once and its receipt is never stored in the clear', (t) => {
  const env = harness(t);
  const { answer } = fileReport(env, packageBody({ log_text: 'line\n'.repeat(3000) }));
  assert.match(answer.ticket, /^IM2-[A-HJ-NP-Z2-9]{6}$/);
  assert.match(answer.receipt, /^[0-9a-f]{64}$/);
  for (const table of ['incidents', 'incident_tracking', 'incident_quota', 'report_meta']) {
    const rows = JSON.stringify(env.db.prepare(`SELECT * FROM ${table}`).all());
    assert.ok(!rows.includes(answer.receipt), `${table} holds the receipt`);
  }
  const tracked = env.db.prepare('SELECT receipt_hash FROM incident_tracking').get();
  assert.equal(tracked.receipt_hash, env.hub.desk.receiptHash(answer.receipt));
  assert.notEqual(tracked.receipt_hash, answer.receipt);
});

test('the report id alone is not enough, and a wrong receipt looks like an unknown report', (t) => {
  const env = harness(t);
  const { claim } = fileReport(env);
  const other = env.connect('192.0.2.2');
  const wrong = { ticket: claim.ticket, receipt: '0'.repeat(64) };
  const unknown = { ticket: 'IM2-AAAAAA', receipt: claim.receipt };
  assert.deepEqual(other('incident.status', { reports: [wrong, unknown] }).reports, []);
  assert.equal(other('incident.read', wrong).code, 'not_found');
  assert.equal(other('incident.read', unknown).code, 'not_found');
  assert.equal(other('incident.read', { ticket: claim.ticket }).code, 'bad_request');
  assert.equal(other('incident.read', claim).code, 'ok');
  assert.equal(other('incident.read', { ...claim, extra: 1 }).code, 'bad_request');
  const read = other('incident.read', claim).report;
  assert.ok(!('receipt' in read));
  assert.ok(!JSON.stringify(read).includes(claim.receipt));
});

test('a report keeps what the launcher announced about the game and nothing it did not', (t) => {
  const env = harness(t);
  const facts = {
    title_id: '53450836',
    media_id: '2DF670B9',
    game_build: 'Iron Man 2 (Xbox 360) 0.0.0.1',
    xex_sha256: 'EA0353A957D3C7367544131605D3EEDF04FA1A2911A94465E93F3F688A6F9A3C',
  };
  const { claim } = fileReport(env, facts);
  const stored = env.hub.desk.get(claim.ticket);
  for (const [key, value] of Object.entries(facts)) assert.equal(stored[key], value);
  const call = env.connect('192.0.2.9');
  assert.equal(call('hello', hello(tokenFor('c'))).code, 'ok');
  for (const bad of [{ title_id: '5345' }, { media_id: 'zzzzzzzz' }, { xex_sha256: 'abc' }, { game_build: 'x'.repeat(65) }, { unknown: 'x' }]) {
    assert.notEqual(call('incident.file', packageBody(bad)).code, 'ok', JSON.stringify(bad));
  }
  assert.equal(call('incident.file', packageBody({ title_id: '', media_id: '', xex_sha256: '' })).code, 'ok');
});

test('a retry with the same request id returns the same report, receipt and time', (t) => {
  const env = harness(t);
  const call = env.connect();
  assert.equal(call('hello', hello(tokenFor('a'))).code, 'ok');
  const first = call('incident.file', packageBody({ request_id: requestId() }));
  assert.equal(first.code, 'ok');
  assert.ok(!first.replayed);
  env.advance(5000);
  const again = call('incident.file', packageBody({ request_id: requestId() }));
  assert.equal(again.code, 'ok');
  assert.equal(again.replayed, true);
  assert.equal(again.ticket, first.ticket);
  assert.equal(again.receipt, first.receipt);
  assert.equal(again.submitted_at, first.submitted_at);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incidents').get().n, 1);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_quota').get().n, 1);
  const lookup = env.connect('192.0.2.7');
  assert.equal(lookup('incident.read', { ticket: first.ticket, receipt: again.receipt }).code, 'ok');
});

test('a retry does not use up the quota and survives a new connection', (t) => {
  const env = harness(t);
  const first = fileReport(env, { request_id: requestId('b') });
  for (let i = 0; i < 5; i++) {
    const call = env.connect('192.0.2.3');
    assert.equal(call('hello', hello(tokenFor('a'))).code, 'ok');
    const again = call('incident.file', packageBody({ request_id: requestId('b') }));
    assert.equal(again.code, 'ok');
    assert.equal(again.ticket, first.answer.ticket);
  }
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_quota').get().n, 1);
});

test('the same request id with different content is refused, and another id files another report', (t) => {
  const env = harness(t);
  const { call } = fileReport(env, { request_id: requestId('c') });
  assert.equal(call('incident.file', packageBody({ request_id: requestId('c'), description: 'A different description.' })).code, 'request_conflict');
  const other = call('incident.file', packageBody({ request_id: requestId('d') }));
  assert.equal(other.code, 'ok');
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incidents').get().n, 2);
  assert.equal(call('incident.file', packageBody({ request_id: 'short' })).code, 'bad_request');
  assert.equal(call('incident.file', packageBody({ request_id: 7 })).code, 'bad_request');
});

test('the retry key lasts a day, then a report may be filed again', (t) => {
  const env = harness(t);
  const { call, answer } = fileReport(env, { request_id: requestId('e') });
  env.advance(INCIDENT.requestKeyMs + 1000);
  env.hub.maintain(env.clock.now);
  const later = call('incident.file', packageBody({ request_id: requestId('e') }));
  assert.equal(later.code, 'ok');
  assert.notEqual(later.ticket, answer.ticket);
});

test('a report without a request id still files, as an older launcher sends it', (t) => {
  const env = harness(t);
  const call = env.connect();
  assert.equal(call('hello', hello(tokenFor('a'))).code, 'ok');
  const one = call('incident.file', packageBody());
  const two = call('incident.file', packageBody());
  assert.equal(one.code, 'ok');
  assert.equal(two.code, 'ok');
  assert.notEqual(one.ticket, two.ticket);
  assert.notEqual(one.receipt, two.receipt);
});

test('foreign identity, unsafe fields and hourly overuse are refused', (t) => {
  const { connect, advance } = harness(t);
  const call = connect();
  const identity = hello(tokenFor('b'));
  assert.equal(call('hello', { ...identity, game: 'foreign-title' }).code, 'bad_game');
  assert.equal(call('hello', { ...identity, guest: 'other' }).code, 'bad_guest');
  assert.equal(call('hello', identity).code, 'ok');
  assert.equal(call('incident.file', packageBody({ log_file: '../settings.log' })).code, 'bad_request');
  assert.equal(call('incident.file', packageBody({ guest: 'Dragon (Xbox 360)' })).code, 'bad_request');
  assert.equal(call('incident.file', packageBody()).code, 'ok');
  assert.equal(call('incident.file', packageBody()).code, 'ok');
  assert.equal(call('incident.file', packageBody()).code, 'incident_hourly_limit');
  advance(3600001);
  assert.equal(call('incident.file', packageBody()).code, 'ok');
});

test('a report cannot be filed before hello', (t) => {
  const { connect } = harness(t);
  assert.equal(connect()('incident.file', packageBody()).code, 'no_session');
});

test('wrong receipts are limited per address and honest ones are not affected', (t) => {
  const env = harness(t);
  const { claim } = fileReport(env);
  const guesser = env.connect('198.51.100.5');
  const guesses = (n) => Array.from({ length: n }, (_, i) => ({ ticket: claim.ticket, receipt: i.toString(16).padStart(64, '0') }));
  assert.equal(guesser('incident.status', { reports: guesses(30) }).code, 'ok');
  assert.equal(guesser('incident.status', { reports: guesses(30) }).code, 'ok');
  assert.equal(guesser('incident.status', { reports: guesses(1) }).code, 'limit');
  assert.equal(guesser('incident.read', claim).code, 'limit');
  const honest = env.connect('203.0.113.5');
  assert.equal(honest('incident.read', claim).code, 'ok');
  env.advance(600000);
  assert.equal(guesser('incident.read', claim).code, 'ok');
});

test('lookups have per-address limits that refill with time', (t) => {
  const env = harness(t);
  const { claim } = fileReport(env);
  const call = env.connect('198.51.100.9');
  let refused = 0;
  for (let i = 0; i < OPERATION_LIMITS.read.burst + 3; i++) if (call('incident.read', claim).code === 'limit') refused += 1;
  assert.ok(refused >= 1);
  env.advance(120000);
  assert.equal(call('incident.read', claim).code, 'ok');
});

test('every operation refuses malformed frames', (t) => {
  const { connect } = harness(t);
  const call = connect();
  assert.equal(call.raw('not json').code, 'bad_request');
  assert.equal(call.raw('{"op":1,"seq":1}').code, 'bad_request');
  assert.equal(call.raw(JSON.stringify({ op: 'nope', seq: 2 })).code, 'bad_request');
  assert.equal(call.raw(`{"op":"incident.status","seq":3,"pad":"${'x'.repeat(5000)}"}`).code, 'too_large');
  assert.equal(call('incident.status', { reports: 'x' }).code, 'bad_request');
  assert.equal(call('incident.status', { reports: Array(31).fill({}) }).code, 'bad_request');
});

test('unknown fields of a report are refused, never dropped', (t) => {
  const env = harness(t);
  const call = env.connect();
  assert.equal(call('hello', hello(tokenFor('a'))).code, 'ok');
  assert.equal(call('incident.file', packageBody({ account: 'x' })).code, 'bad_request');
  assert.equal(call('incident.file', packageBody({ guest: GUEST.replace('0.0.0.1', '9') })).code, 'bad_request');
});
