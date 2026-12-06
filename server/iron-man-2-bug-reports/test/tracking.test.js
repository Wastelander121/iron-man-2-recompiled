import assert from 'node:assert/strict';
import { test } from 'node:test';
import { INCIDENT_STATUSES, readStatusChange } from '../src/incidents.js';
import { fileReport, harness } from './support.js';

const statusOf = (call, claim) => call('incident.status', { reports: [claim] }).reports[0];

test('a new report is New with no message and no fixed version', (t) => {
  const env = harness(t);
  const { claim, call } = fileReport(env);
  const entry = statusOf(call, claim);
  assert.equal(entry.status, 'new');
  assert.equal(entry.fixed_version, undefined);
  assert.equal(entry.player_message, undefined);
  assert.equal(entry.test_feedback, undefined);
});

test('every wire status is accepted, and Fixed alone keeps a fixed version', () => {
  assert.deepEqual(INCIDENT_STATUSES, ['new', 'investigating', 'awaiting_player_test', 'fixed', 'cannot_reproduce', 'duplicate', 'not_a_bug', 'closed']);
  for (const status of INCIDENT_STATUSES) {
    const { change } = readStatusChange({ status, fixed_version: '0.1.2' });
    assert.equal(change.status, status);
    assert.equal(change.fixed_version, status === 'fixed' ? '0.1.2' : '');
  }
  assert.ok(readStatusChange({ status: 'fixed', fixed_version: 'not a version!' }).detail);
  assert.ok(readStatusChange({ status: 'bogus' }).detail);
  assert.ok(readStatusChange({ status: 'new', surprise: 1 }).detail);
  assert.ok(readStatusChange({ status: 'new', retest: true }).detail);
  assert.ok(readStatusChange({ status: 'awaiting_player_test', retest: 'yes' }).detail);
  assert.ok(readStatusChange({ status: 'new', player_message: 'x'.repeat(501) }).detail);
  assert.ok(readStatusChange({ status: 'new', player_message: 'bad\u0007' }).detail);
});

test('a stale fixed version never shows after the status moves away from Fixed', (t) => {
  const env = harness(t);
  const { claim, call, answer } = fileReport(env);
  env.hub.desk.setStatus(answer.ticket, readStatusChange({ status: 'fixed', fixed_version: '0.2.0' }).change, env.clock.now);
  assert.equal(statusOf(call, claim).fixed_version, '0.2.0');
  env.hub.desk.setStatus(answer.ticket, readStatusChange({ status: 'investigating', fixed_version: '0.2.0' }).change, env.clock.now + 5);
  const entry = statusOf(call, claim);
  assert.equal(entry.status, 'investigating');
  assert.equal(entry.fixed_version, undefined);
});

test('a status change is not a new message, and the message keeps its own date', (t) => {
  const env = harness(t);
  const { claim, call, answer } = fileReport(env);
  const send = (status, message, at) => env.hub.desk.setStatus(answer.ticket, readStatusChange({ status, player_message: message }).change, at);
  const t0 = env.clock.now + 1000;
  send('investigating', 'We are looking.', t0);
  const first = statusOf(call, claim);
  assert.equal(first.player_message, 'We are looking.');
  assert.equal(first.message_updated_at, t0);
  send('cannot_reproduce', 'We are looking.', t0 + 5000);
  const second = statusOf(call, claim);
  assert.equal(second.status, 'cannot_reproduce');
  assert.equal(second.status_updated_at, t0 + 5000);
  assert.equal(second.message_updated_at, t0, 'the message did not change');
  send('cannot_reproduce', 'Please send the log again.', t0 + 9000);
  assert.equal(statusOf(call, claim).message_updated_at, t0 + 9000);
  send('closed', '', t0 + 12000);
  assert.equal(statusOf(call, claim).player_message, undefined);
});

test('saving nothing new keeps the time, so a refresh is never a new event', (t) => {
  const env = harness(t);
  const { claim, call, answer } = fileReport(env);
  const change = readStatusChange({ status: 'investigating', player_message: 'Checking.' }).change;
  env.hub.desk.setStatus(answer.ticket, change, env.clock.now + 10);
  const before = statusOf(call, claim);
  env.hub.desk.setStatus(answer.ticket, change, env.clock.now + 99999);
  assert.deepEqual(statusOf(call, claim), before);
  for (let i = 0; i < 3; i++) assert.deepEqual(statusOf(call, claim), before);
});

test('a report from before tracking has safe defaults', (t) => {
  const env = harness(t);
  const { answer } = fileReport(env);
  env.db.prepare('DELETE FROM incident_tracking').run();
  const status = env.hub.desk.status(answer.ticket);
  assert.equal(status.status, 'new');
  assert.equal(status.player_message, '');
  assert.equal(status.player_feedback, '');
  const saved = env.hub.desk.setStatus(answer.ticket, readStatusChange({ status: 'investigating' }).change, env.clock.now + 1);
  assert.equal(saved.status, 'investigating');
  const claimless = env.connect('192.0.2.50');
  assert.deepEqual(claimless('incident.status', { reports: [{ ticket: answer.ticket, receipt: 'a'.repeat(64) }] }).reports, []);
});

test('the status of an unknown report is nothing, not an error', (t) => {
  const env = harness(t);
  assert.equal(env.hub.desk.setStatus('IM2-ZZZZZZ', { status: 'closed', fixed_version: '', player_message: '' }, 1), null);
});

test('statuses answer a batch and leave out a claim that fails', (t) => {
  const env = harness(t);
  const one = fileReport(env, {}, { token: 'a'.repeat(64) });
  const two = fileReport(env, {}, { token: 'b'.repeat(64), ip: '192.0.2.2' });
  const reports = one.call('incident.status', { reports: [one.claim, { ...two.claim, receipt: 'f'.repeat(64) }, two.claim] }).reports;
  assert.deepEqual(reports.map((r) => r.ticket), [one.claim.ticket, two.claim.ticket]);
});
