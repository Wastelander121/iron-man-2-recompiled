import {
  DUMP_FRAME, INCIDENT, IncidentDesk, incidentTicket, readClaims, readDumpClaim, readFeedback, readIncident, readReadClaim,
  sessionEndOf,
} from './incidents.js';
import { RateLimiter } from './rate_limit.js';
import { BUCKETS, LIMITS, ProtocolError, REPORT_SCHEMA, fail, ipGroup, isInt, isObject, parseHello, takeToken } from './protocol.js';
import { sha256Hex } from './sha256.js';

const randomHex = (bytes) => Array.from(crypto.getRandomValues(new Uint8Array(bytes)),
  (byte) => byte.toString(16).padStart(2, '0')).join('');

// Per-address and service-wide limits of each operation. A socket has its own budget on top of these.
export const OPERATION_LIMITS = {
  hello: { burst: 12, perSecond: 1 / 15 },
  fileAddress: { burst: 16, perSecond: 1 / 30 },
  fileAll: { burst: 40, perSecond: 1 / 3 },
  status: { burst: 20, perSecond: 1 / 15 },
  read: { burst: 10, perSecond: 1 / 30 },
  feedback: { burst: 10, perSecond: 1 / 30 },
  dump: { burst: 12, perSecond: 1 / 20 },
  lookupAll: { burst: 200, perSecond: 2 },
  // Failed claims only: a launcher whose reports were deleted keeps asking for them, so this is far above honest use.
  badReceipt: { burst: 60, perSecond: 0.2 },
};

export const CAPABILITIES = {
  bug_reports: true,
  report_schema: REPORT_SCHEMA,
  incident_feedback: true,
  incident_dump: true,
  incident_idempotent: true,
  dump_chunk_bytes: INCIDENT.dumpChunkBytes,
  dump_max_bytes: INCIDENT.dumpBytes,
};

const DUMP_FRAME_MOST_BYTES = DUMP_FRAME.headerBytes[2] + INCIDENT.dumpChunkBytes;
const TWO_POW_32 = 2 ** 32;
const OFFSET_HIGH_MOST = 0x1fffff;

// The offset and bytes of a dump chunk, or null when the frame is not one.
function readDumpFrame(bytes) {
  if (bytes.length < 4 || bytes[0] !== DUMP_FRAME.magic[0] || bytes[1] !== DUMP_FRAME.magic[1]) return null;
  const version = bytes[2];
  if (!DUMP_FRAME.versions.includes(version) || bytes[3] !== DUMP_FRAME.chunk) return null;
  const head = DUMP_FRAME.headerBytes[version];
  if (bytes.length <= head) return null;
  let offset = null;
  if (version === 2) {
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const high = view.getUint32(4);
    if (high > OFFSET_HIGH_MOST) return null;
    offset = high * TWO_POW_32 + view.getUint32(8);
  }
  return { offset, data: bytes.subarray(head) };
}

export class ReportHub {
  constructor({ sql, transaction, sockets, now, log }) {
    this.host = { sql, transaction, sockets, now, log };
    sql.run('CREATE TABLE IF NOT EXISTS report_meta (k TEXT PRIMARY KEY, v TEXT NOT NULL)');
    this.salt = sql.get("SELECT v FROM report_meta WHERE k = 'salt'")?.v;
    if (!this.salt) {
      this.salt = randomHex(16);
      sql.run("INSERT INTO report_meta (k, v) VALUES ('salt', ?)", this.salt);
    }
    this.desk = new IncidentDesk({ ...sql, transaction }, this.salt);
    this.limits = Object.fromEntries(Object.entries(OPERATION_LIMITS).map(([name, spec]) => [name, new RateLimiter(spec)]));
  }

  admit(ip) {
    const address = sha256Hex(`${this.salt}|${ipGroup(ip)}`).slice(0, 32);
    const open = this.host.sockets().filter((socket) => socket.attachment()?.address === address).length;
    return open < LIMITS.socketsPerIp ? { address, seen: this.host.now() } : null;
  }

  // Applies the retention limits. Returns when the next one falls due, or null.
  maintain(now) {
    this.desk.sweep(now);
    for (const limiter of Object.values(this.limits)) limiter.prune(now);
    return this.desk.nextSweepAt();
  }

  guard(att, names, now) {
    for (const name of names) {
      const key = name.endsWith('All') ? 'all' : att.address;
      if (!this.limits[name].allows(key, now)) fail('limit', 'slow down');
    }
    for (const name of names) this.limits[name].take(name.endsWith('All') ? 'all' : att.address, now);
  }

  guardReceipts(att, now) {
    if (!this.limits.badReceipt.allows(att.address, now)) fail('limit', 'slow down');
  }

  receiptFailed(att, now, count = 1) {
    for (let i = 0; i < count; i++) this.limits.badReceipt.take(att.address, now);
  }

  send(conn, att, reply) {
    conn.setAttachment(att);
    conn.send(JSON.stringify(reply));
  }

  message(conn, text) {
    const att = conn.attachment();
    if (!att) return;
    let seq = null;
    let reply;
    try {
      if (typeof text !== 'string' || text.length > INCIDENT.frameChars) fail('too_large');
      if (text.length > LIMITS.frameBytes && !text.startsWith('{"op":"incident.file"')) fail('too_large');
      let msg;
      try { msg = JSON.parse(text); } catch { fail('bad_request', 'invalid JSON'); }
      if (!isObject(msg) || typeof msg.op !== 'string' || !isInt(msg.seq, 0, 0x7fffffff)) fail('bad_request', 'envelope');
      seq = msg.seq;
      if (msg.op !== 'incident.file' && text.length > LIMITS.frameBytes) fail('too_large');
      const now = this.host.now();
      const anyBudget = takeToken(att.anyBudget, BUCKETS.any, now);
      if (!anyBudget) fail('limit', 'slow down');
      att.anyBudget = anyBudget;
      att.seen = now;
      if (msg.op.startsWith('incident.') && msg.op !== 'incident.file') {
        const budget = takeToken(att.reportBudget, BUCKETS.report, now);
        if (!budget) fail('limit', 'slow down');
        att.reportBudget = budget;
      }
      reply = { re: seq, code: 'ok', ...this.handle(att, msg, now) };
    } catch (error) {
      if (!(error instanceof ProtocolError)) this.host.log('report service: request failed');
      reply = { re: seq, code: error instanceof ProtocolError ? error.code : 'internal', ...(error instanceof ProtocolError ? error.body : {}) };
    }
    this.send(conn, att, reply);
  }

  // A binary message is one chunk of the crash dump the socket opened with `incident.dump`.
  binary(conn, bytes) {
    const att = conn.attachment();
    if (!att) return;
    let reply;
    try {
      const now = this.host.now();
      if (!att.player) fail('no_session');
      if (bytes.length > DUMP_FRAME_MOST_BYTES) fail('too_large');
      const budget = takeToken(att.chunkBudget, BUCKETS.dumpChunk, now);
      if (!budget) fail('limit', 'slow down');
      att.chunkBudget = budget;
      att.seen = now;
      reply = { dump: 'chunk', code: 'ok', ...this.chunk(att, bytes) };
    } catch (error) {
      if (!(error instanceof ProtocolError)) this.host.log('report service: dump chunk failed');
      reply = { dump: 'chunk', code: error instanceof ProtocolError ? error.code : 'internal', ...(error instanceof ProtocolError ? error.body : {}) };
    }
    this.send(conn, att, reply);
  }

  chunk(att, bytes) {
    const ticket = att.upload;
    if (!ticket) fail('no_upload');
    const frame = readDumpFrame(bytes);
    if (!frame || frame.data.length > INCIDENT.dumpChunkBytes) fail('bad_request', 'dump frame');
    const dump = this.desk.dump(ticket);
    if (!dump) {
      delete att.upload;
      fail('not_found');
    }
    if (dump.complete) fail('dump_complete', '', { offset: dump.bytes });
    const stored = this.desk.dumpStored(ticket);
    if (frame.offset !== null && frame.offset !== stored) {
      // The same chunk twice, as after a lost acknowledgement, is accepted without storing it again.
      if (frame.offset < stored && frame.offset + frame.data.length <= stored) return { offset: stored, duplicate: true };
      fail('wrong_offset', '', { offset: stored });
    }
    if (stored + frame.data.length > dump.bytes) fail('too_large', '', { offset: stored });
    if (!this.desk.appendDump(ticket, stored, frame.data.slice())) {
      delete att.upload;
      fail('not_found');
    }
    return { offset: stored + frame.data.length };
  }

  handle(att, msg, now) {
    switch (msg.op) {
      case 'hello': {
        if (att.player) fail('limit');
        this.guard(att, ['hello'], now);
        const hello = parseHello(msg);
        if (hello.presence || hello.relay) fail('bad_request', 'report connection required');
        att.player = hello.player;
        return { player: hello.player, name: hello.name, time: now, capabilities: CAPABILITIES };
      }
      case 'incident.file':
        if (!att.player) fail('no_session');
        return this.fileIncident(att, msg, now);
      case 'incident.status': {
        const claims = readClaims(msg);
        if (!claims) fail('bad_request', 'reports');
        this.guardReceipts(att, now);
        this.guard(att, ['status', 'lookupAll'], now);
        const { failed, reports } = this.desk.statuses(claims);
        this.receiptFailed(att, now, failed);
        return { reports };
      }
      case 'incident.read': {
        const claim = readReadClaim(msg);
        if (!claim) fail('bad_request', 'receipt');
        this.guardReceipts(att, now);
        this.guard(att, ['read', 'lookupAll'], now);
        const report = this.desk.report(claim);
        if (!report) {
          this.receiptFailed(att, now);
          fail('not_found');
        }
        return { report: { ...report, ...this.desk.dumpSummary(report.ticket) } };
      }
      case 'incident.feedback': {
        const { feedback, detail } = readFeedback(msg);
        if (!feedback) fail('bad_request', detail);
        this.guardReceipts(att, now);
        this.guard(att, ['feedback', 'lookupAll'], now);
        const result = this.desk.answer(feedback, now);
        if (result.code) {
          if (result.code === 'not_found') this.receiptFailed(att, now);
          fail(result.code);
        }
        return { state: result.state };
      }
      case 'incident.dump':
        return this.openDump(att, msg, now);
      case 'incident.dump_end':
        return this.endDump(att, msg, now);
      default:
        fail('bad_request', 'unknown op');
    }
  }

  // The claimed report's tracking row, or a refusal that does not say whether the report exists.
  owned(att, claim, now) {
    if (!claim) fail('bad_request', 'receipt');
    this.guardReceipts(att, now);
    const row = this.desk.claimed(claim);
    if (!row) {
      this.receiptFailed(att, now);
      fail('not_found');
    }
    return row;
  }

  openDump(att, msg, now) {
    if (!att.player) fail('no_session');
    const claim = readDumpClaim(msg);
    if (!claim) fail('bad_request', 'receipt');
    this.guard(att, ['dump', 'lookupAll'], now);
    const row = this.owned(att, claim, now);
    const dump = this.desk.dump(row.ticket);
    if (!dump || !this.desk.get(row.ticket)) fail('not_found');
    if (dump.complete) {
      delete att.upload;
      return { state: 'stored', offset: dump.bytes, bytes: dump.bytes };
    }
    att.upload = row.ticket;
    return { state: 'uploading', offset: this.desk.dumpStored(row.ticket), bytes: dump.bytes, chunk_bytes: INCIDENT.dumpChunkBytes };
  }

  endDump(att, msg, now) {
    if (!att.player) fail('no_session');
    const row = this.owned(att, readDumpClaim(msg), now);
    const outcome = this.desk.completeDump(row.ticket);
    if (outcome === 'ok') {
      delete att.upload;
      return { state: 'stored', bytes: this.desk.dump(row.ticket).bytes };
    }
    if (outcome === 'dump_incomplete') fail('dump_incomplete', '', { offset: this.desk.dumpStored(row.ticket) });
    // A dump that fails its structure or hash check is dropped, so the launcher can send it again from the start.
    this.desk.resetDump(row.ticket);
    fail(outcome, '', { offset: 0 });
  }

  fileIncident(att, msg, now) {
    const parsed = readIncident(msg);
    if (parsed.code) fail(parsed.code, parsed.detail);
    const { incident, dump, requestId } = parsed;
    const payload = this.desk.payloadHash(incident, dump);
    if (requestId) {
      const prior = this.desk.filedUnder(requestId);
      if (prior) {
        if (prior.payload_hash !== payload) fail('request_conflict');
        return {
          ticket: prior.ticket,
          receipt: this.desk.receiptFor(requestId),
          submitted_at: prior.submitted_ms,
          replayed: true,
          ...this.desk.dumpSummary(prior.ticket),
        };
      }
    }
    this.guard(att, ['fileAddress', 'fileAll'], now);
    const refusal = this.desk.refusal(att.player, att.address, now);
    if (refusal) fail(refusal);
    let ticket;
    do ticket = incidentTicket(crypto.getRandomValues(new Uint8Array(6)));
    while (this.desk.taken(ticket));
    const receipt = requestId ? this.desk.receiptFor(requestId) : randomHex(32);
    this.host.transaction(() => {
      this.desk.file(incident, ticket, att.player, att.address, now, dump);
      this.desk.track(ticket, receipt, now, requestId, payload);
    });
    return { ticket, receipt, submitted_at: now, ...this.desk.dumpSummary(ticket) };
  }

  incident(ticket) {
    const found = this.desk.get(ticket);
    return found
      ? { ...found, session_end_line: sessionEndOf(found.log_text).session_end_line, ...this.desk.status(ticket), ...this.desk.dumpSummary(ticket) }
      : null;
  }
}
