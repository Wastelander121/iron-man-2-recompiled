import assert from 'node:assert/strict';
import { DatabaseSync } from 'node:sqlite';
import { test } from 'node:test';
import { CRASH_ENDS, SESSION_ENDS, isCrashRow, sessionEndOf } from '../src/incidents.js';
import { fileReport, harness } from './support.js';

const line = (text) => `[2026-12-10 10:00:00.000] [info] ${text}`;
const log = (...lines) => [line('Runtime configuration:'), ...lines.map(line)].join('\n');

test('exits the player chose are never classified as crashes', () => {
  for (const name of ['LauncherQuit', 'InGameQuit', 'WindowClose', 'NormalGuestExit', 'SettingsRelaunch', 'GuestBuildSwitch', 'UpdaterRestart']) {
    const end = sessionEndOf(log('Session exit requested: ' + name, 'Session exit: ' + name));
    assert.equal(end.session_end, 'normal', name);
    assert.ok(!isCrashRow(end), name);
    assert.ok(end.session_end_line.endsWith(`Session exit: ${name}`));
  }
});

test('failed exits and crash markers are named, and a device loss outranks what it causes', () => {
  const cases = [
    [log('Session exit: TerminalRuntimeFailure'), 'terminal_failure'],
    [log('Session exit: TerminalGpuFailure'), 'terminal_failure'],
    [log('Session exit: UnexpectedTermination'), 'terminal_failure'],
    [log('STARTUP FAILURE (GuestStart): the title did not start', 'Session exit: HandledStartupFailure'), 'startup_failure'],
    [log('CRASH REPORT', '------', 'Windows unhandled exception'), 'native_exception'],
    [log('=== BEGIN HANG REPORT ===', 'Session exit: Unknown'), 'hang'],
    [log('GPU DEVICE LOST: first detected in present', 'CRASH REPORT', '------', 'Windows unhandled exception',
      'Session exit: TerminalGpuFailure'), 'device_lost'],
    [log('no end line here'), 'none'],
  ];
  for (const [text, expected] of cases) assert.equal(sessionEndOf(text).session_end, expected, text);
  assert.deepEqual(sessionEndOf('').session_end, 'none');
  assert.deepEqual(sessionEndOf(undefined), { session_end: 'none', session_end_line: '' });
  for (const end of CRASH_ENDS) assert.ok(SESSION_ENDS.includes(end), end);
  assert.ok(!CRASH_ENDS.includes('normal') && !CRASH_ENDS.includes('hang') && !CRASH_ENDS.includes('none'));
});

test('a crash report names its event and an out-of-memory event is told apart', () => {
  const crash = sessionEndOf(log('CRASH REPORT', '------', 'Windows unhandled exception', 'Code: STATUS_NO_MEMORY'));
  assert.equal(crash.session_end, 'out_of_memory');
  const plain = sessionEndOf(log('CRASH REPORT', '------', 'Windows unhandled exception', 'Code: ACCESS_VIOLATION'));
  assert.equal(plain.session_end, 'native_exception');
  assert.match(plain.session_end_line, /Windows unhandled exception|ACCESS_VIOLATION/);
  assert.ok(plain.session_end_line.length <= 300);
});

test('the stored end is listed, counted and shown to the administrator, never to the player', (t) => {
  const env = harness(t);
  const normal = fileReport(env, { log_text: log('Session exit: NormalGuestExit') }, { ip: '192.0.2.1' });
  const crashed = fileReport(env, { log_text: log('CRASH REPORT', '------', 'Windows unhandled exception') }, { token: 'b'.repeat(64), ip: '192.0.2.2' });
  const listed = env.hub.desk.list();
  const byTicket = Object.fromEntries(listed.incidents.map((row) => [row.ticket, row.session_end]));
  assert.equal(byTicket[normal.answer.ticket], 'normal');
  assert.equal(byTicket[crashed.answer.ticket], 'native_exception');
  assert.equal(listed.by_session_end.normal, 1);
  assert.equal(listed.by_session_end.native_exception, 1);
  assert.equal(listed.by_session_end.none, 0);

  const detail = env.hub.incident(crashed.answer.ticket);
  assert.equal(detail.session_end, 'native_exception');
  assert.match(detail.session_end_line, /Windows unhandled exception/);

  const owned = env.hub.desk.report(crashed.claim);
  assert.ok(owned);
  assert.ok(!('session_end' in owned), 'the player is shown only what was sent');
  assert.ok(!('session_end_line' in owned));
});

test('a store from before the session end existed gets it filled in once, without touching anything else', (t) => {
  const database = new DatabaseSync(':memory:');
  t.after(() => database.close());
  const first = harness(t, { database });
  const { answer } = fileReport(first, { log_text: log('Session exit: InGameQuit') });
  database.exec("UPDATE incidents SET session_end = '' WHERE ticket = '" + answer.ticket + "'");
  const reopened = harness(t, { database });
  assert.equal(reopened.hub.desk.get(answer.ticket).session_end, 'normal');
  assert.equal(reopened.hub.desk.get(answer.ticket).description, first.hub.desk.get(answer.ticket).description);
});

test('the administrator API returns the end of every report', async (t) => {
  const env = harness(t);
  fileReport(env, { log_text: log('Session exit: NormalGuestExit'), description: 'Menu freezes after the cinematic ends.' });
  fileReport(env, { log_text: log('GPU DEVICE LOST: first detected in present'), description: 'Black screen in gameplay.' }, { token: 'b'.repeat(64), ip: '192.0.2.2' });
  const response = await env.adminApi('/admin/api/incidents', { headers: { Authorization: 'Bearer test-token-for-report-admin' } });
  assert.equal(response.status, 200);
  const body = await response.json();
  assert.deepEqual(body.incidents.map((row) => row.session_end).sort(), ['device_lost', 'normal']);
  assert.equal(body.by_session_end.device_lost, 1);
});
