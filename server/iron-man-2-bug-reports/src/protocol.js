import { sha256Hex } from './sha256.js';

export const SERVICE = 'iron-man-2-bug-reports';
export const PROTOCOL = 4;
// Incremented whenever a deployment changes what the service answers, so /health identifies the running build.
export const WORKER_BUILD = 1;
const GAME_ID = 'iron-man-2';
const GUESTS = ['base'];

export const LIMITS = {
  frameBytes: 4096,
  versionChars: 16,
  platformChars: 16,
  nameChars: 16,
  socketsPerIp: 16,
  helloMs: 10000,
  silenceMs: 45000,
};

export const BUCKETS = {
  any: { burst: 60, perSecond: 20 },
  report: { burst: 10, perSecond: 0.3 },
  dumpChunk: { burst: 160, perSecond: 40 },
};

// What the service tells a launcher it can do, in the answer to `hello`. A launcher uses only what it is told here.
export const REPORT_SCHEMA = 2;

export const isObject = (v) => v !== null && typeof v === 'object' && !Array.isArray(v);
export const isInt = (v, lo, hi) => Number.isInteger(v) && v >= lo && v <= hi;

export function takeToken(bucket, spec, now, cost = 1) {
  const [tokens, last] = bucket ?? [spec.burst, now];
  const refilled = Math.min(spec.burst, tokens + ((now - last) / 1000) * spec.perSecond);
  if (refilled < cost) return null;
  return [refilled - cost, now];
}

const PLAYER_ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';

export class ProtocolError extends Error {
  constructor(code, detail = '', body = {}) {
    super(detail || code);
    this.code = code;
    this.body = body;
  }
}

export const fail = (code, detail, body) => {
  throw new ProtocolError(code, detail, body);
};

export function playerIdFor(token) {
  const digest = sha256Hex(`iron-man-2-player-id:${token}`);
  let id = '';
  for (let i = 0; i < 8; i++) {
    id += PLAYER_ALPHABET[parseInt(digest.slice(i * 2, i * 2 + 2), 16) % PLAYER_ALPHABET.length];
    if (i === 3) id += '-';
  }
  return id;
}

export function cleanName(value) {
  if (typeof value !== 'string') fail('bad_request', 'name expected');
  const name = value.replace(/[^A-Za-z0-9_-]/g, '').slice(0, LIMITS.nameChars);
  return name || 'Player';
}

export function cleanLabel(value, maxChars) {
  if (value === undefined) return '';
  if (typeof value !== 'string') fail('bad_request', 'text expected');
  return value.replace(/[^A-Za-z0-9 ._+-]/g, '').slice(0, maxChars);
}

export function parseHello(message) {
  if (message.proto !== PROTOCOL) fail('proto', 'protocol version not supported');
  if (message.game !== GAME_ID) fail('bad_game', 'unknown game');
  if (!GUESTS.includes(message.guest)) fail('bad_guest', 'unknown guest version');
  if (!Number.isInteger(message.build) || message.build < 0 || message.build > 0xffff) {
    fail('bad_request', 'build expected');
  }
  if (typeof message.token !== 'string' || !/^[0-9a-f]{64}$/.test(message.token)) {
    fail('bad_request', 'token expected');
  }
  if (message.player !== playerIdFor(message.token)) fail('unauthorized', 'player id does not match');
  return {
    player: message.player,
    name: cleanName(message.name ?? 'Player'),
    guest: message.guest,
    build: message.build,
    version: cleanLabel(message.version, LIMITS.versionChars),
    platform: cleanLabel(message.platform, LIMITS.platformChars),
    presence: message.presence !== false,
    relay: message.relay === true,
  };
}

// Per-address limits group an IPv4-mapped IPv6 address with its IPv4 address and other IPv6 clients by their /64.
export function ipGroup(ip) {
  if (typeof ip !== 'string' || !ip.includes(':')) return String(ip);
  const mapped = /^::ffff:(\d{1,3}(?:\.\d{1,3}){3})$/i.exec(ip);
  if (mapped) return mapped[1];
  const [head, tail] = ip.split('::');
  const before = head ? head.split(':') : [];
  const after = tail ? tail.split(':') : [];
  const gap = tail === undefined ? [] : Array(Math.max(0, 8 - before.length - after.length)).fill('0');
  return [...before, ...gap, ...after].slice(0, 4).map((g) => g.toLowerCase().replace(/^0+(?=.)/, '')).join(':');
}
