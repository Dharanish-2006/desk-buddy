// Starts a private copy of the server for one test file.
const { spawn } = require('child_process');
const fs = require('fs');
const net = require('net');
const http = require('http');
const os = require('os');
const path = require('path');

const freePort = () => new Promise((resolve) => {
  const s = net.createServer().listen(0, () => { const { port } = s.address(); s.close(() => resolve(port)); });
});

async function startServer(legacy = false) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'desk-buddy-'));
  if (legacy) fs.writeFileSync(path.join(dir, 'data.json'), JSON.stringify({
    messages: [{ id: 1, text: 'archive', createdAt: new Date().toISOString() }],
    taps: [{ kind: 'miss' }],
  }));
  const port = await freePort();
  const url = `http://127.0.0.1:${port}`;
  let child;
  // A stand-in for Telegram, so alerts can be checked without sending anything.
  const alerts = [];
  const telegram = http.createServer((req, res) => {
    let raw = '';
    req.on('data', (c) => { raw += c; });
    req.on('end', () => {
      alerts.push(JSON.parse(raw).text);
      if (telegram.rejectAlerts) res.statusCode = 403;
      res.end(JSON.stringify({ ok: !telegram.rejectAlerts }));
    });
  });
  await new Promise((resolve) => telegram.listen(0, '127.0.0.1', resolve));
  const run = () => new Promise((resolve, reject) => {
    // Only these variables are passed on, so real keys, Telegram and the real database stay out.
    child = spawn(process.execPath, [path.join(__dirname, '..', 'server.js')], {
      env: {
        PATH: process.env.PATH, SKIP_ENV_FILE: '1', ...(legacy ? { SENDER_KEY: 'archive-only' } : {}), PORT: String(port),
        DATA_FILE: path.join(dir, 'data.json'), DATABASE_URL: process.env.TEST_DATABASE_URL || '',
        TELEGRAM_BOT_TOKEN: 'test', TELEGRAM_CHAT_ID: '1', TELEGRAM_API: `http://127.0.0.1:${telegram.address().port}`,
      },
    });
    let log = '';
    child.stdout.on('data', (d) => { log += d; if (log.includes('Running on port')) resolve(); });
    child.stderr.on('data', (d) => { log += d; });
    child.on('exit', () => reject(new Error(`server stopped:\n${log}`)));
  });
  const halt = () => new Promise((resolve) => { child.once('exit', resolve); child.kill(); });
  await run();

  const cookie = 'buddy=' + require('node:crypto').randomBytes(32).toString('hex');
  const call = async (route, body, headers = {}) => {
    // Restart tests stop the server between calls. Do not reuse a stale socket.
    const r = await fetch(url + route, {
      method: body ? 'POST' : 'GET', headers: { connection: 'close', ...headers }, body: body && JSON.stringify(body),
    });
    return { status: r.status, ...(await r.json()) };
  };
  return {
    url, cookie,
    alerts,
    rejectAlerts: (reject) => { telegram.rejectAlerts = reject; },
    sender: (route, body) => call(route, body, { cookie }),
    device: (route, body, headers) => call(route, body, headers),
    call,
    note: async (id) => (await call('/api/status', undefined, { cookie })).messages.find((m) => m.id === id),
    restart: async () => { await halt(); await run(); },
    stop: async () => { await halt(); telegram.close(); fs.rmSync(dir, { recursive: true, force: true }); },
  };
}

module.exports = { startServer };
