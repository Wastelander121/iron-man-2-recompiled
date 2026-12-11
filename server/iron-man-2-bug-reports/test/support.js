import assert from 'node:assert/strict';
import { DatabaseSync } from 'node:sqlite';
import { handleAdmin, adminGuard } from '../src/admin.js';
import { playerIdFor } from '../src/protocol.js';
import { ReportHub } from '../src/report_hub.js';
import { sha256, toHex } from '../src/sha256.js';

export const START = 1780000000000;
export const GUEST = 'Iron Man 2 (Xbox 360) 0.0.0.1 (53450836)';
export const ADMIN_TOKEN = 'test-token-for-report-admin';

// A hub over an in-memory database with a clock the test moves. `database` lets a test reopen the same store.
export function harness(t, { database } = {}) {
  const db = database ?? new DatabaseSync(':memory:');
  if (!database) t.after(() => db.close());
  const sql = {
    all: (query, ...args) => db.prepare(query).all(...args),
    get: (query, ...args) => db.prepare(query).get(...args),
    run: (query, ...args) => db.prepare(query).run(...args),
  };
  const clock = { now: START };
  const sockets = [];
  const hub = new ReportHub({
    sql,
    transaction(fn) {
      db.exec('BEGIN');
      try {
        const value = fn();
        db.exec('COMMIT');
        return value;
      } catch (error) {
        db.exec('ROLLBACK');
        throw error;
      }
    },
    sockets: () => sockets,
    now: () => clock.now,
    log: (message) => assert.fail(message),
  });

  function connect(ip = '192.0.2.1') {
    let attachment = hub.admit(ip);
    assert.ok(attachment);
    const answers = [];
    let seq = 0;
    const socket = {
      attachment: () => attachment,
      setAttachment: (value) => { attachment = value; },
      send: (text) => { answers.push(JSON.parse(text)); },
    };
    sockets.push(socket);
    const call = (op, payload) => {
      hub.message(socket, JSON.stringify({ op, seq: ++seq, ...payload }));
      const answer = answers.pop();
      assert.equal(answer.re, seq);
      return answer;
    };
    call.raw = (text) => {
      hub.message(socket, text);
      return answers.pop();
    };
    call.chunk = (bytes) => {
      hub.binary(socket, bytes);
      return answers.pop();
    };
    call.attachment = () => attachment;
    return call;
  }

  const adminApi = (path, init = {}, guard = adminGuard()) => handleAdmin(new Request(`https://local.invalid${path}`, init),
    { IM2_DASHBOARD_TOKEN: ADMIN_TOKEN }, {
      now: () => clock.now,
      incidents: (page) => hub.desk.list(page),
      incident: (id) => hub.incident(id),
      setIncidentStatus: (id, change) => hub.desk.setStatus(id, change, clock.now),
      deleteIncident: (id) => hub.desk.remove(id),
      incidentDump: (id) => {
        const dump = hub.desk.dump(id);
        const bytes = hub.desk.dumpContent(id);
        return bytes ? { file: dump.file, bytes } : null;
      },
    }, () => {}, guard);

  return { db, hub, connect, clock, advance: (ms) => { clock.now += ms; }, adminApi, sql };
}

export const tokenFor = (letter) => letter.repeat(64);

export const hello = (token) => ({
  proto: 4, game: 'iron-man-2', build: 1, guest: 'base', token, player: playerIdFor(token), presence: false, relay: false,
});

export function packageBody(overrides = {}) {
  return {
    description: 'The launcher closes on the Play page.',
    launcher_version: '0.0.1',
    guest: GUEST,
    platform: 'Windows',
    operating_system: 'Windows 11',
    runtime: 'ReXGlue SDK 0.10.0',
    log_file: 'iron_man_2_003.log',
    log_clipped: 'no',
    log_text: 'Runtime configuration:\nRuntime OS: Windows 11\n',
    ...overrides,
  };
}

export const hex = (bytes) => toHex(bytes);
export const sha256Of = (bytes) => toHex(sha256(bytes));
export const requestId = (letter = 'a') => letter.repeat(64);

// A minidump the server accepts: the signature, one stream whose directory fits, then filler.
export function syntheticDump(size = 200000, seed = 7) {
  const bytes = new Uint8Array(size);
  let state = seed;
  for (let i = 0; i < size; i++) {
    state = (state * 1103515245 + 12345) & 0x7fffffff;
    bytes[i] = state >> 16;
  }
  bytes.set([0x4d, 0x44, 0x4d, 0x50, 0x93, 0xa7, 0x00, 0x00], 0);
  const view = new DataView(bytes.buffer);
  view.setUint32(8, 1, true);
  view.setUint32(12, 32, true);
  return bytes;
}

export function dumpFields(bytes, file = 'iron_man_2_003.dmp') {
  return { dump_file: file, dump_bytes: bytes.length, dump_sha256: sha256Of(bytes) };
}

// A version 2 chunk frame: "DI", 2, 1, the offset as eight big-endian bytes, the data.
export function chunkFrame(offset, data, version = 2) {
  if (version === 1) {
    const frame = new Uint8Array(4 + data.length);
    frame.set([0x44, 0x49, 1, 1], 0);
    frame.set(data, 4);
    return frame;
  }
  const frame = new Uint8Array(12 + data.length);
  frame.set([0x44, 0x49, 2, 1], 0);
  const view = new DataView(frame.buffer);
  view.setUint32(4, Math.floor(offset / 2 ** 32));
  view.setUint32(8, offset % 2 ** 32);
  frame.set(data, 12);
  return frame;
}

// Files a report as a launcher would and returns { call, answer, claim }.
export function fileReport(env, overrides = {}, { token = tokenFor('a'), ip = '192.0.2.1' } = {}) {
  const call = env.connect(ip);
  assert.equal(call('hello', hello(token)).code, 'ok');
  const answer = call('incident.file', packageBody(overrides));
  assert.equal(answer.code, 'ok', JSON.stringify(answer));
  return { call, answer, claim: { ticket: answer.ticket, receipt: answer.receipt } };
}

// Sends a whole dump the way the launcher does and finishes it.
export function uploadDump(call, claim, bytes, chunk = 65536) {
  const opened = call('incident.dump', claim);
  assert.equal(opened.code, 'ok');
  for (let at = opened.offset; at < bytes.length; at += chunk) {
    const answer = call.chunk(chunkFrame(at, bytes.subarray(at, Math.min(at + chunk, bytes.length))));
    assert.equal(answer.code, 'ok');
  }
  return call('incident.dump_end', claim);
}
