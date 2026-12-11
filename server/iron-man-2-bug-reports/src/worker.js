import { DurableObject } from 'cloudflare:workers';
import { handleAdmin, isAdminPath } from './admin.js';
import { INCIDENT, isTicket, readStatusChange } from './incidents.js';
import { LIMITS, PROTOCOL, SERVICE, WORKER_BUILD, ipGroup } from './protocol.js';
import { ReportHub } from './report_hub.js';

const SWEEP_EVERY_MS = 60 * 1000;
const MAX_STATUS_BODY_CHARS = 8192;

const bindable = (arg) => (arg instanceof Uint8Array ? arg.buffer.slice(arg.byteOffset, arg.byteOffset + arg.byteLength) : arg);

const sqlOf = (sql) => ({
  all: (query, ...args) => sql.exec(query, ...args.map(bindable)).toArray(),
  get: (query, ...args) => sql.exec(query, ...args.map(bindable)).toArray()[0],
  run: (query, ...args) => { sql.exec(query, ...args.map(bindable)); },
});

const connection = (socket) => ({
  attachment: () => socket.deserializeAttachment() ?? null,
  setAttachment: (value) => socket.serializeAttachment(value),
  send: (text) => socket.send(text),
});

const noContent = (status) => new Response(null, { status });

export class IronMan2Reports extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair('ping', 'pong'));
    this.sweptAt = 0;
    this.hub = new ReportHub({
      sql: sqlOf(ctx.storage.sql),
      transaction: (fn) => ctx.storage.transactionSync(fn),
      sockets: () => ctx.getWebSockets().map(connection),
      now: () => Date.now(),
      log: (text) => console.log(text),
    });
  }

  async fetch(request) {
    if (request.headers.get('Upgrade')?.toLowerCase() !== 'websocket') {
      return this.incidentRoute(request);
    }
    const first = this.hub.admit(request.headers.get('CF-Connecting-IP') ?? '');
    if (!first) return new Response('Too many connections from this address', { status: 429 });
    const [client, server] = Object.values(new WebSocketPair());
    this.ctx.acceptWebSocket(server);
    server.serializeAttachment(first);
    if (await this.ctx.storage.getAlarm() === null) await this.ctx.storage.setAlarm(Date.now() + LIMITS.helloMs);
    return new Response(null, { status: 101, webSocket: client });
  }

  async incidentRoute(request) {
    const url = new URL(request.url);
    if (url.pathname === '/incidents' && request.method === 'GET') {
      const number = (name, fallback) => (url.searchParams.has(name) ? Number(url.searchParams.get(name)) : fallback);
      return Response.json(this.hub.desk.list({ limit: number('limit', INCIDENT.listMost), offset: number('offset', 0) }));
    }
    const match = /^\/incidents\/([^/]+)(?:\/(status|dump))?$/.exec(url.pathname);
    if (!match || !isTicket(match[1])) return noContent(404);
    const [, ticket, action] = match;
    if (!action && request.method === 'GET') {
      const report = this.hub.incident(ticket);
      return report ? Response.json(report) : noContent(404);
    }
    if (!action && request.method === 'DELETE') {
      const removed = this.hub.desk.remove(ticket);
      for (const socket of this.ctx.getWebSockets()) {
        const att = socket.deserializeAttachment();
        if (att?.upload === ticket) {
          delete att.upload;
          socket.serializeAttachment(att);
        }
      }
      return removed ? Response.json({ deleted: true }) : noContent(404);
    }
    if (action === 'dump' && request.method === 'GET') {
      const dump = this.hub.desk.dump(ticket);
      const bytes = dump?.complete ? this.hub.desk.dumpContent(ticket) : null;
      return bytes ? new Response(bytes, { headers: { 'X-Dump-File': dump.file } }) : noContent(404);
    }
    if (action === 'status' && request.method === 'POST') {
      const text = await request.text();
      if (text.length > MAX_STATUS_BODY_CHARS) return noContent(413);
      let body;
      try { body = JSON.parse(text); } catch { return noContent(400); }
      const { change } = readStatusChange(body);
      if (!change) return noContent(400);
      const saved = this.hub.desk.setStatus(ticket, change, Date.now());
      return saved ? Response.json(saved) : noContent(404);
    }
    return noContent(405);
  }

  async webSocketMessage(socket, message) {
    if (typeof message === 'string') {
      if (message.length > INCIDENT.frameChars) {
        socket.close(1009, 'report frame size limit');
        return;
      }
      this.hub.message(connection(socket), message);
    } else {
      if (message.byteLength > INCIDENT.dumpChunkBytes + 64) {
        socket.close(1009, 'report frame size limit');
        return;
      }
      this.hub.binary(connection(socket), new Uint8Array(message));
    }
    await this.armSweep();
  }

  // An upload nobody finishes has to go after a day even when no launcher is connected by then.
  async armSweep() {
    if (await this.ctx.storage.getAlarm() !== null) return;
    const due = this.hub.desk.nextSweepAt();
    if (due) await this.ctx.storage.setAlarm(due);
  }

  webSocketClose(socket, code) {
    socket.close(code === 1005 ? 1000 : code, 'closed');
  }

  async alarm() {
    const now = Date.now();
    let active = false;
    for (const socket of this.ctx.getWebSockets()) {
      const att = socket.deserializeAttachment();
      const timeout = att?.player ? LIMITS.silenceMs : LIMITS.helloMs;
      if (att && now - att.seen < timeout) active = true;
      else socket.close(1000, 'idle');
    }
    let due = this.hub.desk.nextSweepAt();
    if (!active || now - this.sweptAt >= SWEEP_EVERY_MS) {
      this.sweptAt = now;
      due = this.hub.maintain(now);
    }
    const next = active ? now + LIMITS.helloMs : null;
    const at = [next, due].filter((time) => time !== null).sort((a, b) => a - b)[0];
    if (at !== undefined) await this.ctx.storage.setAlarm(Math.max(at, now + 1000));
  }
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    const desk = () => env.REPORTS.get(env.REPORTS.idFromName('iron-man-2-reports-v1'));
    if (url.pathname === '/reports' && request.headers.get('Upgrade')?.toLowerCase() === 'websocket') {
      const key = ipGroup(request.headers.get('CF-Connecting-IP') ?? '');
      if (env.WS_UPGRADE_LIMITER && !(await env.WS_UPGRADE_LIMITER.limit({ key })).success) {
        return new Response('Too many requests', { status: 429 });
      }
      return desk().fetch(request);
    }
    if (isAdminPath(url.pathname)) {
      const call = async (path, init) => {
        const response = await desk().fetch(new Request(`https://reports.internal${path}`, init));
        if (response.status === 404) return null;
        if (!response.ok) throw new Error(`reports answered ${response.status}`);
        return response;
      };
      const read = async (path, init) => (await call(path, init))?.json() ?? null;
      return handleAdmin(request, env, {
        incidents: ({ limit, offset }) => read(`/incidents?limit=${limit}&offset=${offset}`),
        incident: (ticket) => read(`/incidents/${ticket}`),
        setIncidentStatus: (ticket, change) => read(`/incidents/${ticket}/status`, {
          method: 'POST', body: JSON.stringify(change),
        }),
        deleteIncident: async (ticket) => Boolean(await call(`/incidents/${ticket}`, { method: 'DELETE' })),
        incidentDump: async (ticket) => {
          const response = await call(`/incidents/${ticket}/dump`);
          return response ? { file: response.headers.get('X-Dump-File') ?? '', bytes: new Uint8Array(await response.arrayBuffer()) } : null;
        },
      }, (text) => console.log(text));
    }
    if (request.method === 'GET' && url.pathname === '/health') {
      return Response.json({ service: SERVICE, protocol: PROTOCOL, build: WORKER_BUILD, status: 'ok' });
    }
    return new Response(null, { status: 404 });
  },
};
