import { sha256 } from './sha256.js';

const CSS = String.raw`:root {
  color-scheme: light;
  --surface-0: #f3f3f1;
  --surface-1: #fcfcfb;
  --border: #dcdbd6;
  --grid: #e7e6e2;
  --text-primary: #0b0b0b;
  --text-secondary: #52514e;
  --text-muted: #6d6c67;
  --accent: #2a78d6;
  --series-1: #2a78d6;
  --series-2: #eb6834;
  --series-3: #1baf7a;
  --error: #b42318;
}
@media (prefers-color-scheme: dark) {
  :root:where(:not([data-theme="light"])) {
    color-scheme: dark;
    --surface-0: #111110;
    --surface-1: #1a1a19;
    --border: #34332f;
    --grid: #2a2a27;
    --text-primary: #f0efec;
    --text-secondary: #c3c2b7;
    --text-muted: #9a998f;
    --accent: #3987e5;
    --series-1: #3987e5;
    --series-2: #d95926;
    --series-3: #199e70;
    --error: #f97066;
  }
}
:root[data-theme="dark"] {
  color-scheme: dark;
  --surface-0: #111110;
  --surface-1: #1a1a19;
  --border: #34332f;
  --grid: #2a2a27;
  --text-primary: #f0efec;
  --text-secondary: #c3c2b7;
  --text-muted: #9a998f;
  --accent: #3987e5;
  --series-1: #3987e5;
  --series-2: #d95926;
  --series-3: #199e70;
  --error: #f97066;
}
* { box-sizing: border-box; }
html { -webkit-text-size-adjust: 100%; }
body {
  margin: 0;
  background: var(--surface-0);
  color: var(--text-primary);
  font: 15px/1.45 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
}
.top, main { max-width: 1120px; margin: 0 auto; padding: 0 16px; }
.top { padding-top: 24px; }
h1 { font-size: 22px; margin: 0 0 4px; }
h2 { font-size: 15px; margin: 0 0 8px; }
h2.section { font-size: 17px; margin: 24px 0 10px; }
.up { color: var(--series-3); }
.down { color: var(--error); }
.muted { color: var(--text-muted); margin: 0 0 12px; font-size: 13px; }
.panel {
  background: var(--surface-1);
  border: 1px solid var(--border);
  border-radius: 10px;
  padding: 16px;
  margin: 0 0 16px;
  min-width: 0;
}
.login { max-width: 420px; display: grid; gap: 10px; }
.check { display: flex; gap: 8px; align-items: center; color: var(--text-secondary); }
input[type="password"], select {
  font: inherit;
  padding: 8px 10px;
  border: 1px solid var(--border);
  border-radius: 6px;
  background: var(--surface-0);
  color: var(--text-primary);
  width: 100%;
}
select { width: auto; }
button {
  font: inherit;
  padding: 8px 14px;
  border-radius: 6px;
  border: 1px solid var(--accent);
  background: var(--accent);
  color: #fff;
  cursor: pointer;
}
button.quiet { background: transparent; color: var(--text-secondary); border-color: var(--border); }
.error { color: var(--error); margin: 0; min-height: 1.2em; }
.toolbar { display: flex; flex-wrap: wrap; gap: 10px; align-items: center; margin: 0 0 16px; }
.toolbar #status { flex: 1; margin: 0; }
.cards { display: grid; grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); gap: 12px; margin: 0 0 8px; }
.card {
  background: var(--surface-1);
  border: 1px solid var(--border);
  border-radius: 10px;
  padding: 14px 16px;
  display: flex;
  flex-direction: column;
}
.card[data-help] { cursor: help; }
.card[data-help]:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
.card .label { color: var(--text-secondary); font-size: 13px; }
.card .value { font-size: 30px; font-weight: 600; font-variant-numeric: tabular-nums; }
.grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(280px, 1fr)); gap: 16px; }
.grid .panel { margin: 0 0 16px; }
.chart svg { display: block; width: 100%; height: auto; }
.chart .axis { fill: var(--text-muted); font-size: 11px; }
.chart .gridline { stroke: var(--grid); stroke-width: 1; }
.chart .baseline { stroke: var(--border); stroke-width: 1; }
.chart .line { fill: none; stroke-width: 2; stroke-linejoin: round; }
.chart .s1 { stroke: var(--series-1); }
.chart .s2 { stroke: var(--series-2); }
.chart .s3 { stroke: var(--series-3); }
.chart .bar { fill: var(--series-1); }
.chart .bar:hover { opacity: 0.8; }
.chart .value-label { fill: var(--text-secondary); font-size: 10px; font-variant-numeric: tabular-nums; }
.chart .cursor { stroke: var(--text-muted); stroke-width: 1; }
.chart .hit { fill: transparent; }
.legend { display: flex; flex-wrap: wrap; gap: 14px; margin: 0 0 8px; color: var(--text-secondary); font-size: 13px; }
.legend i { display: inline-block; width: 14px; height: 3px; border-radius: 2px; margin-right: 6px; vertical-align: middle; }
.legend .k1 { background: var(--series-1); }
.legend .k2 { background: var(--series-2); }
.legend .k3 { background: var(--series-3); }
.dist h3 { font-size: 12px; font-weight: 600; color: var(--text-secondary); margin: 10px 0 6px; text-transform: uppercase; letter-spacing: .04em; }
.row { display: grid; grid-template-columns: minmax(0, 9em) 1fr auto; gap: 8px; align-items: center; margin: 4px 0; font-size: 13px; }
.row .name { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--text-primary); }
.row .track { height: 8px; border-radius: 4px; background: var(--grid); overflow: hidden; }
.row .fill { display: block; height: 100%; border-radius: 4px; background: var(--series-1); }
.row .count { font-variant-numeric: tabular-nums; color: var(--text-secondary); }
.empty { color: var(--text-muted); font-size: 13px; margin: 4px 0; }
.scroll { overflow-x: auto; }
table { border-collapse: collapse; width: 100%; font-size: 13px; font-variant-numeric: tabular-nums; }
th, td { padding: 6px 8px; text-align: right; border-bottom: 1px solid var(--grid); white-space: nowrap; }
th:first-child, td:first-child { text-align: left; }
th { color: var(--text-secondary); font-weight: 600; }
details summary { cursor: pointer; font-weight: 600; }
.notes ul { margin: 0; padding-left: 18px; color: var(--text-secondary); font-size: 13px; }
.notes li { margin: 4px 0; }
.tabs { display: flex; flex-wrap: wrap; gap: 6px; align-items: center; margin: 0 0 16px; border-bottom: 1px solid var(--border); }
.tabs button[role="tab"] { border: 0; border-bottom: 3px solid transparent; border-radius: 0; background: transparent; color: var(--text-secondary); padding: 8px 14px; cursor: pointer; }
.tabs button[role="tab"]:hover { color: var(--text-primary); }
.tabs button[role="tab"][aria-selected="true"] { color: var(--text-primary); border-bottom-color: var(--accent); font-weight: 600; }
.tabs .quiet { margin-left: auto; margin-bottom: 4px; }
.bug-list { max-height: 340px; overflow-y: auto; }
.bug-list table { min-width: 1080px; }
#bug-list td.bug-summary { max-width: 340px; overflow: hidden; text-overflow: ellipsis; text-align: left; }
.ticket { border: 0; background: transparent; color: var(--accent); padding: 0; font: inherit; text-decoration: underline; }
.bug-detail { margin-top: 16px; }
.bug-header { margin-bottom: 20px; }
.bug-header h2 { margin: 0; flex: 1; }
.bug-close { margin-left: auto; }
.bug-text { white-space: pre-wrap; overflow-wrap: anywhere; margin: 0 0 24px; }
.bug-facts { display: grid; grid-template-columns: max-content 1fr; gap: 4px 12px; margin: 0 0 24px; font-size: 13px; }
.bug-facts dt { color: var(--text-secondary); }
.bug-facts dd { margin: 0; overflow-wrap: anywhere; }
.bug-status-form { margin: 0 0 24px; }
.bug-status-form > .muted { margin: 4px 0 12px; }
.bug-status-form .toolbar { margin: 12px 0 0; }
.bug-status-field { display: flex; flex-direction: column; gap: 4px; margin: 0 0 12px; }
.bug-status-field[hidden] { display: none; }
.bug-status-field input { max-width: 200px; }
.bug-status-field textarea { max-width: 640px; font: inherit; }
.bug-status-form input, .bug-status-form textarea { padding: 8px 10px; border: 1px solid var(--border); border-radius: 6px; background: var(--surface-0); color: var(--text-primary); }
.bug-log { max-height: 480px; overflow: auto; margin: 0; padding: 10px; background: var(--surface-0); border: 1px solid var(--border); border-radius: 6px; font: 12px/1.45 ui-monospace, SFMono-Regular, Consolas, monospace; white-space: pre; }
.bug-snapshot { margin-bottom: 8px; }
.bug-diagnostics { max-height: 240px; overflow: auto; margin: 0 0 24px; padding: 10px; background: var(--surface-0); border: 1px solid var(--border); border-radius: 6px; font: 12px/1.45 ui-monospace, SFMono-Regular, Consolas, monospace; white-space: pre-wrap; overflow-wrap: anywhere; }
.bug-confirm { margin: 0 0 16px; padding: 12px; border: 1px solid var(--error); border-radius: 6px; }
.bug-confirm[hidden] { display: none; }
.bug-confirm p { margin: 0 0 8px; }
button.danger { background: var(--error); border-color: var(--error); }
.tip {
  position: fixed;
  pointer-events: none;
  background: var(--surface-1);
  color: var(--text-primary);
  border: 1px solid var(--border);
  border-radius: 6px;
  padding: 6px 8px;
  font-size: 12px;
  box-shadow: 0 2px 8px rgba(0, 0, 0, .15);
  z-index: 10;
  white-space: nowrap;
}
`;

const HEAD = String.raw`<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="referrer" content="no-referrer">
<meta name="robots" content="noindex, nofollow">
<title>Iron Man 2 Bug Reports</title>
`;

const BODY = String.raw`</head>
<body>
<header class="top">
  <h1>Iron Man 2 Recompiled &middot; Bug Reports</h1>
</header>
<main>
  <form id="login" class="panel login" autocomplete="off">
    <label for="token">Dashboard token</label>
    <input id="token" type="password" autocomplete="off" spellcheck="false" required>
    <label class="check"><input id="remember" type="checkbox"> Keep for this tab</label>
    <button type="submit">Open dashboard</button>
    <p id="login-error" class="error" role="alert"></p>
  </form>
  <section id="dash" hidden>
    <div class="toolbar"><button id="signout" type="button" class="quiet">Sign out</button></div>
    <div class="panel">
      <p class="muted">Reports players sent from the launcher, newest first. The log of a report is stored as the player previewed it and is shown and downloaded exactly as stored. No account or address is kept with a report, and the newest 500 are kept.</p>
      <div class="toolbar">
        <label for="bug-version">Port version</label>
        <select id="bug-version"></select>
        <label for="bug-build">Game image</label>
        <select id="bug-build"></select>
        <label for="bug-status-filter">Status</label>
        <select id="bug-status-filter">
            <option value="">All statuses</option>
            <option value="new">New</option>
            <option value="investigating">Investigating</option>
            <option value="awaiting_player_test">Awaiting player test</option>
            <option value="fixed">Fixed</option>
            <option value="cannot_reproduce">Cannot reproduce</option>
            <option value="duplicate">Duplicate</option>
            <option value="not_a_bug">Not a bug</option>
            <option value="closed">Closed</option>
        </select>
        <label for="bug-feedback-filter">Player feedback</label>
        <select id="bug-feedback-filter">
            <option value="">Any feedback</option>
            <option value="pending">Awaiting response</option>
            <option value="fixed">Player confirmed fixed</option>
            <option value="not_fixed">Still happening</option>
        </select>
        <button id="bug-refresh" type="button">Refresh reports</button>
        <span id="bug-new" class="muted" role="status"></span>
        <span id="bug-count" class="muted" role="status"></span>
      </div>
      <p id="bug-empty" class="empty" hidden>No bug reports yet.</p>
      <div id="bug-list-wrap" class="scroll bug-list"><table id="bug-list"></table></div>
      <div class="toolbar"><button id="bug-more" type="button" class="quiet" hidden>Load more reports</button></div>
    </div>
    <div id="bug-detail" class="panel bug-detail" hidden>
      <div class="toolbar bug-header">
        <h2 id="bug-title"></h2>
        <button id="bug-download" type="button">Download log</button>
        <button id="bug-dump" type="button" hidden>Download crash dump</button>
        <button id="bug-copy" type="button" class="quiet">Copy log</button>
        <button id="bug-delete" type="button" class="quiet">Delete report</button>
        <span id="bug-note" class="muted" role="status"></span>
        <button id="bug-close" type="button" class="quiet bug-close">Close report</button>
      </div>
      <div id="bug-delete-confirm" class="bug-confirm" role="alertdialog" aria-labelledby="bug-delete-text" hidden>
        <p id="bug-delete-text">Delete this report for good? Its log, status, player feedback and crash dump are removed together. The player can no longer look it up.</p>
        <button id="bug-delete-yes" type="button" class="danger">Delete report</button>
        <button id="bug-delete-no" type="button" class="quiet">Keep it</button>
      </div>
      <p id="bug-text" class="bug-text"></p>
      <dl id="bug-facts" class="bug-facts"></dl>
      <div id="bug-diagnostics-wrap" hidden>
        <h3>Build diagnostics</h3>
        <p class="muted">Sent by a launcher that could not identify the game build. Lines are shown as stored.</p>
        <pre id="bug-diagnostics" class="bug-diagnostics" tabindex="0"></pre>
      </div>
      <h3>Report status</h3>
      <div class="bug-status-form">
        <label for="bug-status">Status</label>
        <select id="bug-status">
            <option value="new">New</option>
            <option value="investigating">Investigating</option>
            <option value="awaiting_player_test">Awaiting player test</option>
            <option value="fixed">Fixed</option>
            <option value="cannot_reproduce">Cannot reproduce</option>
            <option value="duplicate">Duplicate</option>
            <option value="not_a_bug">Not a bug</option>
            <option value="closed">Closed</option>
        </select>
        <p id="bug-status-meaning" class="muted"></p>
        <p id="bug-feedback" class="muted" role="status"></p>
        <div id="bug-fixed-field" class="bug-status-field" hidden>
          <label for="bug-fixed">Fixed in version</label>
          <input id="bug-fixed" type="text" maxlength="32" autocomplete="off" placeholder="0.1.1">
        </div>
        <div class="bug-status-field">
          <label for="bug-message">Message to player</label>
          <textarea id="bug-message" rows="3" maxlength="500"></textarea>
        </div>
        <div class="toolbar">
          <button id="bug-status-save" type="button">Save status</button>
          <button id="bug-retest" type="button" class="quiet" hidden>Ask for a new test</button>
          <span id="bug-status-note" class="muted" role="status"></span>
        </div>
      </div>
      <h3 id="bug-log-name"></h3>
      <p class="muted bug-snapshot">This is the sanitized log snapshot captured when the report was sent.</p>
      <pre id="bug-log" class="bug-log" tabindex="0"></pre>
    </div>
  </section>
</main>
`;

const JS = String.raw`(function () {
  'use strict';
  var KEY = 'iron-man-2-admin-token';
  var ZONE = 'America/Sao_Paulo';
  var token = '';
  var timer = null;
  var $ = function (id) { return document.getElementById(id); };
  var stampLabel = new Intl.DateTimeFormat('en-GB', { timeZone: ZONE, day: 'numeric', month: 'short', year: 'numeric', hour: '2-digit', minute: '2-digit' });
  function storedToken() {
    try { return sessionStorage.getItem(KEY) || ''; } catch (e) { return ''; }
  }
  function storeToken(value) {
    try { if (value) sessionStorage.setItem(KEY, value); else sessionStorage.removeItem(KEY); } catch (e) { /* storage blocked */ }
  }

  function el(tag, cls, text) {
    var node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined) node.textContent = text;
    return node;
  }
  function clear(node) { while (node.firstChild) node.removeChild(node.firstChild); }
  function fmt(n) { return Number(n || 0).toLocaleString('en-US'); }
  function AuthError() {}

  function api(path, init) {
    var options = { cache: 'no-store', credentials: 'omit' };
    if (init) {
      for (var key in init) options[key] = init[key];
    }
    options.headers = Object.assign({ Authorization: 'Bearer ' + token }, (init && init.headers) || {},
      init && init.body !== undefined ? { 'Content-Type': 'application/json' } : {});
    return fetch(path, options).then(function (r) {
      if (r.status === 401) throw new AuthError();
      if (!r.ok) throw new Error('The service answered ' + r.status + '.');
      var type = r.headers && r.headers.get ? (r.headers.get('Content-Type') || '') : '';
      if (!type || type.indexOf('json') >= 0) return r.json();
      return r.text();
    });
  }

  var OBJECT_MAKE = 'createObjectURL';
  var OBJECT_DROP = 'revokeObjectURL';
  var bugReports = [];
  var bugTicket = '';
  var bugLoadingTicket = '';
  var bugLogText = '';
  var bugCurrent = null;
  var bugTotal = 0;
  var bugAwaiting = 0;
  var bugCounts = {};
  var PAGE = 100;
  var FEEDBACK = { '': '\u2014', pending: 'Awaiting response', fixed: 'Player confirmed fixed', not_fixed: 'Still happening' };
  var BUG_STATUSES = {
    new: ['New', 'The report has not been reviewed yet.'],
    investigating: ['Investigating', 'The report is being investigated.'],
    awaiting_player_test: ['Awaiting player test', 'The player is asked to try a build and say whether the problem is gone. Their answer does not change this status.'],
    fixed: ['Fixed', 'The problem has been corrected.'],
    cannot_reproduce: ['Cannot reproduce', 'The problem could not be reproduced with the available information.'],
    duplicate: ['Duplicate', 'The same problem is already tracked by another report.'],
    not_a_bug: ['Not a bug', 'The reported behavior is expected or is not a bug of this port.'],
    closed: ['Closed', 'The report was intentionally finished without a specific fix or another more precise status. It does not mean Fixed.']
  };

  function bugStatusLabel(status) { return BUG_STATUSES[status] ? BUG_STATUSES[status][0] : status; }
  function bugBuildLabel(guest) { return guest; }

  function bugOptions(id, key, label) {
    var select = $(id);
    var chosen = select.value;
    var seen = {};
    bugReports.forEach(function (r) { seen[r[key]] = true; });
    clear(select);
    var all = el('option', '', 'All');
    all.value = '';
    select.appendChild(all);
    Object.keys(seen).sort().forEach(function (value) {
      var option = el('option', '', label ? label(value) : value);
      option.value = value;
      select.appendChild(option);
    });
    select.value = seen[chosen] ? chosen : '';
  }

  function bugShown() {
    var version = $('bug-version').value;
    var build = $('bug-build').value;
    var status = $('bug-status-filter').value;
    var feedback = $('bug-feedback-filter').value;
    return bugReports.filter(function (r) {
      return (!version || r.launcher_version === version) && (!build || r.guest === build) && (!status || r.status === status) &&
        (!feedback || r.player_feedback === feedback);
    });
  }

  function bugFact(list, name, value) {
    list.appendChild(el('dt', '', name));
    list.appendChild(el('dd', '', value || '\u2014'));
  }

  function showBugStatusMeaning() {
    var status = $('bug-status').value;
    $('bug-status-meaning').textContent = BUG_STATUSES[status] ? BUG_STATUSES[status][1] : '';
    $('bug-fixed-field').hidden = status !== 'fixed';
    $('bug-retest').hidden = !(status === 'awaiting_player_test' && bugCurrent && bugCurrent.status === 'awaiting_player_test');
  }

  function feedbackLabel(value) { return FEEDBACK[value || ''] || value; }

  function diagnosticLines(text) {
    return String(text || '').split('\n').filter(function (line) { return line.indexOf('Build diagnostics:') >= 0; }).join('\n');
  }

  function bugStatusForm(r) {
    bugCurrent = r;
    $('bug-status').value = r.status;
    $('bug-feedback').textContent = r.status === 'awaiting_player_test' ? 'Player answer: ' + feedbackLabel(r.player_feedback) : '';
    $('bug-fixed').value = r.fixed_version || '';
    $('bug-message').value = r.player_message || '';
    $('bug-status-note').textContent = '';
    showBugStatusMeaning();
  }

  function dumpLabel(r) {
    if (r.dump_status === 'stored') return r.dump_file + ' (' + fmt(r.dump_bytes) + ' bytes)';
    if (r.dump_status === 'uploading') return 'Announced, not complete: ' + r.dump_file + ' (not downloadable)';
    return '';
  }

  function bugDetail(r) {
    bugTicket = r.ticket;
    bugLoadingTicket = '';
    bugLogText = r.log_text;
    $('bug-title').textContent = r.ticket;
    $('bug-text').textContent = r.description;
    var facts = $('bug-facts');
    clear(facts);
    bugFact(facts, 'Report ID', r.ticket);
    bugFact(facts, 'Submitted', stampLabel.format(r.ms) + ' (Sao Paulo)');
    bugFact(facts, 'Port version', r.launcher_version);
    bugFact(facts, 'Game image', bugBuildLabel(r.guest));
    bugFact(facts, 'Title ID', r.title_id);
    bugFact(facts, 'Media ID', r.media_id);
    bugFact(facts, 'Game build', r.game_build);
    bugFact(facts, 'XEX SHA-256', r.xex_sha256);
    bugFact(facts, 'Platform', r.platform);
    bugFact(facts, 'Operating system', r.operating_system);
    bugFact(facts, 'Runtime', r.runtime);
    bugFact(facts, 'Original log file', r.log_file);
    bugFact(facts, 'Log clipped', r.log_clipped === 'yes' ? 'Yes, only its end was sent' : 'No');
    bugFact(facts, 'Crash dump', dumpLabel(r));
    bugFact(facts, 'Player feedback', r.status === 'awaiting_player_test' ? feedbackLabel(r.player_feedback) : '');
    var diagnostics = diagnosticLines(bugLogText);
    $('bug-diagnostics').textContent = diagnostics;
    $('bug-diagnostics-wrap').hidden = !diagnostics;
    $('bug-dump').hidden = r.dump_status !== 'stored';
    $('bug-delete-confirm').hidden = true;
    $('bug-log-name').textContent = 'Sanitized log';
    $('bug-log').textContent = bugLogText;
    $('bug-note').textContent = '';
    bugStatusForm(r);
    $('bug-detail').hidden = false;
    renderBugList();
  }

  function openBugReport(ticket) {
    bugLoadingTicket = ticket;
    return api('/admin/api/incidents/' + encodeURIComponent(ticket)).then(function (report) {
      if (report.ticket === bugLoadingTicket) bugDetail(report);
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      if (ticket !== bugLoadingTicket) return;
      bugLoadingTicket = '';
      $('bug-count').textContent = 'Could not open ' + ticket + '.';
    });
  }

  function closeBugReport() {
    bugCurrent = null;
    $('bug-delete-confirm').hidden = true;
    bugTicket = '';
    bugLoadingTicket = '';
    bugLogText = '';
    $('bug-detail').hidden = true;
    renderBugList();
  }

  function toggleBugReport(ticket) {
    if (ticket === bugTicket) closeBugReport();
    else openBugReport(ticket);
  }

  function downloadBugLog() { return downloadBug('log', '.log', 'log'); }
  function downloadBugDump() { return downloadBug('dump', '.dmp', 'crash dump'); }

  function downloadBug(part, extension, what) {
    var ticket = bugTicket;
    if (!ticket) return Promise.resolve();
    return fetch('/admin/api/incidents/' + encodeURIComponent(ticket) + '/' + part, { headers: { Authorization: 'Bearer ' + token }, cache: 'no-store', credentials: 'omit' }).then(function (r) {
      if (r.status === 401) throw new AuthError();
      if (!r.ok) throw new Error(part);
      var named = /filename="([^"]+)"/.exec(r.headers.get('Content-Disposition') || '');
      return r.blob().then(function (blob) {
        var object = URL[OBJECT_MAKE](blob);
        var link = el('a');
        link.href = object;
        link.download = named ? named[1] : ticket + extension;
        link.click();
        setTimeout(function () { URL[OBJECT_DROP](object); }, 1000);
      });
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      $('bug-note').textContent = 'Could not download the ' + what + '.';
    });
  }

  function copyBugLog() {
    if (!bugLogText) return Promise.resolve();
    var say = function (text) { $('bug-note').textContent = text; };
    if (!navigator.clipboard || !navigator.clipboard.writeText) { say('Copying is not possible in this browser.'); return Promise.resolve(); }
    return navigator.clipboard.writeText(bugLogText).then(function () { say('Log copied.'); }, function () { say('Could not copy the log.'); });
  }

  function saveBugStatus(retest) {
    var ticket = bugTicket;
    if (!ticket) return Promise.resolve();
    var status = $('bug-status').value;
    var change = { status: status, fixed_version: status === 'fixed' ? $('bug-fixed').value.trim() : '', player_message: $('bug-message').value };
    if (retest === true) change.retest = true;
    return fetch('/admin/api/incidents/' + encodeURIComponent(ticket) + '/status', { method: 'POST', headers: { Authorization: 'Bearer ' + token, 'Content-Type': 'application/json' }, body: JSON.stringify(change), cache: 'no-store', credentials: 'omit' }).then(function (r) {
      if (r.status === 401) throw new AuthError();
      if (!r.ok) throw new Error('status');
      return r.json();
    }).then(function (saved) {
      bugReports.forEach(function (r) {
        if (r.ticket === ticket) { r.status = saved.status; r.status_updated_at = saved.status_updated_at; r.player_feedback = saved.player_feedback; }
      });
      loadBugReports();
      if (ticket !== bugTicket) return;
      bugStatusForm(saved);
      $('bug-status-note').textContent = retest === true ? 'New test requested.' : 'Saved.';
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      if (ticket === bugTicket) $('bug-status-note').textContent = 'Could not save the status. Check the version and the message.';
    });
  }

  function bugTicketCell(r) {
    var td = el('td');
    var button = el('button', 'ticket', r.ticket);
    button.type = 'button';
    button.addEventListener('click', function () { toggleBugReport(r.ticket); });
    td.appendChild(button);
    return td;
  }

  function renderBugList() {
    var shown = bugShown();
    var node = $('bug-list');
    clear(node);
    var head = el('tr');
    ['Report ID', 'Submitted', 'Port', 'Game build', 'Platform', 'Operating system', 'Description', 'Status', 'Feedback', 'Dump'].forEach(function (c) { head.appendChild(el('th', '', c)); });
    node.appendChild(head);
    shown.forEach(function (r) {
      var tr = el('tr', r.ticket === bugTicket ? 'selected' : '');
      tr.appendChild(bugTicketCell(r));
      tr.appendChild(el('td', '', stampLabel.format(r.ms)));
      tr.appendChild(el('td', '', r.launcher_version));
      tr.appendChild(el('td', '', r.game_build || bugBuildLabel(r.guest)));
      tr.appendChild(el('td', '', r.platform));
      tr.appendChild(el('td', '', r.operating_system));
      tr.appendChild(el('td', 'bug-summary', r.preview));
      tr.appendChild(el('td', '', bugStatusLabel(r.status)));
      tr.appendChild(el('td', '', r.status === 'awaiting_player_test' ? feedbackLabel(r.player_feedback) : ''));
      tr.appendChild(el('td', '', r.dump_status === 'stored' ? 'Yes' : r.dump_status === 'uploading' ? 'Incomplete' : ''));
      node.appendChild(tr);
    });
    $('bug-empty').textContent = 'No bug reports yet.';
    $('bug-empty').hidden = bugReports.length > 0;
    $('bug-list-wrap').hidden = bugReports.length === 0;
    $('bug-count').textContent = !bugReports.length ? ''
      : shown.length === bugReports.length ? fmt(shown.length) + ' reports' : fmt(shown.length) + ' of ' + fmt(bugReports.length) + ' reports';
    $('bug-more').hidden = bugReports.length >= bugTotal;
    $('bug-more').textContent = 'Load more reports (' + fmt(bugTotal - bugReports.length) + ' not loaded)';
    $('bug-new').textContent = bugTotal ? 'New: ' + fmt(bugCounts.new || 0) + ' \u00b7 Awaiting response: ' + fmt(bugAwaiting) + ' \u00b7 Total: ' + fmt(bugTotal) : '';
  }

  function takePage(r, append) {
    var page = Array.isArray(r.incidents) ? r.incidents : [];
    bugReports = append ? bugReports.concat(page) : page;
    bugTotal = Number(r.total) || bugReports.length;
    bugCounts = r.counts || {};
    bugAwaiting = Number(r.awaiting_response) || 0;
    bugOptions('bug-version', 'launcher_version');
    bugOptions('bug-build', 'guest', bugBuildLabel);
    renderBugList();
  }

  function bugLoadFailed(error) {
    if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
    $('bug-count').textContent = error && error.message ? error.message : 'Could not load the reports.';
  }

  function loadMoreBugReports() {
    $('bug-count').textContent = 'Loading...';
    return api('/admin/api/incidents?limit=' + PAGE + '&offset=' + bugReports.length).then(function (r) { takePage(r, true); }).catch(bugLoadFailed);
  }

  function deleteBugReport() {
    var ticket = bugTicket;
    if (!ticket) return Promise.resolve();
    return api('/admin/api/incidents/' + encodeURIComponent(ticket), { method: 'DELETE' }).then(function () {
      closeBugReport();
      return loadBugReports();
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      $('bug-note').textContent = 'Could not delete the report.';
    });
  }

  function loadBugReports() {
    $('bug-count').textContent = 'Loading...';
    return api('/admin/api/incidents?limit=' + Math.max(PAGE, bugReports.length) + '&offset=0').then(function (r) { takePage(r, false); }).catch(bugLoadFailed);
  }

  function showDashboard() {
    $('login').hidden = true;
    $('dash').hidden = false;
    loadBugReports();
    if (timer) clearInterval(timer);
    timer = setInterval(function () { if (!document.hidden) loadBugReports(); }, 60000);
  }

  function signOut(message) {
    token = '';
    storeToken('');
    if (timer) clearInterval(timer);
    timer = null;
    $('dash').hidden = true;
    $('login').hidden = false;
    $('token').value = '';
    $('login-error').textContent = message || '';
    $('token').focus();
  }

  $('login').addEventListener('submit', function (event) {
    event.preventDefault();
    token = $('token').value.trim();
    $('token').value = '';
    if (!token) return;
    storeToken($('remember').checked ? token : '');
    $('login-error').textContent = '';
    showDashboard();
  });
  $('signout').addEventListener('click', function () { signOut(''); });
  $('bug-refresh').addEventListener('click', loadBugReports);
  $('bug-version').addEventListener('change', renderBugList);
  $('bug-build').addEventListener('change', renderBugList);
  $('bug-status-filter').addEventListener('change', renderBugList);
  $('bug-feedback-filter').addEventListener('change', renderBugList);
  $('bug-more').addEventListener('click', loadMoreBugReports);
  $('bug-dump').addEventListener('click', downloadBugDump);
  $('bug-delete').addEventListener('click', function () { $('bug-delete-confirm').hidden = false; $('bug-delete-no').focus(); });
  $('bug-delete-no').addEventListener('click', function () { $('bug-delete-confirm').hidden = true; });
  $('bug-delete-yes').addEventListener('click', deleteBugReport);
  $('bug-retest').addEventListener('click', function () { saveBugStatus(true); });
  $('bug-close').addEventListener('click', closeBugReport);
  $('bug-download').addEventListener('click', downloadBugLog);
  $('bug-copy').addEventListener('click', copyBugLog);
  $('bug-status').addEventListener('change', showBugStatusMeaning);
  $('bug-status-save').addEventListener('click', function () { saveBugStatus(false); });

  token = storedToken();
  if (token) { $('remember').checked = true; showDashboard(); }
}());
`;

const hash = (text) => {
  let binary = '';
  for (const byte of sha256(new TextEncoder().encode(text))) binary += String.fromCharCode(byte);
  return `'sha256-${btoa(binary)}'`;
};

export const ADMIN_CSS = CSS;
export const ADMIN_JS = JS;
export const ADMIN_HTML = `${HEAD}<style>${CSS}</style>\n${BODY}<script>${JS}</script>\n</body>\n</html>\n`;
export const ADMIN_CSP = `default-src 'none'; script-src ${hash(JS)}; style-src ${hash(CSS)}; connect-src 'self'; base-uri 'none'; ` +
  "form-action 'none'; frame-ancestors 'none'";
