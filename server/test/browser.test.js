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
  await page.evaluate(() => applyPattern('SSL'));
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

test('phone: leaving or touching while a note loads shows nothing', { skip }, async () => {
  const id = await post('private words');
  for (const interrupt of [leave, (page) => page.mouse.click(100, 100)]) {
    const page = await open('/pocket', 'pocket-key', DEVICE);
    await page.route('**/api/device/inbox', async (r) => { await new Promise((done) => setTimeout(done, 1500)); await r.continue(); });
    await page.evaluate(() => { run('SSL'); });
    await page.waitForTimeout(300);
    await interrupt(page);
    await page.waitForTimeout(2000);
    assert.equal(await page.isVisible('#note'), false);
    assert.equal((await s.note(id)).read, false);
    await page.close();
  }
});

test('phone: opens the note, and reports a wrong key', { skip }, async () => {
  const id = await post('hello you');
  const page = await open('/pocket', 'pocket-key', DEVICE);
  await page.evaluate(() => run('SSL'));
  assert.match(await page.innerText('#note'), /hello you/);
  await page.waitForTimeout(300);
  assert.equal((await s.note(id)).read, true);
  await page.evaluate(() => { hide(); localStorage.setItem('pocket-key', 'wrong-key-123456'); return run('SSL'); });
  assert.match(await page.innerText('#mark'), /wrong key/);
  assert.equal(await page.isVisible('#note'), false);
  await page.close();
});

test('phone: one tap shows the eyes, replies still work, and they go away', { skip }, async () => {
  const page = await open('/pocket', 'pocket-key', DEVICE);
  const tap = () => page.mouse.click(100, 100);
  await tap();
  await page.waitForSelector('#eyes', { state: 'visible' });
  assert.equal(await page.isVisible('#clock'), false);
  assert.equal(await page.isVisible('#note'), false);
  await tap();
  await tap();
  await page.waitForSelector('#eyes.happy');
  assert.equal((await s.sender('/api/status')).taps[0].kind, 'love');
  await leave(page);
  assert.equal(await page.isVisible('#eyes'), false);
  assert.equal(await page.isVisible('#clock'), true);
  await page.close();
});

test('phone: the eyes close by themselves and make way for a note', { skip }, async () => {
  await post('behind the eyes');
  const page = await open('/pocket', 'pocket-key', DEVICE);
  await page.evaluate(() => run('S'));
  await page.evaluate(() => run('SSL'));
  assert.equal(await page.isVisible('#eyes'), false);
  assert.match(await page.innerText('#note'), /behind the eyes/);
  await page.evaluate(() => { hide(); run('S'); });
  await page.waitForSelector('#eyes', { state: 'hidden', timeout: 12000 });
  assert.equal(await page.isVisible('#clock'), true);
  await page.close();
});

test('no script errors on either page', { skip }, () => assert.deepEqual(errors, []));
