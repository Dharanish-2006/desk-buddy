// Starts a private copy of the server for one test file.
const { spawn } = require('child_process');
const fs = require('fs');
const net = require('net');
const os = require('os');
const path = require('path');

const SENDER = 'sender-test-key-1';
const DEVICE = 'device-test-key-1';

const freePort = () => new Promise((resolve) => {
  const s = net.createServer().listen(0, () => { const { port } = s.address(); s.close(() => resolve(port)); });
});

async function startServer() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'desk-buddy-'));
  const port = await freePort();
  const url = `http://127.0.0.1:${port}`;
  let child;
  const run = () => new Promise((resolve, reject) => {
    // Only these variables are passed on, so real keys, Telegram and the real database stay out.
    child = spawn(process.execPath, [path.join(__dirname, '..', 'server.js')], {
      env: {
        PATH: process.env.PATH, SKIP_ENV_FILE: '1', SENDER_KEY: SENDER, DEVICE_KEY: DEVICE, PORT: String(port),
        DATA_FILE: path.join(dir, 'data.json'), DATABASE_URL: process.env.TEST_DATABASE_URL || '',
      },
    });
    let log = '';
    child.stdout.on('data', (d) => { log += d; if (log.includes('Running on port')) resolve(); });
    child.stderr.on('data', (d) => { log += d; });
    child.on('exit', () => reject(new Error(`server stopped:\n${log}`)));
  });
  const halt = () => new Promise((resolve) => { child.once('exit', resolve); child.kill(); });
  await run();

  const call = async (route, key, body, headers = {}) => {
    const r = await fetch(url + route, {
      method: body ? 'POST' : 'GET', headers: { 'x-key': key, ...headers }, body: body && JSON.stringify(body),
    });
    return { status: r.status, ...(await r.json()) };
  };
  return {
    url,
    sender: (route, body) => call(route, SENDER, body),
    device: (route, body, headers) => call(route, DEVICE, body, headers),
    call,
    note: async (id) => (await call('/api/status', SENDER)).messages.find((m) => m.id === id),
    restart: async () => { await halt(); await run(); },
    stop: async () => { await halt(); fs.rmSync(dir, { recursive: true, force: true }); },
  };
}

module.exports = { startServer, SENDER, DEVICE };
