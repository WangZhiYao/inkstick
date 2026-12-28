// Host test for the TIME settings portal page script in
// modules/portal/web/time_portal.html (embedded via EMBED_TXTFILES /
// time_portal_page.h). Runs the extracted <script> in a Node vm with a fake
// DOM/fetch/virtual clock.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const pagePath = path.join(root, 'modules/portal/web/time_portal.html');
const source = fs.readFileSync(pagePath, 'utf8');

function extractScript(text) {
  const matches = [...text.matchAll(/<script>([\s\S]*?)<\/script>/g)];
  assert.equal(matches.length, 1, 'time_portal.html must contain one <script> block');
  return matches[0][1];
}

const script = extractScript(source);

function makeElement(name) {
  const classes = new Set();
  return {
    name,
    textContent: '',
    className: '',
    disabled: false,
    value: '',
    hidden: false,
    children: [],
    parentElement: null,
    attributes: {},
    setAttribute(key, value) {
      this.attributes[key] = String(value);
    },
    getAttribute(key) {
      return Object.prototype.hasOwnProperty.call(this.attributes, key)
        ? this.attributes[key]
        : null;
    },
    classList: {
      toggle(cls, force) {
        const add = force === undefined ? !classes.has(cls) : Boolean(force);
        if (add) classes.add(cls);
        else classes.delete(cls);
        return add;
      },
      contains(cls) {
        return classes.has(cls);
      },
    },
  };
}

function createDocument() {
  const elements = {
    '#status': makeElement('status'),
    '#offset': makeElement('offset'),
    '#offset-btn': makeElement('offset-btn'),
    '#offset-label': makeElement('offset-label'),
    '#offset-menu': makeElement('offset-menu'),
    '#ntp1': makeElement('ntp1'),
    '#ntp2': makeElement('ntp2'),
    '#refresh': makeElement('refresh'),
    '#refresh-btn': makeElement('refresh-btn'),
    '#refresh-label': makeElement('refresh-label'),
    '#refresh-menu': makeElement('refresh-menu'),
    '#save': makeElement('save'),
  };
  elements['#offset'].value = '480';
  elements['#offset-label'].textContent = 'UTC+08:00';
  elements['#offset-menu'].hidden = true;
  elements['#ntp1'].value = 'pool.ntp.org';
  elements['#ntp2'].value = 'ntp.aliyun.com';
  elements['#refresh'].value = '5';
  elements['#refresh-label'].textContent = '5 MIN';
  elements['#refresh-menu'].hidden = true;
  return {
    elements,
    querySelector(selector) {
      assert.ok(elements[selector], `unexpected selector ${selector}`);
      return elements[selector];
    },
  };
}

function createClock() {
  let now = 0;
  let nextId = 1;
  const timers = new Map();
  return {
    now() {
      return now;
    },
    pending() {
      return timers.size;
    },
    setTimeout(fn, delay) {
      const id = nextId++;
      timers.set(id, { at: now + (Number(delay) || 0), fn });
      return id;
    },
    clearTimeout(id) {
      timers.delete(id);
    },
    async flushMicrotasks() {
      for (let i = 0; i < 10; i++) {
        await new Promise((resolve) => setImmediate(resolve));
      }
    },
    async advance(ms) {
      const target = now + ms;
      await this.flushMicrotasks();
      for (;;) {
        let chosen = null;
        for (const [id, timer] of timers) {
          if (timer.at > target) continue;
          if (
            chosen === null ||
            timer.at < chosen.timer.at ||
            (timer.at === chosen.timer.at && id < chosen.id)
          ) {
            chosen = { id, timer };
          }
        }
        if (chosen === null) break;
        timers.delete(chosen.id);
        now = chosen.timer.at;
        chosen.timer.fn();
        await this.flushMicrotasks();
      }
      now = target;
      await this.flushMicrotasks();
    },
  };
}

function createFetch(handler) {
  const calls = [];
  const fetch = async (url, options = {}) => {
    calls.push({ url, options, body: options.body });
    const result = await handler(url, options);
    return {
      ok: result.ok !== undefined ? result.ok : true,
      status: result.status !== undefined ? result.status : 200,
      json: async () => result.json,
    };
  };
  fetch.calls = calls;
  return fetch;
}

function createPortal(handler) {
  const clock = createClock();
  const document = createDocument();
  const fetch = createFetch(handler);
  const context = vm.createContext({
    document,
    fetch,
    setTimeout: (fn, ms) => clock.setTimeout(fn, ms),
    clearTimeout: (id) => clock.clearTimeout(id),
  });
  vm.runInContext(script, context, { filename: 'time_portal_page.js' });
  return { clock, document, fetch, els: document.elements };
}

function nextInQueue(queue, indexRef) {
  const item = queue[Math.min(indexRef.value, queue.length - 1)];
  if (indexRef.value < queue.length) indexRef.value += 1;
  if (item instanceof Error) throw item;
  return item;
}

const statusCalls = (portal) =>
  portal.fetch.calls.filter((call) => call.url === '/time/status').length;
const saveCalls = (portal) =>
  portal.fetch.calls.filter((call) => call.url === '/time/save').length;

async function testPlaceholdersAndStaticSafety() {
  for (const placeholder of [
    '{{AP_SSID}}',
    '{{AP_PASSWORD}}',
    '{{PORTAL_URL}}',
    '{{OFFSET_VALUE}}',
    '{{OFFSET_LABEL}}',
    '{{OFFSET_OPTIONS}}',
    '{{REFRESH_VALUE}}',
    '{{REFRESH_LABEL}}',
    '{{REFRESH_OPTIONS}}',
    '{{NTP1}}',
    '{{NTP2}}',
  ]) {
    assert.ok(source.includes(placeholder), `missing placeholder ${placeholder}`);
  }
  assert.ok(!/<select\b/.test(source), 'uses custom pick controls, not native selects');
  assert.ok(source.includes('class="pick-btn"'), 'custom pick trigger exists');
  assert.ok(source.includes('class="tabs"'), 'setup portal tab bar');
  assert.ok(source.includes('href="/wifi"'), 'WIFI tab');
  assert.ok(source.includes('href="/time"'), 'TIME tab');
  assert.ok(script.includes("fetch('/time/status')"), 'polls the TIME status endpoint');
  assert.ok(!/console\.|localStorage|sessionStorage/.test(script), 'no console/storage');
  assert.ok(!/type="password"/.test(source), 'no password field on the time page');
  return 'template placeholders and static safety';
}

async function testSavePollsUntilSavedAndLocksForm() {
  const statusQueue = [
    { json: { active: true, save_pending: true, saved: false, timed_out: false, error: '' } },
    { json: { active: true, save_pending: false, saved: false, timed_out: false, error: '' } },
    { json: { active: true, save_pending: false, saved: true, timed_out: false, error: '' } },
  ];
  const statusIndex = { value: 0 };
  const portal = createPortal((url) => {
    if (url === '/time/save') return { json: { ok: true } };
    if (url === '/time/status') return nextInQueue(statusQueue, statusIndex);
    throw new Error(`unexpected fetch ${url}`);
  });
  portal.els['#offset'].value = '330';
  portal.els['#ntp1'].value = ' time.example.com ';
  portal.els['#ntp2'].value = ' ';
  portal.els['#refresh'].value = '15';
  await portal.els['#save'].onclick();
  await portal.clock.flushMicrotasks();

  assert.equal(saveCalls(portal), 1);
  const call = portal.fetch.calls.find((c) => c.url === '/time/save');
  assert.equal(call.options.method, 'POST');
  assert.equal(
    call.body,
    'offset=330&ntp1=time.example.com&ntp2=&refresh=15',
    'values are trimmed and form-encoded',
  );
  assert.match(portal.els['#status'].textContent, /SAVING/);
  assert.equal(portal.els['#save'].disabled, true);
  assert.equal(portal.clock.pending(), 1);

  await portal.clock.advance(250);
  assert.match(portal.els['#status'].textContent, /SAVING/);
  assert.equal(portal.clock.pending(), 1);

  await portal.clock.advance(500);
  await portal.clock.advance(1000);
  assert.match(portal.els['#status'].textContent, /SAVED/);
  assert.equal(portal.els['#status'].className, 'status on');
  assert.equal(portal.els['#save'].disabled, true);
  for (const selector of ['#offset', '#ntp1', '#ntp2', '#refresh']) {
    assert.equal(portal.els[selector].disabled, true, `${selector} locked after save`);
  }
  for (const selector of ['#offset-btn', '#refresh-btn']) {
    assert.equal(portal.els[selector].disabled, true, `${selector} locked after save`);
  }
  assert.equal(portal.clock.pending(), 0, 'saved stops polling');
  const seen = statusCalls(portal);
  await portal.clock.advance(5000);
  assert.equal(statusCalls(portal), seen, 'no polling after saved');
  return 'save polls until saved, shows SAVED, locks the form';
}

async function testCustomPicksSelectValues() {
  const portal = createPortal(() => {
    throw new Error('no fetch expected');
  });
  const option = makeElement('option-330');
  option.textContent = 'UTC+05:30';
  option.setAttribute('data-value', '330');
  option.parentElement = portal.els['#offset-menu'];
  portal.els['#offset-menu'].children = [option];

  assert.equal(portal.els['#offset-menu'].hidden, true);
  portal.els['#offset-btn'].onclick();
  assert.equal(portal.els['#offset-menu'].hidden, false, 'button opens menu');
  assert.equal(portal.els['#offset-btn'].getAttribute('aria-expanded'), 'true');
  portal.els['#offset-menu'].onclick({ target: option });
  assert.equal(portal.els['#offset'].value, '330', 'selection updates hidden value');
  assert.equal(portal.els['#offset-label'].textContent, 'UTC+05:30');
  assert.equal(portal.els['#offset-menu'].hidden, true, 'selection closes menu');
  assert.equal(portal.els['#offset-btn'].getAttribute('aria-expanded'), 'false');
  assert.equal(option.classList.contains('is-selected'), true);

  portal.els['#offset-btn'].onclick();
  portal.els['#offset-btn'].onclick();
  assert.equal(portal.els['#offset-menu'].hidden, true, 'second tap closes menu');
  return 'custom picks open, select, and close';
}

async function testApplyErrorUnlocksRetry() {
  const statusQueue = [
    { json: { active: true, save_pending: true, saved: false, timed_out: false, error: '' } },
    { json: { active: true, save_pending: false, saved: false, timed_out: false, error: 'SETTINGS NOT SAVED' } },
  ];
  const statusIndex = { value: 0 };
  const portal = createPortal((url) => {
    if (url === '/time/save') return { json: { ok: true } };
    if (url === '/time/status') return nextInQueue(statusQueue, statusIndex);
    throw new Error(`unexpected fetch ${url}`);
  });
  await portal.els['#save'].onclick();
  await portal.clock.advance(250);
  await portal.clock.advance(500);
  assert.equal(portal.els['#status'].textContent, 'SETTINGS NOT SAVED');
  assert.equal(portal.els['#status'].className, 'status err');
  assert.equal(portal.els['#save'].disabled, false, 'retry unlocked');
  assert.equal(portal.clock.pending(), 0, 'apply error stops polling');
  assert.equal(portal.els['#ntp1'].disabled, false);
  return 'apply error is shown and unlocks retry';
}

async function testPostErrorsClearBusy() {
  const results = [
    { json: { ok: false, error: 'INVALID NTP SERVER' } },
    { ok: false, status: 413, json: { ok: false, error: 'REQUEST TOO LARGE' } },
    new Error('network down'),
    { json: { ok: true } },
  ];
  let index = 0;
  const portal = createPortal((url) => {
    if (url === '/time/save') {
      const result = results[index++];
      if (result instanceof Error) throw result;
      return result;
    }
    if (url === '/time/status') {
      return { json: { active: true, saved: true, save_pending: false, timed_out: false, error: '' } };
    }
    throw new Error(`unexpected fetch ${url}`);
  });
  for (const expected of [/INVALID NTP SERVER/, /REQUEST TOO LARGE/, /REQUEST FAILED/]) {
    await portal.els['#save'].onclick();
    await portal.clock.flushMicrotasks();
    assert.match(portal.els['#status'].textContent, expected);
    assert.equal(portal.els['#save'].disabled, false);
    assert.equal(portal.clock.pending(), 0);
  }
  // Last submit succeeds and starts polling.
  await portal.els['#save'].onclick();
  await portal.clock.flushMicrotasks();
  assert.equal(saveCalls(portal), 4);
  assert.equal(portal.clock.pending(), 1);
  return 'POST/network errors clear busy and allow retry';
}

async function testLocalValidation() {
  let saves = 0;
  const portal = createPortal((url) => {
    if (url === '/time/save') {
      saves += 1;
      return { json: { ok: false, error: 'INVALID NTP SERVER' } };
    }
    throw new Error(`unexpected fetch ${url}`);
  });
  portal.els['#ntp1'].value = '   ';
  await portal.els['#save'].onclick();
  await portal.clock.flushMicrotasks();
  assert.match(portal.els['#status'].textContent, /ENTER AN NTP SERVER/);
  assert.equal(saves, 0, 'empty NTP server rejected before POST');
  assert.equal(portal.els['#save'].disabled, false);
  // ntp2 is optional and may be empty.
  portal.els['#ntp1'].value = 'pool.ntp.org';
  portal.els['#ntp2'].value = '';
  await portal.els['#save'].onclick();
  await portal.clock.flushMicrotasks();
  assert.equal(saves, 1);
  assert.equal(
    portal.fetch.calls[0].body,
    'offset=480&ntp1=pool.ntp.org&ntp2=&refresh=5',
  );
  return 'empty primary rejected locally; optional secondary allowed';
}

async function testTimeoutAndClosed() {
  for (const [state, expected] of [
    [{ active: true, save_pending: false, saved: false, timed_out: true, error: '' }, /TIMED OUT/],
    [{ active: false, save_pending: false, saved: false, timed_out: false, error: '' }, /SETUP CLOSED/],
  ]) {
    const portal = createPortal((url) => {
      if (url === '/time/save') return { json: { ok: true } };
      if (url === '/time/status') return { json: state };
      throw new Error(`unexpected fetch ${url}`);
    });
    await portal.els['#save'].onclick();
    await portal.clock.advance(250);
    assert.match(portal.els['#status'].textContent, expected);
    assert.equal(portal.els['#status'].className, 'status err');
    assert.equal(portal.els['#save'].disabled, false);
    assert.equal(portal.clock.pending(), 0);
  }
  return 'timed_out and inactive statuses stop polling and unlock';
}

async function testTransientStatusRetries() {
  const statusQueue = [
    new Error('temporary'),
    { json: { active: true, save_pending: false, saved: true, timed_out: false, error: '' } },
  ];
  const statusIndex = { value: 0 };
  const portal = createPortal((url) => {
    if (url === '/time/save') return { json: { ok: true } };
    if (url === '/time/status') return nextInQueue(statusQueue, statusIndex);
    throw new Error(`unexpected fetch ${url}`);
  });
  await portal.els['#save'].onclick();
  await portal.clock.advance(250);
  assert.equal(portal.clock.pending(), 1, 'transient status failure retries');
  assert.equal(portal.els['#save'].disabled, true);
  await portal.clock.advance(1500);
  assert.match(portal.els['#status'].textContent, /SAVED/);
  assert.equal(portal.clock.pending(), 0);
  return 'transient /time/status failure retries and recovers';
}

const tests = [
  testPlaceholdersAndStaticSafety,
  testSavePollsUntilSavedAndLocksForm,
  testApplyErrorUnlocksRetry,
  testPostErrorsClearBusy,
  testLocalValidation,
  testCustomPicksSelectValues,
  testTimeoutAndClosed,
  testTransientStatusRetries,
];

let failures = 0;
for (const test of tests) {
  try {
    const message = await test();
    console.log(`PASS ${test.name} — ${message}`);
  } catch (error) {
    failures += 1;
    console.error(`FAIL ${test.name} — ${error.message}`);
  }
}
if (failures !== 0) {
  console.error(`TIME portal JS tests failed (${failures})`);
  process.exit(1);
}
console.log(`All TIME portal JS tests passed (${tests.length} tests).`);
