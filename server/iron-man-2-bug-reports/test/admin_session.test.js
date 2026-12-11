import assert from 'node:assert/strict';
import { test } from 'node:test';
import { ADMIN_CSS, ADMIN_HTML, ADMIN_JS } from '../src/admin_page.js';
import { TOKEN_KEY, adminPage, grid } from './admin_page_harness.js';
import { ADMIN_TOKEN, fileReport, harness, tokenFor } from './support.js';

const hidden = (page, id) => page.get(id).hidden;

// The real handler of the Worker behind the page's fetch: the bearer token is checked exactly as in production.
const routeTo = (env) => (path, options) => env.adminApi(path, { method: options.method, headers: options.headers, body: options.body });

const withReports = (t) => {
  const env = harness(t);
  const quit = fileReport(env, { description: 'Quit from the menu after the cinematic.', log_text: 'Session exit: InGameQuit' });
  env.advance(1000);
  const crash = fileReport(env, { description: 'Crash during the first level.', log_text: 'CRASH REPORT\n------\nWindows unhandled exception' },
    { token: tokenFor('b'), ip: '192.0.2.2' });
  return { env, quit: quit.answer.ticket, crash: crash.answer.ticket };
};

test('before sign-in only the token form shows: no menu, no reports, no request', async (t) => {
  const { env } = withReports(t);
  const page = await adminPage({ route: routeTo(env) });
  assert.equal(hidden(page, 'login'), false);
  assert.equal(hidden(page, 'dash'), true);
  assert.equal(hidden(page, 'session'), true);
  assert.equal(hidden(page, 'session-menu'), true);
  assert.equal(hidden(page, 'bug-detail'), true);
  assert.equal(page.requests.length, 0);
  assert.equal(page.store.size, 0);
  for (const label of ['Dashboard token', 'Keep for this tab', 'Open dashboard']) assert.ok(ADMIN_HTML.includes(label), label);
});

test('the sign-in form, the menu and the content are laid out as in the reference dashboard', () => {
  const at = (needle) => ADMIN_HTML.indexOf(needle);
  assert.ok(at('id="menu-button"') > at('class="top-bar"') && at('id="menu-button"') < at('id="login"'));
  assert.ok(at('id="signout"') > at('id="session-menu"') && at('id="signout"') < at('id="login"'));
  assert.match(ADMIN_HTML, /<div id="session" class="session" hidden>/);
  assert.match(ADMIN_HTML, /<div id="session-menu" class="menu" role="menu" aria-label="Dashboard session" hidden>/);
  assert.match(ADMIN_HTML, /<button id="menu-button"[^>]*aria-label="Dashboard session menu"[^>]*aria-expanded="false"[^>]*><span class="bars" aria-hidden="true"><\/span><\/button>/);
  assert.ok(ADMIN_HTML.includes('<p class="menu-title">Dashboard session</p>'));
  assert.match(ADMIN_HTML, /<section id="dash" hidden>/);
  assert.ok(at('id="signout"') < at('id="dash"'), 'Sign out lives in the menu, not in the content');
  const menu = ADMIN_HTML.slice(at('id="session-menu"'), at('id="login"'));
  assert.ok(menu.includes('Sign out') && !/token/i.test(menu));
  assert.match(ADMIN_CSS, /\.top-bar \{ display: flex; align-items: flex-start; justify-content: space-between;/);
  assert.match(ADMIN_CSS, /\.menu \{ position: absolute; right: 0;/);
});

test('hidden always wins: no display rule can show an element the script hid', () => {
  assert.ok(ADMIN_CSS.split('\n').includes('[hidden] { display: none !important; }'));
  const login = ADMIN_CSS.split('\n').find((line) => line.startsWith('.login {'));
  assert.match(login, /display: grid/, 'the rule that used to keep the form on screen is still there, so the override matters');
});

test('a valid token hides the form and shows the content and the menu button at the top right', async (t) => {
  const { env, quit, crash } = withReports(t);
  const page = await adminPage({ route: routeTo(env) });
  await page.signIn(ADMIN_TOKEN);
  assert.equal(hidden(page, 'login'), true);
  assert.equal(hidden(page, 'dash'), false);
  assert.equal(hidden(page, 'session'), false);
  assert.equal(hidden(page, 'session-menu'), true);
  assert.equal(page.get('menu-button').attrs['aria-expanded'], 'false');
  assert.equal(page.get('token').value, '', 'the token field is emptied');
  assert.equal(page.get('login-error').textContent, '');
  assert.deepEqual(grid(page).slice(1).map((row) => row[0]).sort(), [quit, crash].sort());
  assert.ok(page.requests.length > 0 && page.requests.every((r) => r.authorization === `Bearer ${ADMIN_TOKEN}` && !r.path.includes(ADMIN_TOKEN)));
  assert.equal(page.store.size, 0, 'without Keep for this tab nothing is stored');
  assert.match(page.get('session-state').textContent, /held in memory only; reloading the page asks for it again/);
});

test('a refused token returns to the form with the reason, shows nothing and stores nothing', async (t) => {
  const { env } = withReports(t);
  const page = await adminPage({ route: routeTo(env) });
  await page.signIn('wrong-token-for-report-admin', { keep: true });
  assert.equal(hidden(page, 'login'), false);
  assert.equal(hidden(page, 'dash'), true);
  assert.equal(hidden(page, 'session'), true);
  assert.equal(page.get('login-error').textContent, 'The token was not accepted.');
  assert.equal(page.store.size, 0);
  assert.equal(page.get('remember').checked, false);
  assert.equal(page.get('token').value, '');
  assert.ok(page.get('token').focused);
  assert.equal(grid(page).length, 1, 'only the table header is left');
  assert.equal(page.requests.every((r) => r.authorization === 'Bearer wrong-token-for-report-admin'), true);
});

test('an empty token is not sent anywhere', async (t) => {
  const { env } = withReports(t);
  const page = await adminPage({ route: routeTo(env) });
  await page.signIn('   ');
  assert.equal(page.requests.length, 0);
  assert.equal(hidden(page, 'login'), false);
  assert.equal(hidden(page, 'dash'), true);
});

test('Keep for this tab restores the session when the tab reloads, and without it the form returns', async (t) => {
  const { env } = withReports(t);
  const kept = await adminPage({ route: routeTo(env) });
  await kept.signIn(ADMIN_TOKEN, { keep: true });
  assert.deepEqual([...kept.store.entries()], [[TOKEN_KEY, ADMIN_TOKEN]]);
  assert.match(kept.get('session-state').textContent, /kept for this tab only, until you sign out or close the tab/);

  const reloaded = await adminPage({ route: routeTo(env), stored: Object.fromEntries(kept.store) });
  assert.equal(hidden(reloaded, 'login'), true);
  assert.equal(hidden(reloaded, 'dash'), false);
  assert.equal(hidden(reloaded, 'session'), false);
  assert.equal(reloaded.get('remember').checked, true);
  assert.ok(grid(reloaded).length > 1);
  assert.match(reloaded.get('session-state').textContent, /kept for this tab only/);

  const plain = await adminPage({ route: routeTo(env) });
  await plain.signIn(ADMIN_TOKEN);
  const afterReload = await adminPage({ route: routeTo(env), stored: Object.fromEntries(plain.store) });
  assert.equal(hidden(afterReload, 'login'), false);
  assert.equal(hidden(afterReload, 'dash'), true);
  assert.equal(afterReload.requests.length, 0);
});

test('a kept token the Worker no longer accepts sends the tab back to the form and forgets it', async (t) => {
  const { env } = withReports(t);
  const page = await adminPage({ route: routeTo(env), stored: { [TOKEN_KEY]: 'a-token-that-was-rotated-since' } });
  assert.equal(hidden(page, 'login'), false);
  assert.equal(hidden(page, 'dash'), true);
  assert.equal(hidden(page, 'session'), true);
  assert.equal(page.get('login-error').textContent, 'The token was not accepted.');
  assert.equal(page.store.size, 0);
  assert.equal(page.get('remember').checked, false);
});

test('the menu opens and closes by its button, Escape and a click outside, and stays open for a click inside', async (t) => {
  const { env } = withReports(t);
  const page = await adminPage({ route: routeTo(env) });
  await page.signIn(ADMIN_TOKEN);
  page.get('session').appendChild(page.get('menu-button'));
  page.get('session').appendChild(page.get('session-menu'));
  page.get('session-menu').appendChild(page.get('session-state'));

  page.get('menu-button').fire('click');
  assert.equal(hidden(page, 'session-menu'), false);
  assert.equal(page.get('menu-button').attrs['aria-expanded'], 'true');
  assert.ok(page.get('signout').focused);
  page.get('menu-button').fire('click');
  assert.equal(hidden(page, 'session-menu'), true);
  assert.equal(page.get('menu-button').attrs['aria-expanded'], 'false');

  page.get('menu-button').fire('click');
  page.fire('keydown', { key: 'Escape' });
  assert.equal(hidden(page, 'session-menu'), true);
  assert.ok(page.get('menu-button').focused);

  page.get('menu-button').fire('click');
  page.fire('click', { target: page.get('session-state') });
  assert.equal(hidden(page, 'session-menu'), false);
  page.fire('click', { target: page.get('bug-list') });
  assert.equal(hidden(page, 'session-menu'), true);
  page.fire('keydown', { key: 'Escape' });
  assert.equal(hidden(page, 'session-menu'), true);
});

test('Sign out clears the token, the reports on screen and the stored tab, and sends nothing afterwards', async (t) => {
  const { env, crash } = withReports(t);
  const page = await adminPage({ route: routeTo(env) });
  await page.signIn(ADMIN_TOKEN, { keep: true });
  page.get('bug-list').children.find((row) => row.children[0]?.children[0]?.textContent === crash).children[0].children[0].fire('click');
  await page.settle();
  assert.equal(hidden(page, 'bug-detail'), false);
  assert.ok(page.get('bug-log').textContent.includes('CRASH REPORT'));
  assert.ok(page.get('bug-text').textContent.includes('Crash during the first level.'));

  page.get('menu-button').fire('click');
  page.get('signout').fire('click');
  assert.equal(page.store.size, 0);
  assert.equal(hidden(page, 'login'), false);
  assert.equal(hidden(page, 'dash'), true);
  assert.equal(hidden(page, 'session'), true);
  assert.equal(hidden(page, 'session-menu'), true);
  assert.equal(hidden(page, 'bug-detail'), true);
  assert.equal(page.get('remember').checked, false);
  assert.equal(page.get('token').value, '');
  assert.equal(page.get('bug-log').textContent, '');
  assert.equal(page.get('bug-text').textContent, '');
  assert.equal(page.get('bug-facts').children.length, 0);
  assert.equal(page.get('bug-count').textContent, '');
  assert.equal(grid(page).length, 1);
  assert.equal(page.get('login-error').textContent, '');

  const before = page.requests.length;
  page.get('bug-refresh').fire('click');
  await page.settle();
  assert.ok(page.requests.slice(before).every((r) => r.authorization === 'Bearer '), 'no token is sent after signing out');
  assert.equal(grid(page).length, 1);
  assert.equal(hidden(page, 'dash'), true);
});

test('the shell and every API route reveal nothing without a valid token', async (t) => {
  const { env, quit } = withReports(t);
  const shell = await env.adminApi('/admin');
  assert.equal(shell.status, 200);
  const html = await shell.text();
  for (const marker of [quit, 'Quit from the menu', 'Crash during the first level', 'CRASH REPORT', ADMIN_TOKEN]) assert.ok(!html.includes(marker), marker);
  for (const path of ['/admin/api/incidents', `/admin/api/incidents/${quit}`, `/admin/api/incidents/${quit}/log`, `/admin/api/incidents/${quit}/dump`]) {
    for (const headers of [{}, { Authorization: 'Bearer ' }, { Authorization: 'Bearer wrong-token-for-report-admin' }]) {
      const response = await env.adminApi(path, { headers });
      assert.equal(response.status, 401, path);
      const text = await response.text();
      assert.ok(!text.includes(quit) && !text.includes('Quit from the menu') && !text.includes('CRASH REPORT'), path);
    }
  }
});

test('the dashboard script keeps the token out of URLs, cookies and local storage', () => {
  assert.ok(!/localStorage|document\.cookie|location\.(search|hash)|[?&]token=/.test(ADMIN_JS));
  assert.match(ADMIN_JS, /sessionStorage\.setItem\(KEY, value\)/);
});

test('Bug Report features work through the page: search, sort, session end filter, status, retest, copy, downloads and delete', async (t) => {
  const { env, quit, crash } = withReports(t);
  const page = await adminPage({ route: routeTo(env) });
  await page.signIn(ADMIN_TOKEN);
  const tickets = () => grid(page).slice(1).map((row) => row[0]);
  const column = (name) => grid(page)[0].indexOf(name);
  const apply = (id, value, type) => { page.get(id).value = value; page.get(id).fire(type); };

  assert.equal(page.get('bug-count').textContent, '2 reports');
  assert.deepEqual(tickets(), [crash, quit], 'newest first');
  apply('bug-sort', 'oldest', 'change');
  assert.deepEqual(tickets(), [quit, crash]);
  apply('bug-sort', 'crash', 'change');
  assert.equal(tickets()[0], crash);
  apply('bug-sort', 'newest', 'change');
  apply('bug-search', 'cinematic', 'input');
  assert.deepEqual(tickets(), [quit]);
  apply('bug-search', '', 'input');
  apply('bug-crash-filter', 'crash', 'change');
  assert.deepEqual(tickets(), [crash]);
  assert.equal(grid(page)[1][column('Session end')], 'Native crash');
  apply('bug-crash-filter', 'normal', 'change');
  assert.deepEqual(tickets(), [quit]);
  assert.equal(grid(page)[1][column('Session end')], 'Normal exit');
  apply('bug-crash-filter', '', 'change');
  apply('bug-status-filter', 'fixed', 'change');
  assert.deepEqual(tickets(), []);
  apply('bug-status-filter', '', 'change');

  const open = async (ticket) => {
    page.get('bug-list').children.find((row) => row.children[0]?.children[0]?.textContent === ticket).children[0].children[0].fire('click');
    await page.settle();
  };
  await open(crash);
  assert.ok(page.get('bug-log').textContent.includes('CRASH REPORT'));
  assert.ok(page.get('bug-facts').children.some((node) => node.textContent.includes('Native crash')));

  page.get('bug-status').value = 'fixed';
  page.get('bug-status').fire('change');
  page.get('bug-fixed').value = '0.0.2';
  page.get('bug-message').value = 'Fixed in the next build.';
  page.get('bug-status-save').fire('click');
  await page.settle();
  assert.equal(page.get('bug-status-note').textContent, 'Saved.');
  assert.equal(env.hub.desk.status(crash).status, 'fixed');
  assert.equal(env.hub.desk.status(crash).fixed_version, '0.0.2');
  assert.equal(env.hub.desk.status(crash).player_message, 'Fixed in the next build.');

  page.get('bug-status').value = 'awaiting_player_test';
  page.get('bug-status').fire('change');
  page.get('bug-status-save').fire('click');
  await page.settle();
  page.get('bug-retest').fire('click');
  await page.settle();
  assert.equal(page.get('bug-status-note').textContent, 'New test requested.');

  page.get('bug-copy').fire('click');
  await page.settle();
  assert.ok(page.copied[0].includes('CRASH REPORT'));
  page.get('bug-download').fire('click');
  await page.settle();
  assert.match(page.links.at(-1).download, new RegExp(`${crash}.*\.log$`));
  assert.ok(page.blobs.length >= 1);

  page.get('bug-delete').fire('click');
  assert.equal(hidden(page, 'bug-delete-confirm'), false);
  page.get('bug-delete-no').fire('click');
  assert.equal(hidden(page, 'bug-delete-confirm'), true);
  assert.ok(env.hub.desk.get(crash));
  page.get('bug-delete').fire('click');
  page.get('bug-delete-yes').fire('click');
  await page.settle();
  assert.equal(env.hub.desk.get(crash), null);
  assert.equal(hidden(page, 'bug-detail'), true);
  assert.deepEqual(tickets(), [quit]);
});
