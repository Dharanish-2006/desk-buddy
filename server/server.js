const http = require('http');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');

// Load server/.env if it exists. Variables already set by the host take priority.
try {
  for (const line of fs.readFileSync(path.join(__dirname, '.env'), 'utf8').split(/\r?\n/)) {
    const m = line.match(/^\s*([A-Z_]+)\s*=\s*(.*?)\s*$/);
    if (m && !process.env[m[1]]) process.env[m[1]] = m[2].replace(/^(["'])(.*)\1$/, '$2');
  }
} catch (e) { if (e.code !== 'ENOENT') throw e; }

const { SENDER_KEY, DEVICE_KEY, TELEGRAM_BOT_TOKEN, TELEGRAM_CHAT_ID, PORT = 3000 } = process.env;
if (!SENDER_KEY || !DEVICE_KEY || SENDER_KEY.length < 12 || DEVICE_KEY.length < 12) {
  console.error('Set SENDER_KEY and DEVICE_KEY (12+ characters each).');
  process.exit(1);
}

const FILE = process.env.DATA_FILE || path.join(__dirname, 'data.json');
let db = { id: 0, text: '', unread: false, taps: [], lastSeen: null };
try { db = { ...db, ...JSON.parse(fs.readFileSync(FILE, 'utf8')) }; } catch {}
const save = () => fs.writeFileSync(FILE, JSON.stringify(db));

// Optional phone alert. A failure here never affects the bot.
const alertPhone = async (text) => {
  if (!TELEGRAM_BOT_TOKEN || !TELEGRAM_CHAT_ID) return;
  try {
    const r = await fetch(`https://api.telegram.org/bot${TELEGRAM_BOT_TOKEN}/sendMessage`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ chat_id: TELEGRAM_CHAT_ID, text }),
      signal: AbortSignal.timeout(8000),
    });
    if (!r.ok) console.error(`Telegram alert failed: ${r.status}`);
  } catch (e) {
    console.error(`Telegram alert failed: ${e.name}`);
  }
};

const same = (a, b) => {
  const x = Buffer.from(String(a || ''));
  const y = Buffer.from(b);
  return x.length === y.length && crypto.timingSafeEqual(x, y);
};

const send = (res, code, body, type = 'application/json') => {
  res.writeHead(code, { 'Content-Type': type, 'Cache-Control': 'no-store' });
  res.end(type === 'application/json' ? JSON.stringify(body) : body);
};

const readBody = (req) => new Promise((resolve) => {
  let raw = '';
  req.on('data', (c) => { raw += c; if (raw.length > 2000) req.destroy(); });
  req.on('end', () => { try { resolve(JSON.parse(raw || '{}') || {}); } catch { resolve({}); } });
});

http.createServer(async (req, res) => {
  const route = `${req.method} ${req.url.split('?')[0]}`;
  if (route === 'GET /') {
    return send(res, 200, fs.readFileSync(path.join(__dirname, 'index.html')), 'text/html; charset=utf-8');
  }
  const isDevice = route.includes('/api/device/');
  if (!same(req.headers['x-key'], isDevice ? DEVICE_KEY : SENDER_KEY)) {
    return send(res, 401, { error: 'wrong key' });
  }
  const body = req.method === 'POST' ? await readBody(req) : {};

  switch (route) {
    case 'POST /api/message': {
      // the small screen font only draws plain English characters
      const text = String(body.text || '').replace(/[^\x20-\x7e]/g, '').trim();
      if (!text || text.length > 80) return send(res, 400, { error: '1 to 80 English characters' });
      Object.assign(db, { id: Math.max(Date.now() % 2000000000, db.id + 1), text, unread: true });
      save();
      return send(res, 200, { ok: true });
    }
    case 'GET /api/status':
      return send(res, 200, { text: db.text, unread: db.unread, taps: db.taps, lastSeen: db.lastSeen });
    case 'GET /api/device/inbox':
      db.lastSeen = new Date().toISOString();
      return send(res, 200, { id: db.id, text: db.text, unread: db.unread });
    case 'POST /api/device/read':
      if (body.id === db.id) { db.unread = false; save(); }
      return send(res, 200, { ok: true });
    case 'POST /api/device/tap':
      db.taps = [new Date().toISOString(), ...db.taps].slice(0, 10);
      save();
      alertPhone('Desk Buddy: thinking of you');
      return send(res, 200, { ok: true });
    default:
      return send(res, 404, { error: 'not found' });
  }
}).listen(PORT, () => console.log(`Running on port ${PORT}`));
