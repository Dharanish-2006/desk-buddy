const { test, before, after } = require('node:test');
const assert = require('node:assert/strict');
const { startServer } = require('./helpers');

let s;
before(async () => { s = await startServer(); });
after(async () => { await s.stop(); });

const post = async (text, extra = {}) => (await s.sender('/api/message', { text, ...extra })).id;
const inbox = () => s.device('/api/device/inbox');
const tomorrow = () => new Date(Date.now() + 86400000).toISOString();

test('anyone can send but another visitor cannot change a note or peek at a scheduled one', async () => {
  const { id } = await s.call('/api/message', { text: 'hello' });
  assert.equal((await s.note(id)).mine, false);
  assert.equal((await s.sender('/api/message/delete', { id })).status, 404);
  assert.equal((await s.sender('/api/message', { replaces: id, text: 'changed' })).status, 404);
  const scheduled = await post('later', { unlockAt: tomorrow() });
  const other = await s.call('/api/status');
  assert.ok(!other.messages.some(m => m.id === scheduled));
  assert.ok(other.messages.every(m => !('author' in m)));
  assert.equal((await s.device('/api/device/inbox', undefined, { 'x-client': 'phone' })).id, id);
  await s.device('/api/device/read', { id });
});

test('pre-sharing notes and replies stay out of public APIs', { skip: !!process.env.TEST_DATABASE_URL }, async () => {
  const old = await startServer(true);
  try {
    const visitor = await old.sender('/api/status');
    assert.deepEqual(visitor.messages, []);
    assert.deepEqual(visitor.taps, []);
    assert.equal((await old.device('/api/device/inbox')).id, 0);
    const archive = await old.call('/api/status', undefined, { 'x-archive': 'archive-only' });
    assert.equal(archive.messages[0].text, 'archive');
    assert.equal(archive.messages[0].mine, false);
    assert.equal(archive.taps.length, 1);
  } finally { await old.stop(); }
});

test('phone polls do not count as the device checking in', async () => {
  await s.device('/api/device/inbox', undefined, { 'x-client': 'phone' });
  assert.equal((await s.sender('/api/status')).lastSeen, null);
  await inbox();
  assert.ok((await s.sender('/api/status')).lastSeen);
});

test('phone keyboard punctuation is kept and emoji are refused', async () => {
  const id = await post('I\u2019m yours \u2013 \u201ccaf\u00e9\u201d\u2026');
  assert.equal((await s.note(id)).text, 'I\'m yours - "cafe"...');
  assert.equal((await s.sender('/api/message', { text: 'hi \ud83d\ude18' })).status, 400);
});

test('only the opened note is marked opened', async () => {
  for (const m of (await s.sender('/api/status')).messages) {
    if (!m.read && !m.unlockAt) await s.device('/api/device/read', { id: m.id });
  }
  const older = await post('older');
  const newer = await post('newer');
  await s.device('/api/device/read', { id: newer });
  assert.equal((await s.note(older)).read, false);
  assert.ok((await s.note(newer)).readAt);
  assert.equal((await inbox()).id, older);
  await s.device('/api/device/read', { id: older });
  assert.equal((await inbox()).id, newer);
  assert.equal((await inbox()).unread, false);
});

test('a scheduled note stays hidden until its time', async () => {
  const before = (await inbox()).id;
  const id = await post('later', { unlockAt: tomorrow() });
  assert.equal((await inbox()).id, before);
  await s.device('/api/device/read', { id });
  assert.equal((await s.note(id)).read, false);
});

test('deleting an unopened note removes it from the device', async () => {
  const keep = await post('keep');
  const oops = await post('oops');
  assert.equal((await s.sender('/api/message/delete', { id: oops })).status, 200);
  assert.equal(await s.note(oops), undefined);
  assert.equal((await inbox()).id, keep);
  assert.equal((await s.sender('/api/message/delete', { id: oops })).status, 404);
});

test('an opened note cannot be deleted or edited', async () => {
  const id = await post('read me');
  await s.device('/api/device/read', { id });
  assert.equal((await s.sender('/api/message/delete', { id })).status, 409);
  assert.equal((await s.sender('/api/message', { text: 'changed', replaces: id })).status, 409);
  assert.equal((await s.note(id)).text, 'read me');
});

test('an edit reaches the device under a new id and keeps its place', async () => {
  const first = await post('tpyo');
  const second = await post('second');
  const fixed = await post('typo', { replaces: first });
  assert.notEqual(fixed, first);
  assert.equal(await s.note(first), undefined);
  assert.equal((await s.note(fixed)).text, 'typo');
  assert.equal((await inbox()).id, second);
});

test('editing a scheduled note can reschedule it or send it now', async () => {
  const id = await post('soon', { unlockAt: tomorrow() });
  const moved = await post('soon', { replaces: id, unlockAt: tomorrow() });
  assert.notEqual((await inbox()).id, moved);
  const now = await post('now', { replaces: moved });
  assert.equal((await inbox()).id, now);
});

test('a failed edit keeps the original', async () => {
  const id = await post('original');
  assert.equal((await s.sender('/api/message', { text: '', replaces: id })).status, 400);
  assert.equal((await s.note(id)).text, 'original');
});

test('changes survive a restart and a deleted id is not reused', async () => {
  const keep = await post('stays');
  const gone = await post('goes');
  await s.sender('/api/message/delete', { id: gone });
  await s.restart();
  assert.equal((await s.note(keep)).text, 'stays');
  assert.equal(await s.note(gone), undefined);
  assert.ok(await post('after restart') > gone);
});

const settle = () => new Promise((resolve) => setTimeout(resolve, 200));

test('one alert when she opens a note, without its text', async () => {
  const id = await post('secret words');
  await settle();
  s.alerts.length = 0;
  await s.device('/api/device/read', { id });
  await s.device('/api/device/read', { id });
  await settle();
  assert.deepEqual(s.alerts, ['Desk Buddy: a note was opened']);
});

test('concurrent read receipts send one alert', async () => {
  const id = await post('read once');
  s.alerts.length = 0;
  const responses = await Promise.all(Array.from({ length: 8 }, () => s.device('/api/device/read', { id })));
  assert.ok(responses.every(r => r.status === 200));
  await settle();
  assert.deepEqual(s.alerts, ['Desk Buddy: a note was opened']);
});

test('a rejected Postgres receipt stays unread and can be retried', { skip: !process.env.TEST_DATABASE_URL }, async () => {
  const { Client } = require('pg');
  const pg = new Client({ connectionString: process.env.TEST_DATABASE_URL });
  const id = await post('retry this receipt');
  assert.ok(Number.isSafeInteger(id));
  s.alerts.length = 0;
  await pg.connect();
  try {
    await pg.query('ALTER TABLE desk_buddy_messages ADD CONSTRAINT test_reject_read CHECK (id <> ' + id + ' OR NOT is_read)');
    try {
      assert.equal((await s.device('/api/device/read', { id })).status, 500);
      assert.equal((await s.note(id)).read, false);
    } finally {
      await pg.query('ALTER TABLE desk_buddy_messages DROP CONSTRAINT test_reject_read');
    }
  } finally {
    await pg.end();
  }
  assert.equal((await s.device('/api/device/read', { id })).status, 200);
  await settle();
  await s.restart();
  assert.ok((await s.note(id)).readAt);
  assert.deepEqual(s.alerts, ['Desk Buddy: a note was opened']);
});

test('malformed or unknown replies are refused', async () => {
  for (const kind of [['love'], 'nonsense', undefined]) {
    assert.equal((await s.device('/api/device/tap', { kind })).status, 400);
  }
});

test('simulator taps alert as tests and are not saved as her replies', async () => {
  const before = (await s.sender('/api/status')).taps;
  s.alerts.length = 0;
  await s.sender('/api/simulation/tap', { kind: 'miss' });
  await settle();
  assert.deepEqual((await s.sender('/api/status')).taps, before);
  await s.device('/api/device/tap', { kind: 'call' });
  await settle();
  assert.equal((await s.sender('/api/status')).taps[0].kind, 'call');
  assert.deepEqual(s.alerts, ['Desk Buddy (test): miss you', 'Desk Buddy: call me when you can']);
});

test('browser clients get Telegram acceptance and rejected alerts still save phone replies', async () => {
  const test = await s.sender('/api/simulation/tap', { kind: 'call' });
  assert.equal(test.telegram, 'accepted');
  s.rejectAlerts(true);
  try {
    const reply = await s.device('/api/device/tap', { kind: 'miss' }, { 'x-client': 'phone' });
    assert.equal(reply.telegram, 'failed');
    assert.equal((await s.sender('/api/status')).taps[0].kind, 'miss');
  } finally { s.rejectAlerts(false); }
});

test('repeated check-ins are not each written to storage', async () => {
  await s.restart();
  await inbox();
  const saved = (await s.sender('/api/status')).lastSeen;
  await settle();
  await inbox();
  assert.notEqual((await s.sender('/api/status')).lastSeen, saved);
  await s.restart();
  assert.equal((await s.sender('/api/status')).lastSeen, saved);
});
