import { DurableObject } from 'cloudflare:workers';
import { handleAdmin, isAdminPath } from './admin.js';
import { INCIDENT, isTicket, readStatusChange } from './incidents.js';
import { LIMITS, PROTOCOL, SERVICE, ipGroup } from './protocol.js';
import { ReportHub } from './report_hub.js';

const sqlOf = (sql) => ({
  all: (query, ...args) => sql.exec(query, ...args).toArray(),
  get: (query, ...args) => sql.exec(query, ...args).toArray()[0],
  run: (query, ...args) => { sql.exec(query, ...args); },
});

const connection = (socket) => ({
  attachment: () => socket.deserializeAttachment() ?? null,
  setAttachment: (value) => socket.serializeAttachment(value),
  send: (text) => socket.send(text),
});

export class IronMan2Reports extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair('ping', 'pong'));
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
    if (url.pathname === '/incidents' && request.method === 'GET') return Response.json(this.hub.desk.list());
    const match = /^\/incidents\/([^/]+)(\/status)?$/.exec(url.pathname);
    if (!match || !isTicket(match[1])) return new Response(null, { status: 404 });
    const [, ticket, status] = match;
    if (!status && request.method === 'GET') {
      const report = this.hub.incident(ticket);
      return report ? Response.json(report) : new Response(null, { status: 404 });
    }
    if (status && request.method === 'POST') {
      const text = await request.text();
      if (text.length > 8192) return new Response(null, { status: 413 });
      let body;
      try { body = JSON.parse(text); } catch { return new Response(null, { status: 400 }); }
      const { change } = readStatusChange(body);
      if (!change) return new Response(null, { status: 400 });
      const saved = this.hub.desk.setStatus(ticket, change, Date.now());
      return saved ? Response.json(saved) : new Response(null, { status: 404 });
    }
    return new Response(null, { status: 405 });
  }

  webSocketMessage(socket, message) {
    if (typeof message !== 'string' || message.length > INCIDENT.frameChars) {
      socket.close(1009, 'report frame size limit');
      return;
    }
    this.hub.message(connection(socket), message);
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
    if (active) await this.ctx.storage.setAlarm(now + LIMITS.helloMs);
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
      const read = async (path, init) => {
        const response = await desk().fetch(new Request(`https://reports.internal${path}`, init));
        if (response.status === 404) return null;
        if (!response.ok) throw new Error(`reports answered ${response.status}`);
        return response.json();
      };
      return handleAdmin(request, env, {
        incidents: () => read('/incidents'),
        incident: (ticket) => read(`/incidents/${ticket}`),
        setIncidentStatus: (ticket, change) => read(`/incidents/${ticket}/status`, {
          method: 'POST', body: JSON.stringify(change),
        }),
      }, (text) => console.log(text));
    }
    if (request.method === 'GET' && url.pathname === '/health') {
      return Response.json({ service: SERVICE, protocol: PROTOCOL, status: 'ok' });
    }
    return new Response(null, { status: 404 });
  },
};
