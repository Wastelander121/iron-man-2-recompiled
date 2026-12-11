// The loopback test service: the real ReportHub over an in-memory SQLite store, bound to 127.0.0.1 on a free port, with a
// finite lifetime. It prints `LISTENING 127.0.0.1:<port>` once ready. Test-only faults are armed over HTTP on the same port.
// Usage: node local/server.js [--port N] [--max-seconds N]
import { createServer } from 'node:http';
import { DatabaseSync } from 'node:sqlite';
import { adminGuard, handleAdmin, isAdminPath } from '../src/admin.js';
import { readStatusChange } from '../src/incidents.js';
import { PROTOCOL, SERVICE, WORKER_BUILD } from '../src/protocol.js';
import { ReportHub } from '../src/report_hub.js';
import { WebSocketPeer, acceptKey } from './ws.js';

const args = process.argv.slice(2);
const option = (name, fallback) => {
  const at = args.indexOf(name);
  return at >= 0 && args[at + 1] !== undefined ? Number(args[at + 1]) : fallback;
};
const PORT = option('--port', 0);
const MAX_SECONDS = Math.min(Math.max(option('--max-seconds', 300), 5), 900);
const ATTACHMENT_BYTES = 2048;

const db = new DatabaseSync(':memory:');
const sql = {
  all: (query, ...params) => db.prepare(query).all(...params),
  get: (query, ...params) => db.prepare(query).get(...params),
  run: (query, ...params) => { db.prepare(query).run(...params); },
};
const peers = new Set();
// The service's clock runs ahead of the real one by what the tests advanced it, so rate limits refill without waiting.
let clockSkewMs = 0;
const now = () => Date.now() + clockSkewMs;
const stats = { files: 0, replies_dropped: 0, dump_acks_dropped: 0, legacy_refused: 0 };
// Faults, armed by GET or POST /__test/fault: drop_reply=<op>, drop_dump_ack=1 and stall_ms=N are one-shot or lasting; legacy=1|0
// makes the service answer like one from before report schema 2.
const faults = { dropReply: new Set(), dropDumpAck: 0, stallMs: 0, legacy: false };
// What a service from before report schema 2 refuses: the new members and the operations it does not know.
const LEGACY_MEMBERS = ['title_id', 'media_id', 'game_build', 'xex_sha256', 'request_id', 'dump_file', 'dump_bytes', 'dump_sha256'];
const LEGACY_REFUSED_OPS = ['incident.dump', 'incident.dump_end', 'incident.feedback'];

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
  sockets: () => [...peers].map((peer) => peer.conn),
  now,
  log: (text) => console.error(text),
});

function attach(peer, address) {
  let attachment = address;
  peer.conn = {
    attachment: () => (attachment === null ? null : JSON.parse(JSON.stringify(attachment))),
    setAttachment: (value) => {
      const text = JSON.stringify(value);
      if (text.length > ATTACHMENT_BYTES) throw new Error('attachment over 2 KiB');
      attachment = JSON.parse(text);
    },
    send: (reply) => {
      let text = reply;
      if (peer.pendingOp && faults.dropReply.has(peer.pendingOp)) {
        faults.dropReply.delete(peer.pendingOp);
        stats.replies_dropped += 1;
        peer.drop();
        return;
      }
      if (peer.pendingDump && faults.dropDumpAck > 0) {
        faults.dropDumpAck -= 1;
        stats.dump_acks_dropped += 1;
        peer.drop();
        return;
      }
      if (faults.legacy && peer.pendingOp === 'hello') {
        text = JSON.stringify({ ...JSON.parse(text), capabilities: { bug_reports: true } });
      }
      const deliver = () => peer.sendText(text);
      if (faults.stallMs > 0) setTimeout(deliver, faults.stallMs); else deliver();
    },
  };
}

function handleMessage(peer, data, isBinary) {
  if (isBinary) {
    peer.pendingOp = null;
    peer.pendingDump = true;
    hub.binary(peer.conn, data);
    peer.pendingDump = false;
    return;
  }
  if (data === 'ping') { peer.sendText('pong'); return; }
  let parsed = null;
  try { parsed = JSON.parse(data); peer.pendingOp = parsed.op; } catch { peer.pendingOp = null; }
  if (faults.legacy && parsed && typeof parsed === 'object') {
    const refused = LEGACY_REFUSED_OPS.includes(parsed.op) || (parsed.op === 'incident.file' && LEGACY_MEMBERS.some((key) => Object.hasOwn(parsed, key)));
    if (refused) {
      stats.legacy_refused += 1;
      peer.sendText(JSON.stringify({ re: parsed.seq, code: 'bad_request' }));
      return;
    }
  }
  if (peer.pendingOp === 'incident.file') stats.files += 1;
  peer.pendingDump = false;
  hub.message(peer.conn, data);
}

const adminSource = {
  now,
  incidents: (page) => hub.desk.list(page),
  incident: (id) => hub.incident(id),
  setIncidentStatus: (id, change) => hub.desk.setStatus(id, change, now()),
  deleteIncident: (id) => hub.desk.remove(id),
  incidentDump: (id) => {
    const dump = hub.desk.dump(id);
    const bytes = hub.desk.dumpContent(id);
    return bytes ? { file: dump.file, bytes } : null;
  },
};
const guard = adminGuard();

async function readBody(request) {
  const chunks = [];
  let size = 0;
  for await (const chunk of request) {
    size += chunk.length;
    if (size > 16384) return null;
    chunks.push(chunk);
  }
  return Buffer.concat(chunks).toString('utf8');
}

async function control(request, response, url) {
  const { pathname } = url;
  const send = (status, body) => {
    response.writeHead(status, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' });
    response.end(JSON.stringify(body));
  };
  if (pathname === '/__test/stats') {
    send(200, { ...stats, reports: db.prepare('SELECT COUNT(*) AS n FROM incidents').get().n });
    return;
  }
  // The same controls as GET, for the launcher tests, which can only make GET requests.
  if (request.method === 'GET' && pathname === '/__test/fault') {
    const query = url.searchParams;
    if (query.has('drop_reply')) faults.dropReply.add(query.get('drop_reply'));
    if (query.get('drop_dump_ack') === '1') faults.dropDumpAck += 1;
    if (query.has('stall_ms')) {
      const ms = Number(query.get('stall_ms'));
      if (Number.isInteger(ms) && ms >= 0 && ms <= 60000) faults.stallMs = ms;
    }
    if (query.has('legacy')) faults.legacy = query.get('legacy') === '1';
    const advance = Number(query.get('advance_ms'));
    if (query.has('advance_ms') && Number.isInteger(advance) && advance > 0 && advance <= 3600000 && clockSkewMs + advance <= 6 * 3600000) {
      clockSkewMs += advance;
    }
    send(200, { ok: true });
    return;
  }
  if (request.method === 'GET' && pathname === '/__test/status') {
    const query = url.searchParams;
    const { change } = readStatusChange({
      status: query.get('status') ?? 'new',
      player_message: query.get('message') ?? '',
      fixed_version: query.get('fixed_version') ?? '',
      ...(query.get('retest') === '1' ? { retest: true } : {}),
    });
    const saved = change && hub.desk.setStatus(query.get('ticket') ?? '', change, now());
    send(saved ? 200 : 404, saved ?? { error: 'not_found' });
    return;
  }
  if (pathname === '/__test/fault' && request.method === 'POST') {
    const text = await readBody(request);
    let body;
    try { body = JSON.parse(text); } catch { send(400, { error: 'json' }); return; }
    if (typeof body.drop_reply === 'string') faults.dropReply.add(body.drop_reply);
    if (body.drop_dump_ack === true) faults.dropDumpAck += 1;
    if (Number.isInteger(body.stall_ms) && body.stall_ms >= 0 && body.stall_ms <= 60000) faults.stallMs = body.stall_ms;
    send(200, { ok: true });
    return;
  }
  if (pathname === '/__test/status' && request.method === 'POST') {
    const text = await readBody(request);
    let body;
    try { body = JSON.parse(text); } catch { send(400, { error: 'json' }); return; }
    const { change } = readStatusChange(body.change);
    const saved = change && hub.desk.setStatus(body.ticket, change, now());
    send(saved ? 200 : 404, saved ?? { error: 'not_found' });
    return;
  }
  send(404, { error: 'not_found' });
}

const server = createServer(async (request, response) => {
  const url = new URL(request.url, 'http://127.0.0.1');
  if (url.pathname.startsWith('/__test/')) { await control(request, response, url); return; }
  if (isAdminPath(url.pathname) && process.env.IM2_TEST_ADMIN_TOKEN) {
    const init = { method: request.method, headers: request.headers };
    const result = await handleAdmin(new Request(`http://127.0.0.1${request.url}`, init), { IM2_DASHBOARD_TOKEN: process.env.IM2_TEST_ADMIN_TOKEN }, adminSource, () => {}, guard);
    response.writeHead(result.status, Object.fromEntries(result.headers));
    response.end(Buffer.from(await result.arrayBuffer()));
    return;
  }
  if (url.pathname === '/health') {
    response.writeHead(200, { 'Content-Type': 'application/json' });
    response.end(JSON.stringify({ service: SERVICE, protocol: PROTOCOL, build: WORKER_BUILD, status: 'ok' }));
    return;
  }
  response.writeHead(404);
  response.end();
});

server.on('upgrade', (request, socket) => {
  const key = request.headers['sec-websocket-key'];
  const url = new URL(request.url, 'http://127.0.0.1');
  if (url.pathname !== '/reports' || typeof key !== 'string') { socket.end('HTTP/1.1 404 Not Found\r\n\r\n'); return; }
  const first = hub.admit(request.headers['cf-connecting-ip'] ?? request.socket.remoteAddress ?? '');
  if (!first) { socket.end('HTTP/1.1 429 Too Many Requests\r\n\r\n'); return; }
  socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acceptKey(key)}\r\n\r\n`);
  const peer = new WebSocketPeer(socket, {
    onMessage: (data, isBinary) => handleMessage(peer, data, isBinary),
    onClose: () => peers.delete(peer),
  });
  attach(peer, first);
  peers.add(peer);
});

const maintenance = setInterval(() => hub.maintain(now()), 5000);

function shutdown() {
  clearInterval(maintenance);
  for (const peer of peers) peer.drop();
  server.close(() => process.exit(0));
  setTimeout(() => process.exit(0), 2000).unref();
}

process.on('SIGTERM', shutdown);
process.on('SIGINT', shutdown);
setTimeout(shutdown, MAX_SECONDS * 1000).unref();

server.listen(PORT, '127.0.0.1', () => {
  console.log(`LISTENING 127.0.0.1:${server.address().port}`);
});
