import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import { ADMIN_TOKEN, chunkFrame, dumpFields, hello, packageBody, requestId, syntheticDump, tokenFor } from './support.js';

const SERVER = fileURLToPath(new URL('../local/server.js', import.meta.url));

// The loopback service as the launcher tests start it, with a lifetime that ends it even if this test does not.
async function startService(t) {
  const child = spawn(process.execPath, [SERVER, '--max-seconds', '30'], {
    env: { ...process.env, IM2_TEST_ADMIN_TOKEN: ADMIN_TOKEN }, stdio: ['ignore', 'pipe', 'pipe'],
  });
  t.after(() => { child.kill(); });
  const port = await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('service did not start')), 10000);
    child.stdout.on('data', (data) => {
      const match = /LISTENING 127\.0\.0\.1:(\d+)/.exec(String(data));
      if (match) { clearTimeout(timer); resolve(Number(match[1])); }
    });
    child.on('exit', () => reject(new Error('service exited')));
  });
  return { port, base: `http://127.0.0.1:${port}` };
}

function client(url, t) {
  const socket = new WebSocket(url);
  socket.binaryType = 'arraybuffer';
  t.after(() => { try { socket.close(); } catch { /* closed */ } });
  const waiting = [];
  let seq = 0;
  socket.addEventListener('message', (event) => {
    const next = waiting.shift();
    if (next) next(typeof event.data === 'string' ? JSON.parse(event.data) : null);
  });
  const opened = new Promise((resolve, reject) => {
    socket.addEventListener('open', resolve);
    socket.addEventListener('error', () => reject(new Error('connect failed')));
  });
  const next = () => new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('no answer')), 5000);
    socket.addEventListener('close', () => { clearTimeout(timer); resolve(null); }, { once: true });
    waiting.push((value) => { clearTimeout(timer); resolve(value); });
  });
  return {
    opened,
    socket,
    call: async (op, payload) => {
      const answer = next();
      socket.send(JSON.stringify({ op, seq: ++seq, ...payload }));
      return answer;
    },
    chunk: async (bytes) => {
      const answer = next();
      socket.send(bytes);
      return answer;
    },
  };
}

test('the loopback service speaks the real protocol over WebSocket, binary chunks included', async (t) => {
  const { port, base } = await startService(t);
  const peer = client(`ws://127.0.0.1:${port}/reports`, t);
  await peer.opened;
  const greeting = await peer.call('hello', hello(tokenFor('a')));
  assert.equal(greeting.code, 'ok');
  assert.equal(greeting.capabilities.incident_dump, true);
  const bytes = syntheticDump(150000);
  const filed = await peer.call('incident.file', packageBody({ ...dumpFields(bytes), request_id: requestId('4') }));
  assert.equal(filed.code, 'ok');
  const claim = { ticket: filed.ticket, receipt: filed.receipt };
  const opened = await peer.call('incident.dump', claim);
  assert.equal(opened.state, 'uploading');
  for (let at = 0; at < bytes.length; at += 65536) {
    const ack = await peer.chunk(chunkFrame(at, bytes.subarray(at, Math.min(at + 65536, bytes.length))));
    assert.equal(ack.code, 'ok');
  }
  assert.equal((await peer.call('incident.dump_end', claim)).state, 'stored');
  const dump = await fetch(`${base}/admin/api/incidents/${filed.ticket}/dump`, { headers: { Authorization: `Bearer ${ADMIN_TOKEN}` } });
  assert.equal(dump.status, 200);
  assert.deepEqual(new Uint8Array(await dump.arrayBuffer()), bytes);
  assert.equal((await fetch(`${base}/admin/api/incidents`)).status, 401);
});

test('a lost reply is survived: the retry returns the same report', async (t) => {
  const { port, base } = await startService(t);
  const fault = await fetch(`${base}/__test/fault`, { method: 'POST', body: JSON.stringify({ drop_reply: 'incident.file' }) });
  assert.equal(fault.status, 200);
  const first = client(`ws://127.0.0.1:${port}/reports`, t);
  await first.opened;
  await first.call('hello', hello(tokenFor('a')));
  const body = packageBody({ request_id: requestId('5') });
  assert.equal(await first.call('incident.file', body), null, 'the connection was dropped before the reply');
  const second = client(`ws://127.0.0.1:${port}/reports`, t);
  await second.opened;
  await second.call('hello', hello(tokenFor('a')));
  const again = await second.call('incident.file', body);
  assert.equal(again.code, 'ok');
  assert.equal(again.replayed, true);
  const stats = await (await fetch(`${base}/__test/stats`)).json();
  assert.equal(stats.reports, 1);
  assert.equal(stats.replies_dropped, 1);
});

test('the service answers only on its own paths', async (t) => {
  const { base } = await startService(t);
  const health = await fetch(`${base}/health`);
  assert.equal(health.status, 200);
  assert.deepEqual(await health.json(), { service: 'iron-man-2-bug-reports', protocol: 4, build: 1, status: 'ok' });
  assert.equal((await fetch(`${base}/elsewhere`)).status, 404);
  assert.equal((await fetch(`${base}/__test/missing`)).status, 404);
});

test('legacy mode answers like a service from before report schema 2 and refuses what it did not know', async (t) => {
  const { port, base } = await startService(t);
  assert.equal((await fetch(`${base}/__test/fault?legacy=1`)).status, 200);
  const peer = client(`ws://127.0.0.1:${port}/reports`, t);
  await peer.opened;
  const greeting = await peer.call('hello', hello(tokenFor('a')));
  assert.equal(greeting.code, 'ok');
  assert.deepEqual(greeting.capabilities, { bug_reports: true });
  const { request_id: ignored, title_id: alsoIgnored, ...older } = packageBody({ request_id: requestId('6') });
  assert.equal((await peer.call('incident.file', packageBody({ request_id: requestId('6') }))).code, 'bad_request');
  assert.equal((await peer.call('incident.file', older)).code, 'ok');
  assert.equal((await peer.call('incident.feedback', { ticket: 'IM2-AAAAAA' })).code, 'bad_request');
  const stats = await (await fetch(`${base}/__test/stats`)).json();
  assert.equal(stats.reports, 1);
  assert.equal(stats.legacy_refused, 2);
});
