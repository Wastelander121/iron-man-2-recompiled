import assert from 'node:assert/strict';
import { test } from 'node:test';
import { readFeedback, readStatusChange } from '../src/incidents.js';
import { fileReport, harness } from './support.js';

const request = (env, ticket, at, extra = {}) => env.hub.desk.setStatus(ticket,
  readStatusChange({ status: 'awaiting_player_test', player_message: 'Please try 0.2.0.', ...extra }).change, at);
const entry = (call, claim) => call('incident.status', { reports: [claim] }).reports[0];
const answerOf = (call, claim, revision, result, extra = {}) => call('incident.feedback', {
  ...claim, revision, result, launcher_version: '0.2.0', game_build: 'Iron Man 2 0.0.0.1', ...extra,
});

test('a test request is pending until the player answers it', (t) => {
  const env = harness(t);
  const { call, claim, answer } = fileReport(env);
  const open = request(env, answer.ticket, env.clock.now + 1000);
  const state = entry(call, claim);
  assert.equal(state.status, 'awaiting_player_test');
  assert.equal(state.test_feedback, 'pending');
  assert.equal(state.status_updated_at, open.status_updated_at);
});

test('yes stores the answer with its context and never touches the status or the fixed version', (t) => {
  const env = harness(t);
  const { call, claim, answer } = fileReport(env);
  const open = request(env, answer.ticket, env.clock.now + 1000);
  env.advance(4000);
  const reply = answerOf(call, claim, open.status_updated_at, 'fixed');
  assert.equal(reply.code, 'ok');
  assert.equal(reply.state.test_feedback, 'fixed');
  const state = entry(call, claim);
  assert.equal(state.status, 'awaiting_player_test');
  assert.equal(state.fixed_version, undefined);
  assert.equal(state.test_feedback, 'fixed');
  const row = env.db.prepare('SELECT * FROM incident_tracking').get();
  assert.equal(row.feedback, 'fixed');
  assert.equal(row.feedback_revision, open.status_updated_at);
  assert.equal(row.feedback_ms, env.clock.now);
  assert.equal(row.feedback_launcher_version, '0.2.0');
  assert.equal(row.feedback_game_build, 'Iron Man 2 0.0.0.1');
  const listed = env.hub.desk.list().incidents[0];
  assert.equal(listed.status, 'awaiting_player_test');
  assert.equal(listed.player_feedback, 'fixed');
});

test('no is stored the same way and does not send anything automatically', (t) => {
  const env = harness(t);
  const { call, claim, answer } = fileReport(env);
  const open = request(env, answer.ticket, env.clock.now + 1000);
  assert.equal(answerOf(call, claim, open.status_updated_at, 'not_fixed').state.test_feedback, 'not_fixed');
  assert.equal(entry(call, claim).status, 'awaiting_player_test');
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incidents').get().n, 1);
});

test('the first answer is final: the same answer again is a retry, another one is refused', (t) => {
  const env = harness(t);
  const { call, claim, answer } = fileReport(env);
  const open = request(env, answer.ticket, env.clock.now + 1000);
  const first = answerOf(call, claim, open.status_updated_at, 'fixed');
  env.advance(9000);
  const retry = answerOf(call, claim, open.status_updated_at, 'fixed');
  assert.equal(retry.code, 'ok');
  assert.deepEqual(retry.state, first.state);
  assert.equal(env.db.prepare('SELECT feedback_ms FROM incident_tracking').get().feedback_ms, first.state.test_feedback_at);
  assert.equal(answerOf(call, claim, open.status_updated_at, 'not_fixed').code, 'already_answered');
  assert.equal(entry(call, claim).test_feedback, 'fixed');
});

test('an answer for an old request is stale, and a new request reads as pending again', (t) => {
  const env = harness(t);
  const { call, claim, answer } = fileReport(env);
  const first = request(env, answer.ticket, env.clock.now + 1000);
  assert.equal(answerOf(call, claim, first.status_updated_at, 'not_fixed').code, 'ok');
  const second = request(env, answer.ticket, env.clock.now + 5000, { retest: true });
  assert.notEqual(second.status_updated_at, first.status_updated_at);
  assert.equal(entry(call, claim).test_feedback, 'pending');
  assert.equal(answerOf(call, claim, first.status_updated_at, 'fixed').code, 'stale_request');
  assert.equal(answerOf(call, claim, second.status_updated_at, 'fixed').code, 'ok');
  assert.equal(entry(call, claim).test_feedback, 'fixed');
});

test('a retest saved in the same millisecond still gets its own revision', (t) => {
  const env = harness(t);
  const { answer } = fileReport(env);
  const at = env.clock.now + 1000;
  const first = request(env, answer.ticket, at);
  const second = request(env, answer.ticket, at, { retest: true });
  assert.ok(second.status_updated_at > first.status_updated_at);
});

test('saving the request again without retest does not reopen it', (t) => {
  const env = harness(t);
  const { call, claim, answer } = fileReport(env);
  const open = request(env, answer.ticket, env.clock.now + 1000);
  answerOf(call, claim, open.status_updated_at, 'fixed');
  const same = request(env, answer.ticket, env.clock.now + 9000);
  assert.equal(same.status_updated_at, open.status_updated_at);
  assert.equal(entry(call, claim).test_feedback, 'fixed');
});

test('an answer needs an open request and the right revision', (t) => {
  const env = harness(t);
  const { call, claim, answer } = fileReport(env);
  assert.equal(answerOf(call, claim, 1, 'fixed').code, 'stale_request');
  const open = request(env, answer.ticket, env.clock.now + 1000);
  assert.equal(answerOf(call, claim, open.status_updated_at + 1, 'fixed').code, 'stale_request');
  env.hub.desk.setStatus(answer.ticket, readStatusChange({ status: 'closed' }).change, env.clock.now + 2000);
  assert.equal(answerOf(call, claim, open.status_updated_at, 'fixed').code, 'stale_request');
});

test('a wrong receipt cannot answer, and looks like an unknown report', (t) => {
  const env = harness(t);
  const { call, claim, answer } = fileReport(env);
  const open = request(env, answer.ticket, env.clock.now + 1000);
  const other = env.connect('192.0.2.88');
  assert.equal(answerOf(other, { ...claim, receipt: 'e'.repeat(64) }, open.status_updated_at, 'fixed').code, 'not_found');
  assert.equal(answerOf(other, { ticket: 'IM2-AAAAAA', receipt: claim.receipt }, open.status_updated_at, 'fixed').code, 'not_found');
  assert.equal(entry(call, claim).test_feedback, 'pending');
});

test('malformed answers are refused before anything is read', () => {
  const claim = { ticket: 'IM2-AAAAAA', receipt: 'a'.repeat(64) };
  const good = { ...claim, revision: 5, result: 'fixed' };
  assert.ok(readFeedback(good).feedback);
  for (const bad of [{ revision: 0 }, { revision: 1.5 }, { revision: '5' }, { result: 'maybe' }, { result: undefined }, { receipt: 'x' },
    { launcher_version: '!!' }, { game_build: 'x'.repeat(65) }, { extra: 1 }]) {
    assert.ok(readFeedback({ ...good, ...bad }).detail, JSON.stringify(bad));
  }
});

test('an old launcher that does not know awaiting_player_test still reads a status', (t) => {
  const env = harness(t);
  const { call, claim, answer } = fileReport(env);
  request(env, answer.ticket, env.clock.now + 1000);
  const state = entry(call, claim);
  assert.equal(typeof state.status, 'string');
  assert.equal(typeof state.status_updated_at, 'number');
});

test('admin and player feedback stay independent, and filters read the real state', (t) => {
  const env = harness(t);
  const a = fileReport(env, {}, { token: 'a'.repeat(64) });
  const b = fileReport(env, {}, { token: 'b'.repeat(64), ip: '192.0.2.2' });
  const c = fileReport(env, {}, { token: 'c'.repeat(64), ip: '192.0.2.3' });
  const ra = request(env, a.answer.ticket, env.clock.now + 1000);
  const rb = request(env, b.answer.ticket, env.clock.now + 1000);
  answerOf(a.call, a.claim, ra.status_updated_at, 'fixed');
  answerOf(b.call, b.claim, rb.status_updated_at, 'not_fixed');
  const list = env.hub.desk.list();
  const byTicket = Object.fromEntries(list.incidents.map((r) => [r.ticket, r]));
  assert.equal(byTicket[a.answer.ticket].player_feedback, 'fixed');
  assert.equal(byTicket[b.answer.ticket].player_feedback, 'not_fixed');
  assert.equal(byTicket[c.answer.ticket].player_feedback, '');
  assert.equal(list.counts.awaiting_player_test, 2);
  assert.equal(list.counts.new, 1);
  assert.equal(list.awaiting_response, 0);
  request(env, a.answer.ticket, env.clock.now + 9000, { retest: true });
  assert.equal(env.hub.desk.list().awaiting_response, 1);
});
