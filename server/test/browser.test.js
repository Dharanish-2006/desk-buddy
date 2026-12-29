const { test, before, after } = require('node:test');
const assert = require('node:assert/strict');
const { startServer, SENDER, DEVICE } = require('./helpers');

let chromium;
try { ({ chromium } = require('playwright')); } catch {}
const skip = chromium ? false : 'Playwright is not installed';

let s, browser, context;
const errors = [];
before(async () => {
  if (skip) return;
  s = await startServer();
  browser = await chromium.launch();
  context = await browser.newContext({ serviceWorkers: 'block' });
  // Outside fonts and libraries are not needed and may be unreachable.
  await context.route((u) => u.hostname !== '127.0.0.1', (r) => r.abort());
});
after(async () => { await browser?.close(); await s?.stop(); });

const open = async (route, storeKey, value) => {
  const page = await context.newPage();
  page.on('pageerror', (e) => errors.push(e.message));
  await page.goto(s.url + route);
  await page.evaluate(([k, v]) => localStorage.setItem(k, v), [storeKey, value]);
  await page.reload();
  return page;
};
const post = async (text) => (await s.sender('/api/message', { text })).id;

test('website: previewing a note does not mark it as seen', { skip }, async () => {
  const id = await post('for her eyes');
  const page = await open('/', 'desk-buddy-sender-key', SENDER);
  await page.waitForSelector('#history article');
  await page.evaluate(() => { simHold(); simHold(); });
  await page.waitForTimeout(3600);
  assert.match(await page.innerText('#screen'), /for her eyes/);
  assert.equal((await s.note(id)).read, false);
  await page.close();
});

test('website: edit and delete an unopened note', { skip }, async () => {
  const id = await post('mistkae');
  const page = await open('/', 'desk-buddy-sender-key', SENDER);
  await page.click(`[data-edit="${id}"]`);
  assert.equal(await page.inputValue('#text'), 'mistkae');
  await page.fill('#text', 'mistake fixed');
  await page.click('#sendButton');
  await page.waitForSelector('#out.ok');
  const fixed = (await s.sender('/api/status')).messages.find((m) => m.text === 'mistake fixed');
  assert.ok(fixed);
  assert.equal(await s.note(id), undefined);
  page.once('dialog', (d) => d.accept());
  await page.click(`[data-delete="${fixed.id}"]`);
  await page.waitForSelector(`[data-delete="${fixed.id}"]`, { state: 'detached' });
  assert.equal(await s.note(fixed.id), undefined);
  await page.close();
});

test('website: a note opened during an edit is not overwritten', { skip }, async () => {
  const id = await post('she is quick');
  const page = await open('/', 'desk-buddy-sender-key', SENDER);
  await page.click(`[data-edit="${id}"]`);
  await s.device('/api/device/read', { id });
  await page.fill('#text', 'too late');
  await page.click('#sendButton');
  await page.waitForSelector('#out.bad');
  assert.equal((await s.note(id)).text, 'she is quick');
  assert.equal(await page.inputValue('#text'), 'too late');
  assert.equal(await page.innerText('#sendButton'), 'Send note');
  await page.close();
});

test('website: shows her replies, newest first', { skip }, async () => {
  await s.device('/api/device/tap', { kind: 'miss' });
  await s.device('/api/device/tap', { kind: 'busy' });
  const page = await open('/', 'desk-buddy-sender-key', SENDER);
  await page.waitForSelector('#replies time');
  const rows = await page.locator('#replies li span').allInnerTexts();
  assert.deepEqual(rows.slice(0, 2), ["don't call me", 'miss you']);
  await page.close();
});

test('website: sad eyes return to normal', { skip }, async () => {
  const page = await open('/', 'desk-buddy-sender-key', SENDER);
  const moods = await page.evaluate(() => {
    const now = Date.now();
    Object.assign(state, { screen: 'EYES', mood: 'NORMAL', lastTouchAt: now - 60000 });
    drawScreen();
    const first = state.mood;
    state.moodAt = now - 20001;
    drawScreen();
    drawScreen();
    return [first, state.mood];
  });
  assert.deepEqual(moods, ['SAD', 'NORMAL']);
  await page.close();
});

const leave = (page) => page.evaluate(() => {
  Object.defineProperty(document, 'hidden', { get: () => true, configurable: true });
  document.dispatchEvent(new Event('visibilitychange'));
});

const hold = async (page) => {
  await page.mouse.move(100, 100);
  await page.mouse.down();
  await page.waitForSelector('#menu', { state: 'visible' });
  await page.mouse.up();
};
const pick = async (page, item) => { await hold(page); await page.click(`[data-do="${item}"]`); };

test('website: hold opens the menu, tap moves, hold chooses', { skip }, async () => {
  const page = await open('/', 'desk-buddy-sender-key', SENDER);
  await page.goto(s.url + '/#preview');
  await page.evaluate(() => { state.screen = 'EYES'; simHold(); simTap(); });
  assert.match(await page.innerText('#screen'), /Miss you/);
  await page.evaluate(() => simHold());
  assert.equal(await page.evaluate(() => state.mood), 'HAPPY');
  await page.close();
});

test('phone: leaving or touching while a note loads shows nothing', { skip }, async () => {
  const id = await post('private words');
  for (const interrupt of [leave, (page) => page.mouse.click(100, 100)]) {
    const page = await open('/pocket', 'pocket-key', DEVICE);
    await page.route('**/api/device/inbox', async (r) => { await new Promise((done) => setTimeout(done, 1500)); await r.continue(); });
    await pick(page, 'note');
    await page.waitForTimeout(300);
    await interrupt(page);
    await page.waitForTimeout(2000);
    assert.equal(await page.isVisible('#note'), false);
    assert.equal((await s.note(id)).read, false);
    await page.close();
  }
});

test('phone: opens the note from the menu, and reports a wrong key', { skip }, async () => {
  const id = await post('hello you');
  const page = await open('/pocket', 'pocket-key', DEVICE);
  await pick(page, 'note');
  await page.waitForSelector('#note', { state: 'visible' });
  assert.match(await page.innerText('#note'), /hello you/);
  await page.waitForTimeout(300);
  assert.equal((await s.note(id)).read, true);
  await page.evaluate(() => { hide(); localStorage.setItem('pocket-key', 'wrong-key-123456'); });
  await pick(page, 'note');
  await page.waitForSelector('#mark:has-text("wrong key")');
  assert.equal(await page.isVisible('#note'), false);
  await page.close();
});

test('phone: menu replies are sent, and setup is in the menu', { skip }, async () => {
  const page = await open('/pocket', 'pocket-key', DEVICE);
  for (const kind of ['miss', 'call', 'busy']) {
    await pick(page, kind);
    await page.waitForSelector('#eyes.happy');
    assert.equal((await s.sender('/api/status')).taps[0].kind, kind);
    await page.evaluate(() => hide());
  }
  await pick(page, 'settings');
  assert.equal(await page.isVisible('#setup'), true);
  await page.close();
});

test('phone: tap shows the eyes, and leaving closes eyes and menu', { skip }, async () => {
  const page = await open('/pocket', 'pocket-key', DEVICE);
  await page.mouse.click(100, 100);
  await page.waitForSelector('#eyes', { state: 'visible' });
  await page.mouse.click(100, 100);
  await page.waitForSelector('#eyes.happy');
  await hold(page);
  await leave(page);
  assert.equal(await page.isVisible('#menu'), false);
  assert.equal(await page.isVisible('#eyes'), false);
  assert.equal(await page.isVisible('#clock'), true);
  await page.close();
});

test('no script errors on either page', { skip }, () => assert.deepEqual(errors, []));
