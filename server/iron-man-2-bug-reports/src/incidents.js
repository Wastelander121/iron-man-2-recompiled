// Problem reports filed from the launcher's Bug Report page (docs/bug-reports.md). A filed report holds only the
// fields below, all of them shown to the player first; who filed it and from where stay apart, in a quota whose keys are
// salted hashes and whose rows are gone after a day.
import { digestsMatch, hmacSha256Hex, sha256, sha256Hex, toHex } from './sha256.js';

export const INCIDENT = {
  frameChars: 160 * 1024,
  descriptionChars: 500,
  descriptionMinChars: 10,
  logBytes: 64 * 1024,
  metadataChars: 64,
  previewChars: 140,
  perAccountPerHour: 2,
  perAccountPerDay: 10,
  // Above an account's own limit, so one player cannot lock out the others behind the same shared address.
  perAddressPerDay: 30,
  perDay: 300,
  kept: 500,
  messageChars: 500,
  statusBatch: 30,
  statusKept: 5000,
  listMost: 500,
  // The runtime writes thread stacks and module lists without the heap, far below this.
  dumpBytes: 8 * 1024 * 1024,
  dumpMinBytes: 32,
  dumpChunkBytes: 64 * 1024,
  dumpsKept: 100,
  dumpPendingMs: 24 * 3600 * 1000,
  requestKeyMs: 24 * 3600 * 1000,
};

// A binary message that carries crash dump bytes: "DI", version, type, then (version 2) the offset of the first byte as
// eight big-endian bytes, then the bytes themselves. Version 1 has no offset: the bytes follow what is stored.
export const DUMP_FRAME = { magic: [0x44, 0x49], chunk: 1, versions: [1, 2], headerBytes: { 1: 4, 2: 12 } };
const MINIDUMP_MAGIC = [0x4d, 0x44, 0x4d, 0x50];
const MINIDUMP_HEADER_BYTES = 32;
const MINIDUMP_MOST_STREAMS = 4096;
const MINIDUMP_DIRECTORY_ENTRY_BYTES = 12;

export const INCIDENT_STATUSES = ['new', 'investigating', 'awaiting_player_test', 'fixed', 'cannot_reproduce', 'duplicate', 'not_a_bug',
  'closed'];
export const AWAITING_TEST = 'awaiting_player_test';

// How a session ended, read from the lines the port writes (src/session_lifecycle.cpp, src/crash_report.cpp). The exit
// classifications below mirror src/lifecycle.cpp: an exit the player chose is never a crash.
const NORMAL_EXITS = ['LauncherQuit', 'InGameQuit', 'WindowClose', 'NormalGuestExit', 'SettingsRelaunch', 'GuestBuildSwitch',
  'UpdaterRestart'];
const FAILED_EXITS = ['TerminalRuntimeFailure', 'TerminalGpuFailure', 'UnexpectedTermination'];
const OUT_OF_MEMORY_MARKS = ['STATUS_NO_MEMORY', 'ErrorOutOfDeviceMemory', 'ErrorOutOfHostMemory', 'VK_ERROR_OUT_OF_DEVICE_MEMORY',
  'VK_ERROR_OUT_OF_HOST_MEMORY', 'DXGI_ERROR_DEVICE_REMOVED', 'E_OUTOFMEMORY', 'std::bad_alloc', 'guest memory unavailable'];
export const SESSION_ENDS = ['device_lost', 'native_exception', 'startup_failure', 'terminal_failure', 'out_of_memory', 'hang', 'normal',
  'none'];
export const CRASH_ENDS = ['device_lost', 'native_exception', 'startup_failure', 'terminal_failure', 'out_of_memory'];
const SESSION_END_LINE_CHARS = 300;
const CRASH_EVENT_LINES = 8;
const SESSION_EXIT = /Session exit: ([A-Za-z]+)\s*$/;

// A report row that crashed: by its log, or by the minidump it announced.
export const isCrashRow = (row) => CRASH_ENDS.includes(row.session_end) || (row.dump_status !== undefined && row.dump_status !== 'none');

// The end of the session of a log, from its text alone, so a report without a minidump still names its cause. A device
// loss outranks the failures it causes.
export function sessionEndOf(logText) {
  const lines = typeof logText === 'string' ? logText.split('\n') : [];
  const last = (test) => { for (let i = lines.length - 1; i >= 0; i--) if (test(lines[i])) return i; return -1; };
  const exitName = (line) => SESSION_EXIT.exec(line.trimEnd())?.[1];
  const marks = [
    ['device_lost', last((line) => line.includes('GPU DEVICE LOST'))],
    ['native_exception', last((line) => line.includes('CRASH REPORT'))],
    ['startup_failure', last((line) => line.includes('STARTUP FAILURE ('))],
    ['terminal_failure', last((line) => FAILED_EXITS.includes(exitName(line)))],
    ['hang', last((line) => line.includes('=== BEGIN HANG REPORT ==='))],
    ['normal', last((line) => NORMAL_EXITS.includes(exitName(line)))],
  ];
  const found = marks.find(([, index]) => index >= 0);
  if (!found) return { session_end: 'none', session_end_line: '' };
  let [kind, index] = found;
  // The event of a crash report follows its header, after the rule.
  if (kind === 'native_exception' && index + 2 < lines.length) index += 2;
  const line = lines[index].trim().slice(0, SESSION_END_LINE_CHARS);
  const event = lines.slice(found[1], found[1] + CRASH_EVENT_LINES).join('\n');
  if (CRASH_ENDS.includes(kind) && kind !== 'device_lost' && OUT_OF_MEMORY_MARKS.some((mark) => event.includes(mark))) kind = 'out_of_memory';
  return { session_end: kind, session_end_line: line };
}

export const TEST_RESULTS = ['fixed', 'not_fixed'];

// Answer code of a refused report, and the abuse counter it adds to.
export const INCIDENT_LIMITED = {
  incident_hourly_limit: 'incident_hourly_limited',
  incident_daily_limit: 'incident_daily_limited',
  limit: 'incident_limited',
};

const HOUR_MS = 3600 * 1000;
const DAY_MS = 24 * HOUR_MS;
const ENVELOPE = new Set(['op', 'seq']);
const LOG_FILE = /^iron_man_2_[0-9]{3,10}(?:\.[0-9]{1,3})?\.log$/;
const DUMP_SUFFIX = /^(?:_(?:[2-9]|1[0-6]))?\.dmp$/;
const VERSION = /^[0-9A-Za-z][0-9A-Za-z.+-]{0,31}$/;
const PLATFORM = /^[A-Za-z0-9 ._+-]{1,16}$/;
const GUEST_IMAGES = ['Iron Man 2 (Xbox 360) 0.0.0.1 (53450836)', 'Not installed'];
const TITLE_OR_MEDIA_ID = /^(?:[0-9A-F]{8})?$/;
const SHA256_HEX = /^[0-9A-F]{64}$/;
const SHA256_LOWER = /^[0-9a-f]{64}$/;
const TICKET = /^IM2-[A-HJ-NP-Z2-9]{6}$/;
const RECEIPT = /^[0-9a-f]{64}$/;
const REQUEST_ID = /^[0-9a-f]{64}$/;
const STATUS_FIELDS = new Set(['status', 'fixed_version', 'player_message', 'retest']);
const FEEDBACK_FIELDS = new Set(['ticket', 'receipt', 'revision', 'result', 'launcher_version', 'game_build']);
const TICKET_ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';
const DUMP_KEYS = new Set(['dump_file', 'dump_bytes', 'dump_sha256']);

export const isTicket = (text) => typeof text === 'string' && TICKET.test(text);

export function incidentTicket(bytes) {
  let ticket = '';
  for (let i = 0; i < 6; i++) ticket += TICKET_ALPHABET[bytes[i] % TICKET_ALPHABET.length];
  return `IM2-${ticket}`;
}

// Built from the two validated names only, so nothing the client sent beyond them reaches a header.
export function logDownloadName(incident) {
  if (!isTicket(incident.ticket)) return 'iron-man-2-bug-report.log';
  return LOG_FILE.test(incident.log_file) ? `${incident.ticket}-${incident.log_file}` : `${incident.ticket}.log`;
}

const logStem = (logFile) => logFile.slice(0, -'.log'.length);

// A dump of a session is named after its log, with a numeral when the first name was taken.
export const dumpNameMatches = (logFile, dumpFile) => typeof dumpFile === 'string' && LOG_FILE.test(logFile)
  && dumpFile.startsWith(logStem(logFile)) && DUMP_SUFFIX.test(dumpFile.slice(logStem(logFile).length));

export function dumpDownloadName(incident, file) {
  if (!isTicket(incident.ticket)) return 'iron-man-2-crash-report.dmp';
  return typeof file === 'string' && /^iron_man_2_[0-9._a-z]{3,40}\.dmp$/.test(file) ? `${incident.ticket}-${file}` : `${incident.ticket}.dmp`;
}

export const isMinidump = (bytes) => bytes.length >= MINIDUMP_MAGIC.length && MINIDUMP_MAGIC.every((b, i) => bytes[i] === b);

// The header and the stream directory of a minidump, read from its first chunk and its size: not its contents.
export function minidumpIsSound(first, totalBytes) {
  if (!isMinidump(first) || first.length < MINIDUMP_HEADER_BYTES || totalBytes < MINIDUMP_HEADER_BYTES) return false;
  const view = new DataView(first.buffer, first.byteOffset, first.byteLength);
  const streams = view.getUint32(8, true);
  const directory = view.getUint32(12, true);
  if (streams < 1 || streams > MINIDUMP_MOST_STREAMS || directory < MINIDUMP_HEADER_BYTES) return false;
  return directory + streams * MINIDUMP_DIRECTORY_ENTRY_BYTES <= totalBytes;
}

const utf8Bytes = (text) => new TextEncoder().encode(text).length;

// What the launcher's filter leaves in text: line feeds and tabs, no other control characters, no carriage returns.
// eslint-disable-next-line no-control-regex
const HAS_FORBIDDEN = /[\u0000-\u0008\u000b-\u001f\u007f-\u009f]/;
// eslint-disable-next-line no-control-regex
const HAS_CONTROL = /[\u0000-\u001f\u007f-\u009f]/;

class Refusal extends Error {
  constructor(code, detail) {
    super(detail);
    this.code = code;
  }
}

// Fields are stored as received or refused, never rewritten, so the stored report is the one the player previewed.
function text(msg, field, maxChars) {
  const value = msg[field];
  if (typeof value !== 'string' || HAS_CONTROL.test(value) || value !== value.trim()) throw new Refusal('bad_request', field);
  if (Array.from(value).length > maxChars) throw new Refusal('too_large', field);
  return value;
}

function description(msg) {
  const value = msg.description;
  if (typeof value !== 'string' || HAS_FORBIDDEN.test(value) || value.includes('\r')) throw new Refusal('bad_request', 'description');
  const length = Array.from(value.trim()).length;
  if (length < INCIDENT.descriptionMinChars) throw new Refusal('bad_request', 'description too short');
  if (Array.from(value).length > INCIDENT.descriptionChars) throw new Refusal('too_large', 'description');
  return value;
}

function logText(msg) {
  const value = msg.log_text;
  if (typeof value !== 'string') throw new Refusal('bad_request', 'log_text');
  if (utf8Bytes(value) > INCIDENT.logBytes) throw new Refusal('too_large', 'log_text');
  if (HAS_FORBIDDEN.test(value) || value.includes('\r')) throw new Refusal('bad_request', 'log_text');
  if (!value.trim()) throw new Refusal('bad_request', 'empty log');
  return value;
}

function matching(msg, field, pattern) {
  const value = text(msg, field, INCIDENT.metadataChars);
  if (!pattern.test(value)) throw new Refusal('bad_request', field);
  return value;
}

function yesNo(msg, field) {
  if (msg[field] !== 'yes' && msg[field] !== 'no') throw new Refusal('bad_request', field);
  return msg[field];
}

function oneOf(msg, field, choices) {
  if (!choices.includes(msg[field])) throw new Refusal('bad_request', field);
  return msg[field];
}

// A field launchers before report schema 2 do not send: absent is empty, present is checked like any other.
const optional = (read, field) => (msg) => (Object.hasOwn(msg, field) ? read(msg) : '');

const READERS = {
  description,
  launcher_version: (msg) => matching(msg, 'launcher_version', VERSION),
  guest: (msg) => oneOf(msg, 'guest', GUEST_IMAGES),
  title_id: optional((msg) => matching(msg, 'title_id', TITLE_OR_MEDIA_ID), 'title_id'),
  media_id: optional((msg) => matching(msg, 'media_id', TITLE_OR_MEDIA_ID), 'media_id'),
  game_build: optional((msg) => text(msg, 'game_build', INCIDENT.metadataChars), 'game_build'),
  xex_sha256: optional((msg) => (msg.xex_sha256 === '' ? '' : matching(msg, 'xex_sha256', SHA256_HEX)), 'xex_sha256'),
  platform: (msg) => matching(msg, 'platform', PLATFORM),
  operating_system: (msg) => matching(msg, 'operating_system', /./),
  runtime: (msg) => text(msg, 'runtime', INCIDENT.metadataChars),
  log_file: (msg) => matching(msg, 'log_file', LOG_FILE),
  log_clipped: (msg) => yesNo(msg, 'log_clipped'),
  log_text: logText,
};

// The announced crash dump of a report, or null for a report without one. Its name must be the selected log's.
function readDump(msg, logFile) {
  const present = [...DUMP_KEYS].filter((key) => Object.hasOwn(msg, key));
  if (present.length === 0) return null;
  if (present.length !== DUMP_KEYS.size) throw new Refusal('bad_request', 'dump_file, dump_bytes and dump_sha256 go together');
  if (!dumpNameMatches(logFile, msg.dump_file)) throw new Refusal('bad_request', 'dump_file');
  const bytes = msg.dump_bytes;
  if (!Number.isInteger(bytes) || bytes < INCIDENT.dumpMinBytes) throw new Refusal('bad_request', 'dump_bytes');
  if (bytes > INCIDENT.dumpBytes) throw new Refusal('too_large', 'dump_bytes');
  if (typeof msg.dump_sha256 !== 'string' || !SHA256_LOWER.test(msg.dump_sha256)) throw new Refusal('bad_request', 'dump_sha256');
  return { file: msg.dump_file, bytes, sha256: msg.dump_sha256 };
}

// The retry key of a report: a launcher that lost the answer sends the same one again and gets the same report back.
function readRequestId(msg) {
  if (!Object.hasOwn(msg, 'request_id')) return null;
  if (typeof msg.request_id !== 'string' || !REQUEST_ID.test(msg.request_id)) throw new Refusal('bad_request', 'request_id');
  return msg.request_id;
}

// The stored fields of a request, or { code, detail } for the answer. Nothing here trusts a size the client states, and
// a field the page could not have shown is refused rather than dropped.
export function readIncident(msg) {
  for (const key of Object.keys(msg)) {
    if (!ENVELOPE.has(key) && key !== 'request_id' && !DUMP_KEYS.has(key) && !Object.hasOwn(READERS, key)) {
      return { code: 'bad_request', detail: key };
    }
  }
  try {
    const incident = {};
    for (const [field, read] of Object.entries(READERS)) incident[field] = read(msg);
    return { incident, dump: readDump(msg, incident.log_file), requestId: readRequestId(msg) };
  } catch (error) {
    if (error instanceof Refusal) return { code: error.code, detail: error.message };
    throw error;
  }
}

// One report's receipt from a lookup, or null. Nothing here says whether the report exists.
export function readClaim(entry) {
  if (entry === null || typeof entry !== 'object' || Array.isArray(entry)) return null;
  const { ticket, receipt } = entry;
  return isTicket(ticket) && typeof receipt === 'string' && RECEIPT.test(receipt) ? { ticket, receipt } : null;
}

// The claim of an `incident.read` request, or null.
export function readReadClaim(msg) {
  if (Object.keys(msg).some((key) => !ENVELOPE.has(key) && key !== 'ticket' && key !== 'receipt')) return null;
  return readClaim(msg);
}

// The claim of an `incident.dump` or `incident.dump_end` request, or null.
export const readDumpClaim = readReadClaim;

// The claims of an `incident.status` request, or null when it is malformed or too long.
export function readClaims(msg) {
  if (Object.keys(msg).some((key) => !ENVELOPE.has(key) && key !== 'reports')) return null;
  const { reports } = msg;
  if (!Array.isArray(reports) || reports.length > INCIDENT.statusBatch) return null;
  const claims = reports.map(readClaim);
  return claims.includes(null) ? null : claims;
}

// An admin's change: { change } or { detail }. A fixed version exists only on a Fixed report, so a stale one never shows.
// `retest` asks again on a report that already awaits a test.
export function readStatusChange(body) {
  if (body === null || typeof body !== 'object' || Array.isArray(body)) return { detail: 'body' };
  for (const key of Object.keys(body)) if (!STATUS_FIELDS.has(key)) return { detail: key };
  const { status, fixed_version: version = '', player_message: message = '', retest = false } = body;
  if (!INCIDENT_STATUSES.includes(status)) return { detail: 'status' };
  if (typeof retest !== 'boolean' || (retest && status !== AWAITING_TEST)) return { detail: 'retest' };
  if (typeof version !== 'string' || (status === 'fixed' && version && !VERSION.test(version))) return { detail: 'fixed_version' };
  if (typeof message !== 'string' || HAS_FORBIDDEN.test(message) || message.includes('\r')) return { detail: 'player_message' };
  if (Array.from(message).length > INCIDENT.messageChars) return { detail: 'player_message' };
  const change = { status, fixed_version: status === 'fixed' ? version : '', player_message: message.trim() };
  return { change: retest ? { ...change, retest } : change };
}

// { feedback } or { detail }. The revision is checked against the open request by IncidentDesk.answer.
export function readFeedback(msg) {
  if (Object.keys(msg).some((key) => !ENVELOPE.has(key) && !FEEDBACK_FIELDS.has(key))) return { detail: 'fields' };
  const claim = readClaim(msg);
  if (!claim) return { detail: 'receipt' };
  if (!Number.isSafeInteger(msg.revision) || msg.revision <= 0) return { detail: 'revision' };
  if (!TEST_RESULTS.includes(msg.result)) return { detail: 'result' };
  const launcher = msg.launcher_version ?? '';
  if (typeof launcher !== 'string' || (launcher && !VERSION.test(launcher))) return { detail: 'launcher_version' };
  const build = msg.game_build ?? '';
  if (typeof build !== 'string' || HAS_CONTROL.test(build) || build !== build.trim() || Array.from(build).length > INCIDENT.metadataChars) {
    return { detail: 'game_build' };
  }
  return { feedback: { claim, revision: msg.revision, result: msg.result, launcher_version: launcher, game_build: build } };
}

// An answer belongs to the status time it was given for, so a newer request reads as pending and the old answer stays stored.
const feedbackOf = (row) => {
  if (row.status !== AWAITING_TEST) return '';
  return row.feedback_revision === row.status_ms ? row.feedback : 'pending';
};

const feedbackDetails = (row) => {
  const answer = feedbackOf(row);
  if (answer !== 'fixed' && answer !== 'not_fixed') return {};
  return {
    player_feedback_at: row.feedback_ms,
    player_feedback_launcher_version: row.feedback_launcher_version,
    player_feedback_game_build: row.feedback_game_build,
  };
};

const statusOf = (row) => ({
  status: row.status,
  status_updated_at: row.status_ms,
  fixed_version: row.fixed_version,
  player_message: row.player_message,
  message_updated_at: row.player_message ? row.message_ms || row.status_ms : 0,
  player_feedback: feedbackOf(row),
  ...feedbackDetails(row),
});

const LIST_COLUMNS = `incidents.ticket AS ticket, ms, launcher_version, guest, platform, operating_system, runtime, game_build,
  log_file, substr(description, 1, ${INCIDENT.previewChars}) AS preview, COALESCE(t.status, 'new') AS status,
  COALESCE(t.status_ms, ms) AS status_updated_at,
  CASE WHEN t.status = '${AWAITING_TEST}' THEN CASE WHEN t.feedback_revision = t.status_ms THEN t.feedback ELSE 'pending' END
  ELSE '' END AS player_feedback, session_end,
  COALESCE((SELECT CASE complete WHEN 1 THEN 'stored' ELSE 'uploading' END FROM incident_dumps d
    WHERE d.ticket = incidents.ticket), 'none') AS dump_status`;

const INCIDENT_COLUMNS = [
  ['title_id', `TEXT NOT NULL DEFAULT ''`],
  ['media_id', `TEXT NOT NULL DEFAULT ''`],
  ['game_build', `TEXT NOT NULL DEFAULT ''`],
  ['xex_sha256', `TEXT NOT NULL DEFAULT ''`],
  ['session_end', `TEXT NOT NULL DEFAULT ''`],
];

const TRACKING_COLUMNS = [
  ['feedback', `TEXT NOT NULL DEFAULT 'pending'`],
  ['feedback_revision', 'INTEGER NOT NULL DEFAULT 0'],
  ['feedback_ms', 'INTEGER NOT NULL DEFAULT 0'],
  ['feedback_launcher_version', `TEXT NOT NULL DEFAULT ''`],
  ['feedback_game_build', `TEXT NOT NULL DEFAULT ''`],
  ['message_ms', 'INTEGER NOT NULL DEFAULT 0'],
  ['request_hash', `TEXT NOT NULL DEFAULT ''`],
  ['payload_hash', `TEXT NOT NULL DEFAULT ''`],
];

const DUMP_COLUMNS = [['sha256', `TEXT NOT NULL DEFAULT ''`]];

// Columns an older store lacks are added; nothing is dropped or rewritten.
function addMissingColumns(sql, table, columns) {
  const have = new Set(sql.all(`PRAGMA table_info(${table})`).map((c) => c.name));
  for (const [column, type] of columns) {
    if (!have.has(column)) sql.run(`ALTER TABLE ${table} ADD COLUMN ${column} ${type}`);
  }
}

// The report store. `sql` is { all, get, run, transaction } as in the Hub's host.
export class IncidentDesk {
  constructor(sql, salt) {
    this.sql = sql;
    this.salt = salt;
    sql.run(`CREATE TABLE IF NOT EXISTS incidents (ticket TEXT PRIMARY KEY, ms INTEGER NOT NULL,
      launcher_version TEXT NOT NULL, guest TEXT NOT NULL, platform TEXT NOT NULL, operating_system TEXT NOT NULL,
      runtime TEXT NOT NULL, description TEXT NOT NULL, log_file TEXT NOT NULL, log_clipped TEXT NOT NULL,
      log_text TEXT NOT NULL)`);
    sql.run(`CREATE TABLE IF NOT EXISTS incident_quota (account_key TEXT NOT NULL, address_key TEXT NOT NULL,
      ms INTEGER NOT NULL)`);
    sql.run(`CREATE TABLE IF NOT EXISTS incident_tracking (ticket TEXT PRIMARY KEY, receipt_hash TEXT NOT NULL,
      submitted_ms INTEGER NOT NULL, status TEXT NOT NULL, status_ms INTEGER NOT NULL, fixed_version TEXT NOT NULL,
      player_message TEXT NOT NULL)`);
    sql.run(`CREATE TABLE IF NOT EXISTS incident_dumps (ticket TEXT PRIMARY KEY, file TEXT NOT NULL, bytes INTEGER NOT NULL,
      complete INTEGER NOT NULL, ms INTEGER NOT NULL)`);
    sql.run(`CREATE TABLE IF NOT EXISTS incident_dump_chunks (ticket TEXT NOT NULL, pos INTEGER NOT NULL, data BLOB NOT NULL,
      PRIMARY KEY (ticket, pos))`);
    addMissingColumns(sql, 'incidents', INCIDENT_COLUMNS);
    addMissingColumns(sql, 'incident_tracking', TRACKING_COLUMNS);
    addMissingColumns(sql, 'incident_dumps', DUMP_COLUMNS);
    for (const row of sql.all("SELECT ticket, log_text FROM incidents WHERE session_end = ''")) {
      sql.run('UPDATE incidents SET session_end = ? WHERE ticket = ?', sessionEndOf(row.log_text).session_end, row.ticket);
    }
    sql.run('CREATE INDEX IF NOT EXISTS incident_tracking_request ON incident_tracking (request_hash)');
  }

  key(kind, value) {
    return sha256Hex(`${this.salt}|${kind}|${value}`).slice(0, 32);
  }

  // The key of INCIDENT_LIMITED that refuses a report now, or null. The windows roll: a report leaves them one hour and
  // one day after it was accepted. The account comes first, shortest window first, because that is the one to wait for.
  refusal(account, address, now) {
    this.sql.run('DELETE FROM incident_quota WHERE ms <= ?', now - DAY_MS);
    const accountKey = this.key('account', account);
    const used = this.sql.get(`SELECT COUNT(*) AS everyone, COALESCE(SUM(account_key = ?), 0) AS account_day,
      COALESCE(SUM(account_key = ? AND ms > ?), 0) AS account_hour, COALESCE(SUM(address_key = ?), 0) AS address
      FROM incident_quota`, accountKey, accountKey, now - HOUR_MS, this.key('address', address));
    if (used.account_hour >= INCIDENT.perAccountPerHour) return 'incident_hourly_limit';
    if (used.account_day >= INCIDENT.perAccountPerDay) return 'incident_daily_limit';
    if (used.everyone >= INCIDENT.perDay || used.address >= INCIDENT.perAddressPerDay) return 'limit';
    return null;
  }

  file(incident, ticket, account, address, now, dump = null) {
    this.sql.run(`INSERT INTO incidents (ticket, ms, launcher_version, guest, platform, operating_system, runtime,
      description, log_file, log_clipped, log_text, title_id, media_id, game_build, xex_sha256, session_end)
      VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`, ticket, now,
    incident.launcher_version, incident.guest, incident.platform, incident.operating_system, incident.runtime,
    incident.description, incident.log_file, incident.log_clipped, incident.log_text, incident.title_id, incident.media_id,
    incident.game_build, incident.xex_sha256, sessionEndOf(incident.log_text).session_end);
    this.sql.run('INSERT INTO incident_quota (account_key, address_key, ms) VALUES (?, ?, ?)', this.key('account', account),
      this.key('address', address), now);
    if (dump) {
      this.sql.run('INSERT INTO incident_dumps (ticket, file, bytes, complete, ms, sha256) VALUES (?, ?, ?, 0, ?, ?)', ticket, dump.file,
        dump.bytes, now, dump.sha256);
    }
    this.sweep(now);
  }

  // Each kind of data keeps to its own limit: the newest reports with their logs, a status for longer than its log, only
  // the newest finished dumps, an upload nobody finished for a day, and no chunk without its upload. Nothing here touches
  // a report that is still within its limit.
  sweep(now) {
    this.sql.run(`DELETE FROM incidents WHERE rowid IN
      (SELECT rowid FROM incidents ORDER BY ms DESC, rowid DESC LIMIT -1 OFFSET ?)`, INCIDENT.kept);
    this.sql.run(`DELETE FROM incident_tracking WHERE rowid IN
      (SELECT rowid FROM incident_tracking ORDER BY submitted_ms DESC, rowid DESC LIMIT -1 OFFSET ?)`, INCIDENT.statusKept);
    this.sql.run('DELETE FROM incident_quota WHERE ms <= ?', now - DAY_MS);
    this.sql.run("UPDATE incident_tracking SET request_hash = '' WHERE request_hash != '' AND submitted_ms <= ?", now - INCIDENT.requestKeyMs);
    this.sql.run('DELETE FROM incident_dumps WHERE complete = 0 AND ms <= ?', now - INCIDENT.dumpPendingMs);
    this.sql.run('DELETE FROM incident_dumps WHERE ticket NOT IN (SELECT ticket FROM incidents)');
    this.sql.run(`DELETE FROM incident_dumps WHERE rowid IN
      (SELECT rowid FROM incident_dumps WHERE complete = 1 ORDER BY ms DESC, rowid DESC LIMIT -1 OFFSET ?)`, INCIDENT.dumpsKept);
    this.sql.run('DELETE FROM incident_dump_chunks WHERE ticket NOT IN (SELECT ticket FROM incident_dumps)');
  }

  // When an upload that is still open will have to go, or null.
  nextSweepAt() {
    const oldest = this.sql.get('SELECT MIN(ms) AS ms FROM incident_dumps WHERE complete = 0');
    return oldest?.ms ? oldest.ms + INCIDENT.dumpPendingMs + 1000 : null;
  }

  dump(ticket) {
    return this.sql.get('SELECT * FROM incident_dumps WHERE ticket = ?', ticket) ?? null;
  }

  dumpStored(ticket) {
    return this.sql.get('SELECT COALESCE(MAX(pos + LENGTH(data)), 0) AS n FROM incident_dump_chunks WHERE ticket = ?', ticket).n;
  }

  // A chunk goes at the end of what is stored, of an upload that is still open; a second writer to the same place fails on
  // the key. False when the report or its upload is gone, as it is after an administrator deleted the report.
  appendDump(ticket, pos, bytes) {
    const dump = this.dump(ticket);
    if (!dump || dump.complete || !this.sql.get('SELECT 1 AS x FROM incidents WHERE ticket = ?', ticket)) return false;
    this.sql.run('INSERT INTO incident_dump_chunks (ticket, pos, data) VALUES (?, ?, ?)', ticket, pos, bytes);
    return true;
  }

  // The stored bytes in order, or null when they do not add up to the announced size.
  dumpBytes(ticket, dump) {
    const out = new Uint8Array(dump.bytes);
    let at = 0;
    for (const chunk of this.sql.all('SELECT pos, data FROM incident_dump_chunks WHERE ticket = ? ORDER BY pos', ticket)) {
      const data = new Uint8Array(chunk.data);
      if (chunk.pos !== at || at + data.length > dump.bytes) return null;
      out.set(data, at);
      at += data.length;
    }
    return at === dump.bytes ? out : null;
  }

  // 'ok' for a finished upload, else why not. Complete means: the announced number of bytes, in order, that begin like a
  // sound minidump and hash to what the launcher announced. A dump that fails any of it is never offered for download.
  completeDump(ticket) {
    const dump = this.dump(ticket);
    if (!dump) return 'not_found';
    if (dump.complete) return 'ok';
    if (this.dumpStored(ticket) !== dump.bytes) return 'dump_incomplete';
    const content = this.dumpBytes(ticket, dump);
    if (!content) return 'dump_incomplete';
    if (!minidumpIsSound(content, dump.bytes)) return 'not_minidump';
    if (dump.sha256 && toHex(sha256(content)) !== dump.sha256) return 'dump_corrupt';
    this.sql.run('UPDATE incident_dumps SET complete = 1 WHERE ticket = ?', ticket);
    return 'ok';
  }

  // Starts an upload again from its first byte.
  resetDump(ticket) {
    this.sql.run('DELETE FROM incident_dump_chunks WHERE ticket = ?', ticket);
  }

  // The stored bytes of a finished upload, or null.
  dumpContent(ticket) {
    const dump = this.dump(ticket);
    return dump?.complete ? this.dumpBytes(ticket, dump) : null;
  }

  dumpSummary(ticket) {
    const dump = this.dump(ticket);
    return { dump_status: dump ? (dump.complete ? 'stored' : 'uploading') : 'none', dump_file: dump?.file ?? '', dump_bytes: dump?.bytes ?? 0 };
  }

  receiptHash(receipt) {
    return sha256Hex(`${this.salt}|receipt|${receipt}`);
  }

  // The receipt of a report filed under a retry key is derived from it, so a lost answer can be given again without the
  // receipt ever being stored.
  receiptFor(requestId) {
    return hmacSha256Hex(this.salt, `receipt-for-request:${requestId}`);
  }

  requestHash(requestId) {
    return sha256Hex(`${this.salt}|request|${requestId}`);
  }

  payloadHash(incident, dump) {
    return sha256Hex(JSON.stringify([incident, dump]));
  }

  // A report filed before under this key: { ticket, submitted_ms, payload_hash } or null.
  filedUnder(requestId) {
    return this.sql.get(`SELECT ticket, submitted_ms, payload_hash FROM incident_tracking WHERE request_hash = ?
      AND EXISTS (SELECT 1 FROM incidents WHERE incidents.ticket = incident_tracking.ticket)`, this.requestHash(requestId)) ?? null;
  }

  // A status outlives the log it came with, so its table has a longer limit of its own.
  track(ticket, receipt, now, requestId = null, payload = '') {
    this.sql.run(`INSERT INTO incident_tracking (ticket, receipt_hash, submitted_ms, status, status_ms, fixed_version, player_message,
      request_hash, payload_hash) VALUES (?, ?, ?, 'new', ?, '', '', ?, ?)`, ticket, this.receiptHash(receipt), now, now,
    requestId ? this.requestHash(requestId) : '', payload);
  }

  // Every claim costs the same hash, so a wrong receipt and an unknown ticket cannot be told apart. A report from before
  // receipts has an empty hash, which no digest matches.
  claimed({ ticket, receipt }) {
    const hash = this.receiptHash(receipt);
    const row = this.sql.get('SELECT * FROM incident_tracking WHERE ticket = ?', ticket);
    return row && digestsMatch(row.receipt_hash, hash) ? row : null;
  }

  // What the launcher may know of the claimed reports; a claim that fails is left out. `failed` counts those.
  statuses(claims) {
    let failed = 0;
    const rows = [];
    for (const claim of claims) {
      const row = this.claimed(claim);
      if (row) rows.push(row);
      else failed += 1;
    }
    return { failed, reports: rows.map((row) => this.statusEntry(row)) };
  }

  statusEntry(row) {
    return {
      ticket: row.ticket,
      status: row.status,
      status_updated_at: row.status_ms,
      ...(row.fixed_version ? { fixed_version: row.fixed_version } : {}),
      ...(row.player_message ? { player_message: row.player_message, message_updated_at: row.message_ms || row.status_ms } : {}),
      ...this.testState(row),
    };
  }

  testState(row) {
    if (row.status !== AWAITING_TEST) return {};
    const feedback = feedbackOf(row);
    return { test_feedback: feedback, ...(feedback === 'pending' ? {} : { test_feedback_at: row.feedback_ms }) };
  }

  // The first answer to a request is final: the same answer again changes nothing, another one is refused.
  answer({ claim, revision, result, launcher_version: launcher, game_build: build }, now) {
    const row = this.claimed(claim);
    if (!row) return { code: 'not_found' };
    if (row.status !== AWAITING_TEST || row.status_ms !== revision) return { code: 'stale_request' };
    const given = feedbackOf(row);
    if (given !== result) {
      if (given !== 'pending') return { code: 'already_answered' };
      this.sql.run(`UPDATE incident_tracking SET feedback = ?, feedback_revision = ?, feedback_ms = ?, feedback_launcher_version = ?,
        feedback_game_build = ? WHERE ticket = ?`, result, revision, now, launcher, build, row.ticket);
    }
    const stored = this.sql.get('SELECT * FROM incident_tracking WHERE ticket = ?', row.ticket);
    return { state: { ticket: row.ticket, revision, ...this.testState(stored) } };
  }

  // The stored report for its owner, or null once its log is gone.
  report(claim) {
    const row = this.claimed(claim);
    const stored = row && this.get(row.ticket);
    if (!stored) return null;
    const { ms, session_end: _end, ...report } = stored;
    return { ...report, submitted_at: ms };
  }

  status(ticket) {
    const row = this.sql.get('SELECT * FROM incident_tracking WHERE ticket = ?', ticket);
    if (row) return statusOf(row);
    const stored = this.sql.get('SELECT ms FROM incidents WHERE ticket = ?', ticket);
    return stored
      ? { status: 'new', status_updated_at: stored.ms, fixed_version: '', player_message: '', message_updated_at: 0, player_feedback: '' }
      : null;
  }

  // The status after the change, or null for an unknown report. A save that changes nothing keeps its time, unless the
  // administrator asked for the test again.
  setStatus(ticket, change, now) {
    const current = this.status(ticket);
    if (!current) return null;
    const { retest = false, ...fields } = change;
    if (!retest && Object.keys(fields).every((field) => current[field] === fields[field])) return current;
    const submitted = this.sql.get('SELECT ms FROM incidents WHERE ticket = ?', ticket)?.ms ?? current.status_updated_at;
    // A test request is told apart by its time, so one saved in the same millisecond as the previous change still gets its own.
    const changedAt = fields.status === AWAITING_TEST ? Math.max(now, current.status_updated_at + 1) : now;
    const messageAt = fields.player_message === current.player_message ? current.message_updated_at : (fields.player_message ? changedAt : 0);
    this.sql.run(`INSERT INTO incident_tracking (ticket, receipt_hash, submitted_ms, status, status_ms, fixed_version, player_message,
      message_ms) VALUES (?, '', ?, ?, ?, ?, ?, ?) ON CONFLICT(ticket) DO UPDATE SET status = excluded.status,
      status_ms = excluded.status_ms, fixed_version = excluded.fixed_version, player_message = excluded.player_message,
      message_ms = excluded.message_ms`, ticket, submitted, fields.status, changedAt, fields.fixed_version, fields.player_message,
    messageAt);
    return this.status(ticket);
  }

  // The whole report: its fields and log, the status and receipt hash that let its owner look it up, its feedback and its
  // dump with every chunk, finished or not. False when nothing was stored under the ticket.
  remove(ticket) {
    return this.sql.transaction(() => {
      const existed = this.taken(ticket);
      this.sql.run('DELETE FROM incidents WHERE ticket = ?', ticket);
      this.sql.run('DELETE FROM incident_tracking WHERE ticket = ?', ticket);
      this.sql.run('DELETE FROM incident_dumps WHERE ticket = ?', ticket);
      this.sql.run('DELETE FROM incident_dump_chunks WHERE ticket = ?', ticket);
      return existed;
    });
  }

  taken(ticket) {
    return Boolean(this.sql.get(`SELECT 1 AS x FROM incidents WHERE ticket = ?
      UNION ALL SELECT 1 AS x FROM incident_tracking WHERE ticket = ?`, ticket, ticket));
  }

  // The newest `limit` reports from `offset`, with the real counts of the whole store.
  list({ limit = INCIDENT.listMost, offset = 0 } = {}) {
    const counts = this.counts();
    return {
      incidents: this.sql.all(`SELECT ${LIST_COLUMNS} FROM incidents LEFT JOIN incident_tracking t ON t.ticket = incidents.ticket
        ORDER BY ms DESC, incidents.rowid DESC LIMIT ? OFFSET ?`, limit, offset),
      kept: INCIDENT.kept,
      total: counts.total,
      counts: counts.by_status,
      awaiting_response: counts.awaiting_response,
      by_session_end: counts.by_session_end,
    };
  }

  counts() {
    const total = this.sql.get('SELECT COUNT(*) AS n FROM incidents').n;
    const byStatus = Object.fromEntries(INCIDENT_STATUSES.map((status) => [status, 0]));
    for (const row of this.sql.all(`SELECT COALESCE(t.status, 'new') AS status, COUNT(*) AS n FROM incidents
      LEFT JOIN incident_tracking t ON t.ticket = incidents.ticket GROUP BY 1`)) {
      if (Object.hasOwn(byStatus, row.status)) byStatus[row.status] = row.n;
    }
    const awaiting = this.sql.get(`SELECT COUNT(*) AS n FROM incidents JOIN incident_tracking t ON t.ticket = incidents.ticket
      WHERE t.status = '${AWAITING_TEST}' AND t.feedback_revision != t.status_ms`).n;
    const bySessionEnd = Object.fromEntries(SESSION_ENDS.map((end) => [end, 0]));
    for (const row of this.sql.all('SELECT session_end, COUNT(*) AS n FROM incidents GROUP BY 1')) {
      if (Object.hasOwn(bySessionEnd, row.session_end)) bySessionEnd[row.session_end] = row.n;
    }
    return { total, by_status: byStatus, awaiting_response: awaiting, by_session_end: bySessionEnd };
  }

  get(ticket) {
    return this.sql.get('SELECT * FROM incidents WHERE ticket = ?', ticket) ?? null;
  }
}
