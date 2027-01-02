const http = require('http');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');

// Load server/.env if it exists. Variables already set by the host take priority.
// Tests set SKIP_ENV_FILE so they can never touch the real database or Telegram.
if (!process.env.SKIP_ENV_FILE) try {
  for (const line of fs.readFileSync(path.join(__dirname, '.env'), 'utf8').split(/\r?\n/)) {
    const m = line.match(/^\s*([A-Z_]+)\s*=\s*(.*?)\s*$/);
    if (m && !process.env[m[1]]) process.env[m[1]] = m[2].replace(/^(["'])(.*)\1$/, '$2');
  }
} catch (e) { if (e.code !== 'ENOENT') throw e; }

const { TELEGRAM_BOT_TOKEN, TELEGRAM_CHAT_ID, DATABASE_URL, PORT = 3000,
  TELEGRAM_API = 'https://api.telegram.org' } = process.env;
const FILE = process.env.DATA_FILE || path.join(__dirname, 'data.json');
const PUBLIC_FILES = {
  // Phone version: a plain clock that hides the notes.
  '/pocket': [path.join(__dirname, 'pocket.html'), 'text/html; charset=utf-8'],
  '/pocket.webmanifest': [path.join(__dirname, 'pocket.webmanifest'), 'application/manifest+json'],
  '/pocket-sw.js': [path.join(__dirname, 'pocket-sw.js'), 'text/javascript; charset=utf-8'],
  '/pocket-192.png': [path.join(__dirname, 'pocket-192.png'), 'image/png'],
  '/pocket-512.png': [path.join(__dirname, 'pocket-512.png'), 'image/png'],
  '/case/shell.stl': [path.join(__dirname, '..', 'case', 'shell.stl'), 'model/stl'],
  '/case/back.stl': [path.join(__dirname, '..', 'case', 'back.stl'), 'model/stl'],
  '/case/preview.png': [path.join(__dirname, '..', 'case', 'preview.png'), 'image/png'],
  '/case/desk_buddy_case.scad': [path.join(__dirname, '..', 'case', 'desk_buddy_case.scad'), 'text/plain; charset=utf-8'],
  '/firmware/desk_buddy/desk_buddy.ino': [path.join(__dirname, '..', 'firmware', 'desk_buddy', 'desk_buddy.ino'), 'text/plain; charset=utf-8'],
};
let db = { id: 0, text: '', unread: false, messages: [], taps: [], lastSeen: null };
try { db = { ...db, ...JSON.parse(fs.readFileSync(FILE, 'utf8')) }; } catch {}
if (!Array.isArray(db.messages)) {
  db.messages = db.id && db.text ? [{ id: db.id, text: db.text, createdAt: new Date().toISOString(), read: !db.unread }] : [];
}
let nextLocalMessageId = Math.max(Date.now() % 2000000000, ...db.messages.map((m) => Number(m.id) + 1));

// A scheduled note stays invisible to the device until its unlock time.
const shownAt = (m) => Date.parse(m.unlockAt || m.createdAt) || 0;
// Rows from the private version have no author. Never put those in the public inbox.
const released = m => m.author && (!m.unlockAt || Date.parse(m.unlockAt) <= Date.now());
const visible = () => db.messages.filter(released);
// Show unread mail first, newest to oldest. Once caught up, replay the latest.
const newest = () => visible().reduce((best, m) => {
  if (!best || (best.read && !m.read)) return m;
  return !!best.read === !!m.read && shownAt(m) >= shownAt(best) ? m : best;
}, null);
const inbox = () => {
  const m = newest();
  return { id: m?.id || 0, text: m?.text || '', art: m?.art || '', unread: Boolean(m && !m.read) };
};

let pool;
if (DATABASE_URL) {
  const { Pool } = require('pg');
  pool = new Pool({ connectionString: DATABASE_URL, max: 4, idleTimeoutMillis: 30000, connectionTimeoutMillis: 10000 });
  // Neon drops idle connections; without this handler that would crash the server.
  pool.on('error', (e) => console.error('Database connection dropped:', e.message));
}

const save = () => fs.writeFileSync(FILE, JSON.stringify(db));
// The device checks in every 15 seconds. Saving each one would stop a free database from ever
// sleeping, so the time lives in memory and is written at most once an hour.
const LAST_SEEN_SAVE_MS = 60 * 60 * 1000;
let stateSavedAt = 0;
const persistState = async () => {
  stateSavedAt = Date.now();
  if (!pool) return save();
  await pool.query(
    `INSERT INTO desk_buddy_state (id, last_seen, taps) VALUES (1, $1, $2::jsonb)
     ON CONFLICT (id) DO UPDATE SET last_seen = EXCLUDED.last_seen, taps = EXCLUDED.taps`,
    [db.lastSeen, JSON.stringify(db.taps)],
  );
};

async function initStorage() {
  if (!pool) {
    console.log('Using local JSON storage. Set DATABASE_URL to use durable Postgres storage.');
    return;
  }
  await pool.query(`CREATE TABLE IF NOT EXISTS desk_buddy_messages (
    id BIGINT PRIMARY KEY,
    text TEXT NOT NULL,
    created_at TIMESTAMPTZ NOT NULL,
    is_read BOOLEAN NOT NULL DEFAULT FALSE
  )`);
  await pool.query('CREATE SEQUENCE IF NOT EXISTS desk_buddy_message_id_seq AS BIGINT');
  await pool.query("ALTER TABLE desk_buddy_messages ALTER COLUMN id SET DEFAULT nextval('desk_buddy_message_id_seq')");
  await pool.query('ALTER TABLE desk_buddy_messages ADD COLUMN IF NOT EXISTS author TEXT');
  await pool.query('ALTER TABLE desk_buddy_messages ADD COLUMN IF NOT EXISTS art TEXT');
  await pool.query('ALTER TABLE desk_buddy_messages ADD COLUMN IF NOT EXISTS unlock_at TIMESTAMPTZ');
  await pool.query('ALTER TABLE desk_buddy_messages ADD COLUMN IF NOT EXISTS read_at TIMESTAMPTZ');
  await pool.query(`CREATE TABLE IF NOT EXISTS desk_buddy_state (
    id SMALLINT PRIMARY KEY CHECK (id = 1),
    last_seen TIMESTAMPTZ,
    taps JSONB NOT NULL DEFAULT '[]'::jsonb
  )`);
  const count = await pool.query('SELECT COUNT(*)::int AS count FROM desk_buddy_messages');
  if (count.rows[0].count === 0 && db.messages.length) {
    for (const message of db.messages) {
      await pool.query(
        `INSERT INTO desk_buddy_messages (id, text, created_at, is_read) VALUES ($1, $2, $3, $4) ON CONFLICT (id) DO NOTHING`,
        [message.id, message.text, message.createdAt || new Date().toISOString(), Boolean(message.read)],
      );
    }
    console.log(`Imported ${db.messages.length} existing message(s) into Postgres.`);
  }
  // Never go backwards: the device ignores a new note that reuses the id of a deleted one.
  await pool.query(`SELECT setval('desk_buddy_message_id_seq', GREATEST(
    (SELECT COALESCE(MAX(id), 0) + 1 FROM desk_buddy_messages),
    (SELECT last_value + CASE WHEN is_called THEN 1 ELSE 0 END FROM desk_buddy_message_id_seq)
  ), false)`);
  await pool.query(
    `INSERT INTO desk_buddy_state (id, last_seen, taps) VALUES (1, $1, $2::jsonb) ON CONFLICT (id) DO NOTHING`,
    [db.lastSeen, JSON.stringify(db.taps)],
  );
  const [messages, meta] = await Promise.all([
    pool.query('SELECT id, author, text, art, created_at, is_read, unlock_at, read_at FROM desk_buddy_messages ORDER BY id'),
    pool.query('SELECT last_seen, taps FROM desk_buddy_state WHERE id = 1'),
  ]);
  db.messages = messages.rows.map((row) => ({ id: Number(row.id), author: row.author, text: row.text, art: row.art || '', createdAt: row.created_at.toISOString(), read: row.is_read, unlockAt: row.unlock_at?.toISOString() || null, readAt: row.read_at?.toISOString() || null }));
  db.lastSeen = meta.rows[0]?.last_seen?.toISOString() || null;
  db.taps = meta.rows[0]?.taps || [];
  console.log('Using Postgres storage.');
}

const REPLIES = { love: 'love you ♥', miss: 'miss you', call: 'call me when you can', busy: "don't call me" };

// Optional phone alert. A failure here never affects the bot.
const alertPhone = async (text) => {
  if (!TELEGRAM_BOT_TOKEN || !TELEGRAM_CHAT_ID) return 'disabled';
  try {
    const r = await fetch(`${TELEGRAM_API}/bot${TELEGRAM_BOT_TOKEN}/sendMessage`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ chat_id: TELEGRAM_CHAT_ID, text }),
      signal: AbortSignal.timeout(8000),
    });
    if (r.ok && (await r.json()).ok === true) return 'accepted';
    console.error(`Telegram alert failed: ${r.status}`);
    return 'failed';
  } catch (e) {
    console.error(`Telegram alert failed: ${e.name}`);
    return 'unknown';
  }
};

// Anonymous authors can fix their own drafts without signing in. Store only a
// digest with each note, and never serialize it in a public response.
const digest = value => crypto.createHash('sha256').update(value).digest('hex');
function writer(req, res) {
  let id = req.headers.cookie?.match(/(?:^|; *)buddy=([a-f0-9]{64})(?:;|$)/)?.[1];
  if (!id) {
    id = crypto.randomBytes(32).toString('hex');
    res.setHeader('Set-Cookie', 'buddy=' + id + '; HttpOnly; Path=/; SameSite=Lax; Max-Age=34560000' +
      (req.headers['x-forwarded-proto'] === 'https' ? '; Secure' : ''));
  }
  return digest(id);
}
// Old senders can still see their read-only archive. No setup on new installs.
function hasArchive(req) {
  const old = process.env.SENDER_KEY;
  return !!old && old.length >= 12 && crypto.timingSafeEqual(
    Buffer.from(digest(old)), Buffer.from(digest(req.headers['x-archive'] || '')));
}
const send = (res, code, body, type = 'application/json') => {
  res.writeHead(code, { 'X-Robots-Tag': 'noindex, nofollow', 'Content-Type': type, 'Cache-Control': 'no-store' });
  res.end(type === 'application/json' ? JSON.stringify(body) : body);
};
const readBody = (req) => new Promise((resolve) => {
  let raw = '';
  req.on('data', (c) => { raw += c; if (raw.length > 2000) req.destroy(); });
  req.on('end', () => { try { resolve(JSON.parse(raw || '{}') || {}); } catch { resolve({}); } });
});
// An edit is a new note that removes the old one: the device only reloads when the id changes.
const insertMessage = async (message, replacedId = null) => {
  if (!pool) return nextLocalMessageId++;
  const result = await pool.query(
    `WITH removed AS (DELETE FROM desk_buddy_messages WHERE id = $5)
     INSERT INTO desk_buddy_messages (text, created_at, is_read, art, unlock_at, author) VALUES ($1, $2, FALSE, $3, $4, $6) RETURNING id`,
    [message.text, message.createdAt, message.art, message.unlockAt, replacedId, message.author],
  );
  return Number(result.rows[0].id);
};
// Only the note that was actually shown counts as opened.
const pendingReads = new Map();
const markRead = async (item) => {
  const readAt = new Date().toISOString();
  if (pool) {
    const result = await pool.query(
      'UPDATE desk_buddy_messages SET is_read = TRUE, read_at = $2 WHERE id = $1 AND NOT is_read',
      [item.id, readAt]);
    if (!result.rowCount) {
      const saved = await pool.query('SELECT read_at FROM desk_buddy_messages WHERE id = $1 AND is_read', [item.id]);
      if (!saved.rowCount) throw new Error('Note unavailable');
      Object.assign(item, { read: true, readAt: saved.rows[0].read_at?.toISOString() || null });
      return;
    }
    Object.assign(item, { read: true, readAt });
  } else {
    const previous = item.readAt;
    Object.assign(item, { read: true, readAt });
    try { save(); } catch (e) {
      Object.assign(item, { read: false, readAt: previous });
      throw e;
    }
  }
  alertPhone('Desk Buddy: a note was opened');
};

// The screen font is ASCII only, so swap what phone keyboards add for plain characters.
const plainText = (value) => String(value || '')
  .replace(/[\u2018\u2019]/g, "'").replace(/[\u201c\u201d]/g, '"').replace(/[\u2013\u2014]/g, '-')
  .normalize('NFKD').replace(/[\u0300-\u036f]/g, '')
  .replace(/\s+/g, ' ').trim();

// A single shared device needs a small burst allowance, even with many visitors.
function burstLimit(max) {
  const times = [];
  return () => {
    const now = Date.now();
    while (times.length && now - times[0] >= 60000) times.shift();
    if (times.length >= max) return true;
    times.push(now);
    return false;
  };
}
const tooManyNotes = burstLimit(40);
const tooManyReplies = burstLimit(16);

const server = http.createServer(async (req, res) => {
  try {
    const route = `${req.method} ${req.url.split('?')[0]}`;
    if (route === 'GET /') {
      return send(res, 200, fs.readFileSync(path.join(__dirname, 'index.html')), 'text/html; charset=utf-8');
    }
    if (req.method === 'GET' && Object.hasOwn(PUBLIC_FILES, req.url.split('?')[0])) {
      const [filePath, mime] = PUBLIC_FILES[req.url.split('?')[0]];
      return send(res, 200, fs.readFileSync(filePath), mime);
    }
    if (req.method === 'POST' && req.headers['sec-fetch-site'] === 'cross-site') {
      return send(res, 403, { error: 'Send from the Desk Buddy website' });
    }
    const body = req.method === 'POST' ? await readBody(req) : {};

    switch (route) {
      case 'POST /api/message': {
        const text = plainText(body.text);
        if (/[^\x20-\x7e]/.test(text)) return send(res, 400, { error: 'Emoji and non-English letters cannot show on the screen. Remove them, or add a drawing instead.' });
        const art = String(body.art || '');
        // 16x16 one-bit drawing: 64 hex characters per frame, up to 2 frames.
        if (art && !/^(?:[0-9a-f]{64}){1,2}$/.test(art)) return send(res, 400, { error: 'invalid drawing' });
        if ((!text && !art) || text.length > 80) return send(res, 400, { error: 'Write 1 to 80 English characters or add a drawing' });
        let unlockAt = null;
        if (body.unlockAt) {
          const when = Date.parse(body.unlockAt);
          if (!(when > Date.now() - 60000 && when < Date.now() + 366 * 86400000)) return send(res, 400, { error: 'Pick a time within the next year' });
          unlockAt = new Date(when).toISOString();
        }
        if (tooManyNotes()) return send(res, 429, { error: 'Lots of mail! Try again in a minute.' });
        const message = { id: 0, author: writer(req, res), text, art, createdAt: new Date().toISOString(), read: false, unlockAt, readAt: null };
        let old = null;
        if (body.replaces) {
          old = db.messages.find((m) => m.id === Number(body.replaces));
          if (!old || old.author !== message.author) return send(res, 404, { error: 'That note no longer exists' });
          if (pendingReads.has(old.id)) return send(res, 409, { error: 'Saving read receipt. Try again shortly.' });
          if (old.read) return send(res, 409, { error: 'Someone already opened that note' });
          // A note she could already get keeps its place among the others.
          if (!unlockAt && visible().includes(old)) Object.assign(message, { createdAt: old.createdAt, unlockAt: old.unlockAt || null });
          db.messages.splice(db.messages.indexOf(old), 1);
        }
        try {
          message.id = await insertMessage(message, old?.id);
        } catch (e) {
          if (old) db.messages.push(old);
          throw e;
        }
        db.messages.push(message);
        db.messages.sort((a, b) => a.id - b.id);
        if (!pool) save();
        return send(res, 200, { ok: true, id: message.id });
      }
      case 'POST /api/message/delete': {
        const item = db.messages.find((m) => m.id === Number(body.id));
        if (!item || item.author !== writer(req, res)) return send(res, 404, { error: 'That note no longer exists' });
        if (pendingReads.has(item.id)) return send(res, 409, { error: 'Saving read receipt. Try again shortly.' });
        if (item.read) return send(res, 409, { error: 'Someone already opened that note' });
        db.messages.splice(db.messages.indexOf(item), 1);
        try {
          if (pool) await pool.query('DELETE FROM desk_buddy_messages WHERE id = $1', [item.id]);
          else save();
        } catch (e) {
          db.messages.push(item);
          db.messages.sort((a, b) => a.id - b.id);
          throw e;
        }
        return send(res, 200, { ok: true });
      }
      case 'GET /api/status': {
        const { text, unread } = inbox();
        const me = writer(req, res), archive = hasArchive(req);
        const messages = db.messages
          .filter(m => m.author ? released(m) || m.author === me : archive)
          .map(({ author, ...note }) => ({ ...note, mine: author === me, archived: !author }));
        const taps = db.taps.filter(t => t.shared || archive);
        return send(res, 200, { text, unread, messages, taps, lastSeen: db.lastSeen });
      }
      case 'GET /api/device/inbox':
        // The phone version polls too; only the real device counts as checked in.
        if (req.headers['x-client'] !== 'phone') {
          db.lastSeen = new Date().toISOString();
          if (Date.now() - stateSavedAt >= LAST_SEEN_SAVE_MS) await persistState();
        }
        return send(res, 200, inbox());
      case 'POST /api/device/read': {
        const item = visible().find((m) => m.id === Number(body.id));
        if (item && !item.read) {
          // Concurrent requests share the same write and alert, including its failure.
          if (!pendingReads.has(item.id)) {
            pendingReads.set(item.id, markRead(item).finally(() => pendingReads.delete(item.id)));
          }
          await pendingReads.get(item.id);
        }
        return send(res, 200, { ok: true });
      }
      case 'POST /api/device/tap':
      case 'POST /api/simulation/tap': {
        const { kind } = body;
        if (typeof kind !== 'string' || !Object.hasOwn(REPLIES, kind)) return send(res, 400, { error: 'unknown reply' });
        if (tooManyReplies()) return send(res, 429, { error: 'Please wait a minute before sending another reply.' });
        // Simulator gestures are only tests, so they never appear as her reply.
        const testing = route === 'POST /api/simulation/tap';
        if (!testing) {
          db.taps = [{ at: new Date().toISOString(), shared: true, kind }, ...db.taps].slice(0, 10);
          await persistState();
        }
        const alert = alertPhone(`Desk Buddy${testing ? ' (test)' : ''}: ${REPLIES[kind]}`);
        // The ESP32 retries timed-out requests. Acknowledge it without waiting on Telegram.
        if (testing || req.headers['x-client'] === 'phone') {
          return send(res, 200, { ok: true, telegram: await alert });
        }
        return send(res, 200, { ok: true });
      }
      default:
        return send(res, 404, { error: 'not found' });
    }
  } catch (e) {
    console.error('Request failed:', e.message);
    return send(res, 500, { error: 'server error' });
  }
});

initStorage().then(() => server.listen(PORT, '0.0.0.0', () => console.log(`Running on port ${PORT}`)))
  .catch((e) => { console.error('Storage initialization failed:', e.message); process.exit(1); });
process.on('SIGTERM', async () => { server.close(); if (pool) await pool.end(); process.exit(0); });
process.on('SIGINT', async () => { server.close(); if (pool) await pool.end(); process.exit(0); });
