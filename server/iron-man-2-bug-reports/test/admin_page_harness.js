import { ADMIN_HTML, ADMIN_JS } from '../src/admin_page.js';

export const TOKEN_KEY = 'iron-man-2-admin-token';

export class Node {
  constructor(tag) {
    Object.assign(this, { tag, children: [], listeners: {}, style: {}, className: '', hidden: false, value: '', ownText: '', attrs: {}, checked: false });
  }

  get firstChild() { return this.children[0] ?? null; }

  get textContent() { return this.ownText + this.children.map((child) => child.textContent).join(''); }

  set textContent(text) {
    this.children = [];
    this.ownText = String(text);
  }

  appendChild(child) {
    this.children.push(child);
    return child;
  }

  removeChild(child) {
    this.children = this.children.filter((candidate) => candidate !== child);
    return child;
  }

  setAttribute(name, value) { this.attrs[name] = String(value); }

  addEventListener(type, handler) { (this.listeners[type] ??= []).push(handler); }

  fire(type, event = {}) { for (const handler of this.listeners[type] ?? []) handler({ preventDefault() {}, ...event }); }

  click() { this.clicked = true; }

  focus() { this.focused = true; }

  contains(node) { return node === this || this.children.some((child) => child.contains(node)); }

  find(predicate, found = []) {
    for (const child of this.children) {
      if (predicate(child)) found.push(child);
      child.find(predicate, found);
    }
    return found;
  }
}

// Runs the dashboard's own script against a scripted DOM. `route(path, options)` answers like fetch; `stored` is the tab's sessionStorage.
export async function adminPage({ route, stored = {}, clipboard = true } = {}) {
  const ids = new Map();
  const get = (id) => {
    if (!ids.has(id)) ids.set(id, new Node('div'));
    return ids.get(id);
  };
  const links = [];
  const documentListeners = {};
  const document = {
    hidden: false,
    getElementById: get,
    createElement: (tag) => {
      const node = new Node(tag);
      if (tag === 'a') links.push(node);
      return node;
    },
    addEventListener: (type, handler) => { (documentListeners[type] ??= []).push(handler); },
  };
  for (const [, id] of ADMIN_HTML.matchAll(/id="([a-z-]+)"[^>]*\shidden/g)) get(id).hidden = true;

  const requests = [];
  const fetch = async (path, options = {}) => {
    requests.push({ path, authorization: options.headers?.Authorization, method: options.method ?? 'GET', body: options.body });
    return route(path, options);
  };
  const store = new Map(Object.entries(stored));
  const storage = {
    getItem: (key) => store.get(key) ?? null,
    setItem: (key, value) => { store.set(key, String(value)); },
    removeItem: (key) => { store.delete(key); },
  };
  const blobs = [];
  const copied = [];
  const urls = { createObjectURL: (blob) => { blobs.push(blob); return 'blob:test'; }, revokeObjectURL() {} };
  const navigator = clipboard ? { clipboard: { writeText: async (text) => { copied.push(text); } } } : {};
  new Function('document', 'window', 'fetch', 'sessionStorage', 'setInterval', 'clearInterval', 'setTimeout', 'URL', 'navigator', 'Intl', ADMIN_JS)(
    document, {}, fetch, storage, () => 0, () => {}, (fn) => { fn(); return 0; }, urls, navigator, Intl);
  const settle = async () => { for (let i = 0; i < 30; i++) await new Promise((resolve) => setImmediate(resolve)); };
  await settle();
  const fire = (type, event = {}) => { for (const handler of documentListeners[type] ?? []) handler(event); };
  const signIn = async (token, { keep = false } = {}) => {
    get('token').value = token;
    get('remember').checked = keep;
    get('login').fire('submit');
    await settle();
  };
  return { get, settle, requests, links, blobs, copied, store, fire, signIn };
}

export const grid = (page) => page.get('bug-list').children.map((row) => row.children.map((cell) => cell.textContent || cell.children[0]?.textContent || ''));
