// The private routes under /admin: a static dashboard shell and its JSON routes, all answering 404 unless the
// IM2_DASHBOARD_TOKEN secret is set, the JSON routes only with `Authorization: Bearer <IM2_DASHBOARD_TOKEN>`. No Cloudflare
// import, so Node runs it in the tests and in the development server.
import { ADMIN_CSP, ADMIN_HTML } from './admin_page.js';
import { INCIDENT, dumpDownloadName, isTicket, logDownloadName, readStatusChange } from './incidents.js';
import { RateLimiter } from './rate_limit.js';
import { sha256Hex } from './sha256.js';

export const MIN_TOKEN_CHARS = 16;
const MAX_STATUS_BODY_CHARS = 8 * 1024;
export const ADMIN_LIMITS = {
  // Wrong tokens per address; a right token is never counted.
  failures: { burst: 10, perSecond: 1 / 60 },
  operations: { burst: 120, perSecond: 2 },
};

// The limits of one isolate, which is also where a guessing client is: it cannot spread its tries over the others.
export function adminGuard() {
  return { failures: new RateLimiter(ADMIN_LIMITS.failures), operations: new RateLimiter(ADMIN_LIMITS.operations) };
}

const defaultGuard = adminGuard();

const SECURITY_HEADERS = {
  'Cache-Control': 'no-store',
  'X-Content-Type-Options': 'nosniff',
  'Referrer-Policy': 'no-referrer',
  'X-Frame-Options': 'DENY',
  'Cross-Origin-Resource-Policy': 'same-origin',
};

export const isAdminPath = (pathname) => pathname === '/admin' || pathname.startsWith('/admin/');

export const adminEnabled = (env) => typeof env?.IM2_DASHBOARD_TOKEN === 'string'
  && env.IM2_DASHBOARD_TOKEN.length >= MIN_TOKEN_CHARS;

function reply(body, status, type, extra = {}) {
  return new Response(body, { status, headers: { ...SECURITY_HEADERS, 'Content-Type': type, ...extra } });
}

const json = (value, status = 200, extra = {}) => reply(JSON.stringify(value), status, 'application/json; charset=utf-8', extra);

// Compares digests so the time taken does not depend on where the texts differ.
export function tokenMatches(authorization, token) {
  if (typeof token !== 'string' || token.length < MIN_TOKEN_CHARS) return false;
  const given = typeof authorization === 'string' && authorization.startsWith('Bearer ') ? authorization.slice(7) : '';
  const a = sha256Hex(given);
  const b = sha256Hex(token);
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return diff === 0;
}

const ROUTES = {
  '/admin/api/incidents': { name: 'incidents', methods: ['GET'] },
};

const INCIDENTS_PATH = '/admin/api/incidents';

// The dashboard API behind a path, or null. A report id is checked after the token, before anything reads it.
function adminRoute(pathname) {
  if (Object.hasOwn(ROUTES, pathname)) return ROUTES[pathname];
  if (!pathname.startsWith(`${INCIDENTS_PATH}/`)) return null;
  const [ticket, rest, ...more] = pathname.slice(INCIDENTS_PATH.length + 1).split('/');
  if (more.length > 0) return null;
  if (rest === undefined) return { name: 'incident', ticket, methods: ['GET', 'DELETE'] };
  if (rest === 'log') return { name: 'incident_log', ticket, methods: ['GET'] };
  if (rest === 'dump') return { name: 'incident_dump', ticket, methods: ['GET'] };
  if (rest === 'status') return { name: 'incident_status', ticket, methods: ['POST'] };
  return null;
}

// The page of the list asked for, or null when `limit` or `offset` is not a whole number in range.
function listPage(url) {
  const number = (name, fallback, lo, hi) => {
    const text = url.searchParams.get(name);
    if (text === null) return fallback;
    return /^[0-9]{1,6}$/.test(text) && Number(text) >= lo && Number(text) <= hi ? Number(text) : null;
  };
  const limit = number('limit', INCIDENT.listMost, 1, INCIDENT.listMost);
  const offset = number('offset', 0, 0, INCIDENT.kept);
  return limit === null || offset === null ? null : { limit, offset };
}

async function saveIncidentStatus(request, ticket, source) {
  const text = await request.text();
  if (text.length > MAX_STATUS_BODY_CHARS) return json({ error: 'too_large' }, 413);
  let body = null;
  try {
    body = JSON.parse(text);
  } catch {
    return json({ error: 'bad_request', detail: 'invalid JSON' }, 400);
  }
  const { change, detail } = readStatusChange(body);
  if (!change) return json({ error: 'bad_request', detail }, 400);
  const saved = await source.setIncidentStatus(ticket, change);
  return saved ? json(saved) : json({ error: 'not_found' }, 404);
}

export async function handleAdmin(request, env, source, log = () => {}, guard = defaultGuard) {
  if (!adminEnabled(env)) return json({ error: 'not_found' }, 404);
  const url = new URL(request.url);
  if (request.method === 'GET' && (url.pathname === '/admin' || url.pathname === '/admin/')) {
    return reply(ADMIN_HTML, 200, 'text/html; charset=utf-8', { 'Content-Security-Policy': ADMIN_CSP });
  }
  const route = adminRoute(url.pathname);
  if (!route) {
    if (request.method !== 'GET') return json({ error: 'method_not_allowed' }, 405, { Allow: 'GET' });
    return json({ error: 'not_found' }, 404);
  }
  if (!route.methods.includes(request.method)) {
    return json({ error: 'method_not_allowed' }, 405, { Allow: route.methods.join(', ') });
  }
  const now = source.now?.() ?? Date.now();
  const caller = `${request.headers.get('CF-Connecting-IP') ?? ''}`;
  if (!guard.failures.allows(caller, now)) return json({ error: 'limit' }, 429, { 'Retry-After': '60' });
  if (!tokenMatches(request.headers.get('Authorization'), env.IM2_DASHBOARD_TOKEN)) {
    guard.failures.take(caller, now);
    return json({ error: 'unauthorized' }, 401, { 'WWW-Authenticate': 'Bearer' });
  }
  if (!guard.operations.take(caller, now)) return json({ error: 'limit' }, 429, { 'Retry-After': '30' });
  if (route.ticket !== undefined && !isTicket(route.ticket)) {
    return json({ error: 'bad_request', detail: 'invalid report id' }, 400);
  }
  try {
    if (route.name === 'incidents') {
      const page = listPage(url);
      return page ? json(await source.incidents(page)) : json({ error: 'bad_request', detail: 'page' }, 400);
    }
    if (route.name === 'incident' && request.method === 'DELETE') {
      return await source.deleteIncident(route.ticket) ? json({ deleted: true }) : json({ error: 'not_found' }, 404);
    }
    if (route.name === 'incident_dump') {
      const dump = await source.incidentDump(route.ticket);
      if (!dump) return json({ error: 'not_found' }, 404);
      return reply(dump.bytes, 200, 'application/octet-stream', {
        'Content-Disposition': `attachment; filename="${dumpDownloadName({ ticket: route.ticket }, dump.file)}"`,
        'Content-Length': String(dump.bytes.byteLength),
      });
    }
    if (route.name === 'incident_status') return await saveIncidentStatus(request, route.ticket, source);
    if (route.name === 'incident') {
      const incident = await source.incident(route.ticket);
      return incident ? json(incident) : json({ error: 'not_found' }, 404);
    }
    const incident = await source.incident(route.ticket);
    if (!incident) return json({ error: 'not_found' }, 404);
    return reply(incident.log_text, 200, 'text/plain; charset=utf-8',
      { 'Content-Disposition': `attachment; filename="${logDownloadName(incident)}"` });
  } catch (error) {
    log(`admin: reports unavailable: ${error?.message ?? error}`);
    return json({ error: 'unavailable' }, 502);
  }
}
