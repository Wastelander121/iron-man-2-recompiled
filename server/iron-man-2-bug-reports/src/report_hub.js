import { INCIDENT, IncidentDesk, incidentTicket, readClaims, readIncident, readReadClaim } from './incidents.js';
import { RateLimiter } from './rate_limit.js';
import { BUCKETS, LIMITS, ProtocolError, fail, ipGroup, isInt, isObject, parseHello, takeToken } from './protocol.js';
import { sha256Hex } from './sha256.js';

const randomHex = (bytes) => Array.from(crypto.getRandomValues(new Uint8Array(bytes)),
  (byte) => byte.toString(16).padStart(2, '0')).join('');

export class ReportHub {
  constructor({ sql, transaction, sockets, now, log }) {
    this.host = { sql, transaction, sockets, now, log };
    sql.run('CREATE TABLE IF NOT EXISTS report_meta (k TEXT PRIMARY KEY, v TEXT NOT NULL)');
    this.salt = sql.get("SELECT v FROM report_meta WHERE k = 'salt'")?.v;
    if (!this.salt) {
      this.salt = randomHex(16);
      sql.run("INSERT INTO report_meta (k, v) VALUES ('salt', ?)", this.salt);
    }
    this.desk = new IncidentDesk(sql, this.salt);
    this.helloLimit = new RateLimiter({ burst: 12, perSecond: 1 / 15 });
    this.statusLimit = new RateLimiter({ burst: 30, perSecond: 0.5 });
    this.readLimit = new RateLimiter({ burst: 10, perSecond: 1 / 30 });
  }

  admit(ip) {
    const address = sha256Hex(`${this.salt}|${ipGroup(ip)}`).slice(0, 32);
    const open = this.host.sockets().filter((socket) => socket.attachment()?.address === address).length;
    return open < LIMITS.socketsPerIp ? { address, seen: this.host.now() } : null;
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
      if (msg.op === 'incident.status' || msg.op === 'incident.read') {
        const budget = takeToken(att.reportBudget, BUCKETS.incidentStatus, now);
        const limit = msg.op === 'incident.read' ? this.readLimit : this.statusLimit;
        if (!budget || !limit.take(att.address, now)) fail('limit', 'slow down');
        att.reportBudget = budget;
      }
      reply = { re: seq, code: 'ok', ...this.handle(att, msg, now) };
    } catch (error) {
      if (!(error instanceof ProtocolError)) this.host.log('report service: request failed');
      reply = { re: seq, code: error instanceof ProtocolError ? error.code : 'internal' };
    }
    conn.setAttachment(att);
    conn.send(JSON.stringify(reply));
  }

  handle(att, msg, now) {
    switch (msg.op) {
      case 'hello': {
        if (att.player || !this.helloLimit.take(att.address, now)) fail('limit');
        const hello = parseHello(msg);
        if (hello.presence || hello.relay) fail('bad_request', 'report connection required');
        att.player = hello.player;
        return { player: hello.player, name: hello.name, time: now };
      }
      case 'incident.file':
        if (!att.player) fail('no_session');
        return this.fileIncident(att, msg, now);
      case 'incident.status': {
        const claims = readClaims(msg);
        if (!claims) fail('bad_request', 'reports');
        return { reports: this.desk.statuses(claims) };
      }
      case 'incident.read': {
        const claim = readReadClaim(msg);
        if (!claim) fail('bad_request', 'receipt');
        const report = this.desk.report(claim);
        if (!report) fail('not_found');
        return { report };
      }
      default:
        fail('bad_request', 'unknown op');
    }
  }

  fileIncident(att, msg, now) {
    const parsed = readIncident(msg);
    if (parsed.code) fail(parsed.code, parsed.detail);
    const refusal = this.desk.refusal(att.player, att.address, now);
    if (refusal) fail(refusal);
    let ticket;
    do ticket = incidentTicket(crypto.getRandomValues(new Uint8Array(6)));
    while (this.desk.taken(ticket));
    const receipt = randomHex(32);
    this.host.transaction(() => {
      this.desk.file(parsed.incident, ticket, att.player, att.address, now);
      this.desk.track(ticket, receipt, now);
    });
    return { ticket, receipt, submitted_at: now };
  }

  incident(ticket) {
    const found = this.desk.get(ticket);
    return found ? { ...found, ...this.desk.status(ticket) } : null;
  }
}
