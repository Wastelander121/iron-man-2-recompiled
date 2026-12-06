import assert from 'node:assert/strict';
import { test } from 'node:test';
import { INCIDENT, dumpNameMatches, minidumpIsSound } from '../src/incidents.js';
import { chunkFrame, dumpFields, fileReport, harness, hello, packageBody, requestId, sha256Of, syntheticDump, tokenFor, uploadDump } from './support.js';

const dumpReport = (env, bytes = syntheticDump(), extra = {}, who = {}) => fileReport(env, { ...dumpFields(bytes), ...extra }, who);

test('a dump is announced with its report and uploaded in 64 KiB chunks', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(200000);
  const { call, claim, answer } = dumpReport(env, bytes);
  assert.equal(answer.dump_status, 'uploading');
  assert.equal(env.hub.desk.dumpContent(claim.ticket), null);
  const opened = call('incident.dump', claim);
  assert.equal(opened.state, 'uploading');
  assert.equal(opened.offset, 0);
  assert.equal(opened.bytes, 200000);
  assert.equal(opened.chunk_bytes, 65536);
  let at = 0;
  while (at < bytes.length) {
    const piece = bytes.subarray(at, Math.min(at + 65536, bytes.length));
    const ack = call.chunk(chunkFrame(at, piece));
    assert.equal(ack.code, 'ok');
    at += piece.length;
    assert.equal(ack.offset, at);
  }
  assert.equal(call('incident.dump_end', claim).state, 'stored');
  assert.deepEqual(env.hub.desk.dumpContent(claim.ticket), bytes);
  assert.equal(sha256Of(env.hub.desk.dumpContent(claim.ticket)), sha256Of(bytes));
  assert.equal(env.hub.incident(claim.ticket).dump_status, 'stored');
});

test('finishing twice is harmless and a finished dump cannot be written again', (t) => {
  const env = harness(t);
  const bytes = syntheticDump();
  const { call, claim } = dumpReport(env, bytes);
  assert.equal(uploadDump(call, claim, bytes).state, 'stored');
  assert.equal(call('incident.dump_end', claim).state, 'stored');
  const reopened = call('incident.dump', claim);
  assert.equal(reopened.state, 'stored');
  assert.equal(call.chunk(chunkFrame(0, bytes.subarray(0, 100))).code, 'no_upload');
});

test('an upload resumes from the stored offset on a new connection', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(300000);
  const first = dumpReport(env, bytes);
  first.call('incident.dump', first.claim);
  assert.equal(first.call.chunk(chunkFrame(0, bytes.subarray(0, 65536))).code, 'ok');
  assert.equal(first.call.chunk(chunkFrame(65536, bytes.subarray(65536, 131072))).code, 'ok');
  const second = env.connect('192.0.2.77');
  assert.equal(second('hello', hello(tokenFor('a'))).code, 'ok');
  const opened = second('incident.dump', first.claim);
  assert.equal(opened.offset, 131072);
  for (let at = opened.offset; at < bytes.length; at += 65536) {
    assert.equal(second.chunk(chunkFrame(at, bytes.subarray(at, Math.min(at + 65536, bytes.length)))).code, 'ok');
  }
  assert.equal(second('incident.dump_end', first.claim).state, 'stored');
  assert.deepEqual(env.hub.desk.dumpContent(first.claim.ticket), bytes);
});

test('a chunk sent twice is acknowledged without being stored twice', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(150000);
  const { call, claim } = dumpReport(env, bytes);
  call('incident.dump', claim);
  const frame = chunkFrame(0, bytes.subarray(0, 65536));
  assert.equal(call.chunk(frame).offset, 65536);
  const duplicate = call.chunk(frame);
  assert.equal(duplicate.code, 'ok');
  assert.equal(duplicate.duplicate, true);
  assert.equal(duplicate.offset, 65536);
  assert.equal(env.hub.desk.dumpStored(claim.ticket), 65536);
});

test('a chunk at the wrong offset is refused and tells the launcher where to continue', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(150000);
  const { call, claim } = dumpReport(env, bytes);
  call('incident.dump', claim);
  const early = call.chunk(chunkFrame(65536, bytes.subarray(65536, 100000)));
  assert.equal(early.code, 'wrong_offset');
  assert.equal(early.offset, 0);
  assert.equal(call.chunk(chunkFrame(0, bytes.subarray(0, 65536))).code, 'ok');
  const overlap = call.chunk(chunkFrame(1000, bytes.subarray(1000, 66000)));
  assert.equal(overlap.code, 'wrong_offset');
  assert.equal(overlap.offset, 65536);
  assert.equal(env.hub.desk.dumpStored(claim.ticket), 65536);
});

test('version 1 frames append at the stored end', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(90000);
  const { call, claim } = dumpReport(env, bytes);
  call('incident.dump', claim);
  assert.equal(call.chunk(chunkFrame(0, bytes.subarray(0, 65536), 1)).offset, 65536);
  assert.equal(call.chunk(chunkFrame(0, bytes.subarray(65536), 1)).offset, 90000);
  assert.equal(call('incident.dump_end', claim).state, 'stored');
  assert.deepEqual(env.hub.desk.dumpContent(claim.ticket), bytes);
});

test('more bytes than announced are refused', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(40000);
  const { call, claim } = dumpReport(env, bytes);
  call('incident.dump', claim);
  const over = call.chunk(chunkFrame(0, new Uint8Array(50000)));
  assert.equal(over.code, 'too_large');
  assert.equal(env.hub.desk.dumpStored(claim.ticket), 0);
  assert.equal(call.chunk(chunkFrame(0, new Uint8Array(INCIDENT.dumpChunkBytes + 1))).code, 'too_large');
  assert.equal(call.chunk(new Uint8Array(INCIDENT.dumpChunkBytes + 1000)).code, 'too_large');
});

test('an incomplete dump is never downloadable and the report stays readable', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(150000);
  const { call, claim } = dumpReport(env, bytes);
  call('incident.dump', claim);
  call.chunk(chunkFrame(0, bytes.subarray(0, 65536)));
  const early = call('incident.dump_end', claim);
  assert.equal(early.code, 'dump_incomplete');
  assert.equal(early.offset, 65536);
  assert.equal(env.hub.desk.dumpContent(claim.ticket), null);
  assert.equal(env.hub.incident(claim.ticket).dump_status, 'uploading');
  const read = call('incident.read', claim);
  assert.equal(read.code, 'ok');
  assert.equal(read.report.log_text.length > 0, true);
  assert.equal(read.report.dump_status, 'uploading');
});

test('a dump whose bytes differ from the announced hash is dropped so it can be sent again', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(70000);
  const { call, claim } = dumpReport(env, bytes);
  const damaged = bytes.slice();
  damaged[5000] ^= 0xff;
  call('incident.dump', claim);
  call.chunk(chunkFrame(0, damaged.subarray(0, 65536)));
  call.chunk(chunkFrame(65536, damaged.subarray(65536)));
  const refused = call('incident.dump_end', claim);
  assert.equal(refused.code, 'dump_corrupt');
  assert.equal(env.hub.desk.dumpContent(claim.ticket), null);
  assert.equal(call('incident.dump', claim).offset, 0);
  assert.equal(call('incident.dump_end', claim).code, 'dump_incomplete');
  assert.equal(uploadDump(call, claim, bytes).state, 'stored');
});

test('bytes that are not a minidump are never stored as one', (t) => {
  const env = harness(t);
  const text = new TextEncoder().encode('This is a text file, not a minidump at all.'.repeat(3));
  const { call, claim } = dumpReport(env, text);
  call('incident.dump', claim);
  call.chunk(chunkFrame(0, text));
  assert.equal(call('incident.dump_end', claim).code, 'not_minidump');
  assert.equal(env.hub.desk.dumpContent(claim.ticket), null);
  const header = syntheticDump(300);
  new DataView(header.buffer).setUint32(8, 0, true);
  assert.equal(minidumpIsSound(header, header.length), false);
  new DataView(header.buffer).setUint32(8, 1, true);
  new DataView(header.buffer).setUint32(12, 100000, true);
  assert.equal(minidumpIsSound(header, header.length), false);
  assert.equal(minidumpIsSound(syntheticDump(300), 300), true);
});

test('a dump is accepted only for the session of the selected log', () => {
  assert.equal(dumpNameMatches('iron_man_2_003.log', 'iron_man_2_003.dmp'), true);
  assert.equal(dumpNameMatches('iron_man_2_003.log', 'iron_man_2_003_2.dmp'), true);
  assert.equal(dumpNameMatches('iron_man_2_003.log', 'iron_man_2_003_17.dmp'), false);
  assert.equal(dumpNameMatches('iron_man_2_003.log', 'iron_man_2_004.dmp'), false);
  assert.equal(dumpNameMatches('iron_man_2_003.log', 'iron_man_2_0031.dmp'), false);
  assert.equal(dumpNameMatches('iron_man_2_003.log', '../iron_man_2_003.dmp'), false);
  assert.equal(dumpNameMatches('iron_man_2_003.log', 'iron_man_2_003.exe'), false);
  assert.equal(dumpNameMatches('iron_man_2_003.log', undefined), false);
});

test('a report announces a dump with a coherent name, size and hash or none at all', (t) => {
  const env = harness(t);
  const bytes = syntheticDump();
  const call = env.connect();
  assert.equal(call('hello', hello(tokenFor('a'))).code, 'ok');
  const fields = dumpFields(bytes);
  const refusals = [
    [{ dump_file: fields.dump_file }, 'bad_request'],
    [{ ...fields, dump_file: 'iron_man_2_009.dmp' }, 'bad_request'],
    [{ ...fields, dump_file: 'iron_man_2_003.exe' }, 'bad_request'],
    [{ ...fields, dump_bytes: 8 }, 'bad_request'],
    [{ ...fields, dump_bytes: INCIDENT.dumpBytes + 1 }, 'too_large'],
    [{ ...fields, dump_bytes: 1.5 }, 'bad_request'],
    [{ ...fields, dump_sha256: 'ABC' }, 'bad_request'],
    [{ ...fields, dump_sha256: 'A'.repeat(64) }, 'bad_request'],
  ];
  for (const [extra, code] of refusals) assert.equal(call('incident.file', packageBody(extra)).code, code, JSON.stringify(extra));
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incidents').get().n, 0);
  assert.equal(call('incident.file', packageBody(fields)).code, 'ok');
});

test('a report without a dump has no upload to open', (t) => {
  const env = harness(t);
  const { call, claim } = fileReport(env);
  assert.equal(call('incident.dump', claim).code, 'not_found');
  assert.equal(call('incident.dump_end', claim).code, 'not_found');
  assert.equal(call.chunk(chunkFrame(0, new Uint8Array(40))).code, 'no_upload');
});

test('only the owner of the receipt can upload, and a chunk needs a session and an open upload', (t) => {
  const env = harness(t);
  const bytes = syntheticDump();
  const { claim } = dumpReport(env, bytes);
  const stranger = env.connect('192.0.2.60');
  assert.equal(stranger.chunk(chunkFrame(0, bytes.subarray(0, 100))).code, 'no_session');
  assert.equal(stranger('hello', hello(tokenFor('d'))).code, 'ok');
  assert.equal(stranger('incident.dump', { ...claim, receipt: '9'.repeat(64) }).code, 'not_found');
  assert.equal(stranger('incident.dump_end', { ...claim, receipt: '9'.repeat(64) }).code, 'not_found');
  assert.equal(stranger.chunk(chunkFrame(0, bytes.subarray(0, 100))).code, 'no_upload');
  assert.equal(stranger.chunk(new Uint8Array([1, 2, 3])).code, 'no_upload');
  assert.equal(env.hub.desk.dumpStored(claim.ticket), 0);
});

test('malformed chunk frames are refused', (t) => {
  const env = harness(t);
  const bytes = syntheticDump();
  const { call, claim } = dumpReport(env, bytes);
  call('incident.dump', claim);
  for (const frame of [new Uint8Array([0x44, 0x49]), new Uint8Array([0x44, 0x49, 9, 1, 1, 2, 3]), new Uint8Array([0x45, 0x49, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1]),
    chunkFrame(0, new Uint8Array(0)), new Uint8Array([0x44, 0x49, 2, 7, 0, 0, 0, 0, 0, 0, 0, 0, 1])]) {
    assert.equal(call.chunk(frame).code, 'bad_request');
  }
  const huge = chunkFrame(0, bytes.subarray(0, 1000));
  new DataView(huge.buffer).setUint32(4, 0xffffffff);
  assert.equal(call.chunk(huge).code, 'bad_request');
  assert.equal(env.hub.desk.dumpStored(claim.ticket), 0);
});

test('deleting the report during an upload stops it and leaves nothing behind', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(150000);
  const { call, claim } = dumpReport(env, bytes);
  call('incident.dump', claim);
  call.chunk(chunkFrame(0, bytes.subarray(0, 65536)));
  assert.equal(env.hub.desk.remove(claim.ticket), true);
  const late = call.chunk(chunkFrame(65536, bytes.subarray(65536, 131072)));
  assert.equal(late.code, 'not_found');
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_dump_chunks').get().n, 0);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_dumps').get().n, 0);
  assert.equal(call('incident.dump', claim).code, 'not_found');
});

test('the dump of a retried report is the same report, and its upload carries on', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(100000);
  const call = env.connect();
  assert.equal(call('hello', hello(tokenFor('a'))).code, 'ok');
  const body = packageBody({ ...dumpFields(bytes), request_id: requestId('9') });
  const first = call('incident.file', body);
  const claim = { ticket: first.ticket, receipt: first.receipt };
  call('incident.dump', claim);
  call.chunk(chunkFrame(0, bytes.subarray(0, 65536)));
  const again = call('incident.file', body);
  assert.equal(again.ticket, first.ticket);
  assert.equal(again.dump_status, 'uploading');
  assert.equal(call('incident.dump', claim).offset, 65536);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incidents').get().n, 1);
  call.chunk(chunkFrame(65536, bytes.subarray(65536)));
  assert.equal(call('incident.dump_end', claim).state, 'stored');
  assert.equal(call('incident.file', body).dump_status, 'stored');
});

test('an upload nobody finishes goes after a day with its chunks, and the report stays', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(150000);
  const { call, claim } = dumpReport(env, bytes);
  call('incident.dump', claim);
  call.chunk(chunkFrame(0, bytes.subarray(0, 65536)));
  const due = env.hub.desk.nextSweepAt();
  assert.ok(due > env.clock.now);
  env.advance(INCIDENT.dumpPendingMs - 1000);
  env.hub.maintain(env.clock.now);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_dump_chunks').get().n, 1);
  env.clock.now = due;
  assert.equal(env.hub.maintain(env.clock.now), null);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_dump_chunks').get().n, 0);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_dumps').get().n, 0);
  assert.ok(env.hub.desk.get(claim.ticket));
  assert.equal(call('incident.read', claim).code, 'ok');
});

test('chunks without an upload are removed', (t) => {
  const env = harness(t);
  env.db.prepare('INSERT INTO incident_dump_chunks (ticket, pos, data) VALUES (?, 0, ?)').run('IM2-ORPHAN', new Uint8Array(10));
  env.hub.maintain(env.clock.now);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_dump_chunks').get().n, 0);
});

test('only the newest finished dumps are kept', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(64);
  for (let i = 0; i < INCIDENT.dumpsKept + 3; i++) {
    env.db.prepare('INSERT INTO incidents (ticket, ms, launcher_version, guest, platform, operating_system, runtime, description, log_file, log_clipped, log_text) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)')
      .run(`IM2-T${String(i).padStart(5, '0')}`, env.clock.now + i, '0.0.1', 'g', 'Windows', 'w', 'r', 'd', 'iron_man_2_003.log', 'no', 'l');
    env.db.prepare('INSERT INTO incident_dumps (ticket, file, bytes, complete, ms, sha256) VALUES (?, ?, ?, 1, ?, ?)')
      .run(`IM2-T${String(i).padStart(5, '0')}`, 'iron_man_2_003.dmp', bytes.length, env.clock.now + i, '');
  }
  env.hub.maintain(env.clock.now + 1000);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incident_dumps').get().n, INCIDENT.dumpsKept);
  assert.equal(env.db.prepare('SELECT COUNT(*) AS n FROM incidents').get().n, INCIDENT.dumpsKept + 3);
});

test('chunk traffic has its own budget and is refused when flooded', (t) => {
  const env = harness(t);
  const bytes = syntheticDump(150000);
  const { call, claim } = dumpReport(env, bytes);
  call('incident.dump', claim);
  let limited = false;
  for (let i = 0; i < 400 && !limited; i++) limited = call.chunk(chunkFrame(0, bytes.subarray(0, 10))).code === 'limit';
  assert.ok(limited);
  env.advance(10000);
  assert.notEqual(call.chunk(chunkFrame(0, bytes.subarray(0, 10))).code, 'limit');
});

test('starting uploads is limited per address', (t) => {
  const env = harness(t);
  const bytes = syntheticDump();
  const { call, claim } = dumpReport(env, bytes);
  let limited = false;
  for (let i = 0; i < 40 && !limited; i++) {
    env.advance(30000);
    limited = call('incident.dump', claim).code === 'limit';
  }
  assert.equal(limited, false, 'a launcher that resumes every few seconds is not throttled');
  let burst = 0;
  for (let i = 0; i < 40; i++) if (call('incident.dump', claim).code === 'limit') burst += 1;
  assert.ok(burst > 0);
});
