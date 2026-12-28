// Host test for the captive portal page script in modules/portal/web/portal.html
// (embedded into the firmware via EMBED_TXTFILES / portal_page.h).
//
// Extracts the single <script> block from the HTML template and runs it in a
// Node vm with a fake DOM, fake fetch and a virtual clock. Proves the poll
// state machine fixes:
//   - connecting/setup keep polling; connected stops polling;
//   - failed stops polling, shows status.error and clears busy so retry works;
//   - /connect errors (busy, 413, network) are shown and unlock the button;
//   - scan errors are visible and not overwritten by the setup poll;
//   - success leads to connected; passwords are never logged; placeholders and
//     full (untrimmed) SSID/password bytes are preserved.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const pagePath = path.join(root, 'modules/portal/web/portal.html');
const html = fs.readFileSync(pagePath, 'utf8');

function extractScript(source) {
  const matches = [...source.matchAll(/<script>([\s\S]*?)<\/script>/g)];
  assert.equal(matches.length, 1, 'portal.html must contain exactly one <script> block');
  return matches[0][1];
}

const script = extractScript(html);

// ---------------------------------------------------------------------- fakes

function makeElement(name) {
  return {
    name,
    textContent: '',
    className: '',
    disabled: false,
    value: '',
    type: '',
    innerHTML: '',
    children: [],
    focused: false,
    onclick: null,
    appendChild(child) {
      this.children.push(child);
    },
    focus() {
      this.focused = true;
    },
  };
}

function createDocument() {
  const elements = {
    '#status': makeElement('status'),
    '#nets': makeElement('nets'),
    '#go': makeElement('go'),
    '#ssid': makeElement('ssid'),
    '#pass': makeElement('pass'),
  };
  return {
    elements,
    querySelector(selector) {
      assert.ok(elements[selector], `unexpected selector ${selector}`);
      return elements[selector];
    },
    createElement(tag) {
      return makeElement(tag);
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

// fetch mock: handler(url, options) returns {json, ok?, status?} or throws.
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
  const sandbox = {
    document,
    fetch,
    setTimeout: (fn, ms) => clock.setTimeout(fn, ms),
    clearTimeout: (id) => clock.clearTimeout(id),
  };
  const context = vm.createContext(sandbox);
  vm.runInContext(script, context, { filename: 'portal_page.js' });
  return { clock, document, fetch, els: document.elements };
}

// Simple queue where the last response repeats if polled again.
function nextInQueue(queue, indexRef) {
  const item = queue[Math.min(indexRef.value, queue.length - 1)];
  if (indexRef.value < queue.length) indexRef.value += 1;
  if (item instanceof Error) throw item;
  return item;
}

const statusCalls = (portal) => portal.fetch.calls.filter((c) => c.url === '/status').length;
const connectCalls = (portal) => portal.fetch.calls.filter((c) => c.url === '/connect').length;

// ---------------------------------------------------------------------- tests

async function testConnectingPollsConnectedStops() {
  const statusQueue = [
    { json: { phase: 'setup' } },
    { json: { phase: 'setup' } },
    { json: { phase: 'connecting', ssid: 'HomeNet' } },
    { json: { phase: 'connecting', ssid: 'HomeNet' } },
    { json: { phase: 'connected', ssid: 'HomeNet', ip: '192.168.1.42' } },
  ];
  const statusIndex = { value: 0 };
  let connectCount = 0;
  const portal = createPortal((url) => {
    if (url === '/scan') {
      return { json: { networks: [{ ssid: 'HomeNet', rssi: -52 }] } };
    }
    if (url === '/status') return nextInQueue(statusQueue, statusIndex);
    if (url === '/connect') {
      connectCount += 1;
      return { json: { ok: true } };
    }
    throw new Error(`unexpected fetch ${url}`);
  });

  // Initial page load: scan + setup poll; setup schedules the next poll.
  await portal.clock.advance(0);
  assert.equal(portal.fetch.calls.filter((c) => c.url === '/scan').length, 1);
  assert.equal(statusCalls(portal), 1);
  assert.equal(portal.clock.pending(), 1, 'setup state must schedule the next poll');
  assert.equal(portal.els['#go'].disabled, false);
  assert.equal(portal.els['#nets'].children.length, 1);
  assert.equal(portal.els['#nets'].children[0].textContent, 'HomeNet  ·  -52 dBm');
  // Picking a scanned network fills the input (without trimming spaces).
  portal.els['#nets'].children[0].onclick();
  assert.equal(portal.els['#ssid'].value, 'HomeNet');
  assert.equal(portal.els['#pass'].focused, true);
  // Setup polling continues while idle.
  await portal.clock.advance(1000);
  assert.equal(statusCalls(portal), 2, 'setup keeps polling');
  assert.equal(portal.clock.pending(), 1);

  // Submit: /connect returns ok, busy is locked, status poll is scheduled.
  portal.els['#ssid'].value = 'HomeNet';
  portal.els['#pass'].value = 'password123';
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  assert.equal(connectCount, 1);
  const connectCall = portal.fetch.calls.find((c) => c.url === '/connect');
  assert.equal(connectCall.options.method, 'POST');
  assert.equal(connectCall.body, 'ssid=HomeNet&pass=password123');
  assert.match(portal.els['#status'].textContent, /CONNECTING/);
  assert.equal(portal.els['#go'].disabled, true);
  assert.equal(portal.clock.pending(), 1, 'submit schedules a status poll');

  // First connecting poll at +400 ms; connecting MUST keep polling.
  await portal.clock.advance(400);
  assert.match(portal.els['#status'].textContent, /CONNECTING/);
  assert.equal(portal.clock.pending(), 1, 'connecting must schedule the next poll');
  const pollsBefore = statusCalls(portal);
  await portal.clock.advance(1000);
  assert.equal(statusCalls(portal), pollsBefore + 1, 'poll fired again while connecting');
  assert.match(portal.els['#status'].textContent, /CONNECTING/);
  assert.equal(portal.clock.pending(), 1, 'still polling after a connecting reply');

  // Next poll reports connected: status shows SSID/IP, polling stops.
  await portal.clock.advance(1000);
  assert.match(portal.els['#status'].textContent, /CONNECTED/);
  assert.match(portal.els['#status'].textContent, /HomeNet/);
  assert.match(portal.els['#status'].textContent, /192\.168\.1\.42/);
  assert.equal(portal.els['#status'].className, 'status on');
  assert.equal(portal.els['#go'].disabled, true);
  assert.equal(portal.clock.pending(), 0, 'connected must stop polling');
  const fetchesAtConnected = portal.fetch.calls.length;
  await portal.clock.advance(10000);
  assert.equal(portal.fetch.calls.length, fetchesAtConnected, 'no polls after connected');
  assert.equal(portal.clock.pending(), 0);
  return 'connecting kept polling; connected stopped polling';
}

async function testFailedResetsBusyAndAllowsRetry() {
  const statusQueue = [
    { json: { phase: 'setup' } },
    { json: { phase: 'connecting' } },
    { json: { phase: 'failed', error: 'COULD NOT CONNECT' } },
    { json: { phase: 'connecting' } },
    { json: { phase: 'failed', error: 'CREDENTIALS NOT SAVED', ssid: 'HomeNet' } },
    { json: { phase: 'connecting' } },
    { json: { phase: 'connected', ssid: 'HomeNet', ip: '192.168.1.77' } },
  ];
  const statusIndex = { value: 0 };
  let connectCount = 0;
  const portal = createPortal((url) => {
    if (url === '/scan') return { json: { networks: [] } };
    if (url === '/status') return nextInQueue(statusQueue, statusIndex);
    if (url === '/connect') {
      connectCount += 1;
      return { json: { ok: true } };
    }
    throw new Error(`unexpected fetch ${url}`);
  });
  await portal.clock.advance(0);

  // Submit 1 -> connecting -> failed: error shown, busy cleared, polling stopped.
  portal.els['#ssid'].value = 'HomeNet';
  portal.els['#pass'].value = 'wrongpass';
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  assert.equal(portal.els['#go'].disabled, true);
  await portal.clock.advance(400); // connecting
  assert.equal(portal.clock.pending(), 1);
  await portal.clock.advance(1000); // failed
  assert.match(portal.els['#status'].textContent, /COULD NOT CONNECT/);
  assert.equal(portal.els['#status'].className, 'status err');
  assert.equal(portal.els['#go'].disabled, false, 'failed must clear busy/enable retry');
  assert.equal(portal.clock.pending(), 0, 'failed must stop polling');
  const pollsAtFail = statusCalls(portal);
  await portal.clock.advance(5000);
  assert.equal(statusCalls(portal), pollsAtFail, 'no polls after failed');
  assert.equal(portal.clock.pending(), 0);
  assert.equal(connectCount, 1);

  // Retry with a new password: resubmit must be accepted (busy was cleared).
  portal.els['#pass'].value = 'password123';
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  assert.equal(connectCount, 2, 'resubmit after failure reached /connect');
  assert.equal(portal.els['#go'].disabled, true);
  await portal.clock.advance(400); // connecting
  await portal.clock.advance(1000); // failed: credentials not saved
  assert.match(portal.els['#status'].textContent, /CREDENTIALS NOT SAVED/);
  assert.equal(portal.els['#go'].disabled, false, 'save failure also clears busy');
  assert.equal(portal.clock.pending(), 0);
  assert.equal(connectCount, 2);

  // Third submit succeeds -> connected, polling stops.
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  assert.equal(connectCount, 3);
  await portal.clock.advance(400); // connecting
  await portal.clock.advance(1000); // connected
  assert.match(portal.els['#status'].textContent, /CONNECTED/);
  assert.match(portal.els['#status'].textContent, /192\.168\.1\.77/);
  assert.equal(portal.els['#go'].disabled, true);
  assert.equal(portal.clock.pending(), 0, 'connected stops polling');
  return 'failed reset busy; retry reached connected';
}

async function testConnectErrorsClearBusyAndPreserveInput() {
  const statusQueue = [
    { json: { phase: 'setup' } },
    { json: { phase: 'connecting' } },
    { json: { phase: 'connected', ssid: ' My Net ', ip: '10.0.0.9' } },
  ];
  const statusIndex = { value: 0 };
  const connectResults = [
    { json: { ok: false, error: 'CONNECT IN PROGRESS' } }, // 200 ok:false
    { ok: false, status: 413, json: { ok: false, error: 'REQUEST TOO LARGE' } },
    new Error('network down'), // fetch rejects
    { json: { ok: true } },
  ];
  let connectIndex = 0;
  const portal = createPortal((url) => {
    if (url === '/scan') return { json: { networks: [] } };
    if (url === '/status') return nextInQueue(statusQueue, statusIndex);
    if (url === '/connect') {
      const result = connectResults[connectIndex++];
      if (result instanceof Error) throw result;
      return result;
    }
    throw new Error(`unexpected fetch ${url}`);
  });
  await portal.clock.advance(0);

  // Spaces in SSID/password are preserved byte-for-byte (no .trim()).
  portal.els['#ssid'].value = ' My Net ';
  portal.els['#pass'].value = ' pass word ';

  // 1) server says busy (ok:false) -> error shown, button unlocked.
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  assert.match(portal.els['#status'].textContent, /CONNECT IN PROGRESS/);
  assert.equal(portal.els['#go'].disabled, false);
  const firstBody = portal.fetch.calls.filter((c) => c.url === '/connect')[0].body;
  assert.equal(firstBody, 'ssid=%20My%20Net%20&pass=%20pass%20word%20');

  // 2) 413 JSON error -> visible, button unlocked.
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  assert.match(portal.els['#status'].textContent, /REQUEST TOO LARGE/);
  assert.equal(portal.els['#go'].disabled, false);

  // 3) fetch rejects -> REQUEST FAILED, button unlocked.
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  assert.match(portal.els['#status'].textContent, /REQUEST FAILED/);
  assert.equal(portal.els['#go'].disabled, false);

  // 4) success -> connecting -> connected (SSID echoed untrimmed from /status).
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  assert.equal(connectIndex, 4);
  assert.equal(portal.els['#go'].disabled, true);
  await portal.clock.advance(400); // connecting
  assert.equal(portal.clock.pending(), 1);
  await portal.clock.advance(1000); // connected
  assert.match(portal.els['#status'].textContent, /CONNECTED/);
  assert.match(portal.els['#status'].textContent, /My Net/);
  assert.equal(portal.els['#go'].disabled, true);
  assert.equal(portal.clock.pending(), 0);
  return 'connect errors visible with busy cleared; input preserved';
}

async function testEmptySsidIsRejectedLocally() {
  let connectCount = 0;
  const portal = createPortal((url) => {
    if (url === '/scan') return { json: { networks: [] } };
    if (url === '/status') return { json: { phase: 'setup' } };
    if (url === '/connect') {
      connectCount += 1;
      return { json: { ok: true } };
    }
    throw new Error(`unexpected fetch ${url}`);
  });
  await portal.clock.advance(0);
  portal.els['#ssid'].value = '';
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  assert.match(portal.els['#status'].textContent, /ENTER A NETWORK NAME/);
  assert.equal(portal.els['#go'].disabled, false);
  assert.equal(connectCount, 0);
  return 'empty SSID rejected before fetch';
}

async function testInitialStates() {
  // Loading the page while already connected: stop polling immediately.
  {
    const portal = createPortal((url) => {
      if (url === '/scan') return { json: { networks: [] } };
      if (url === '/status') {
        return { json: { phase: 'connected', ssid: 'HomeNet', ip: '192.168.1.9' } };
      }
      throw new Error(`unexpected fetch ${url}`);
    });
    await portal.clock.advance(0);
    assert.match(portal.els['#status'].textContent, /CONNECTED/);
    assert.equal(portal.els['#go'].disabled, true);
    assert.equal(portal.clock.pending(), 0, 'initial connected must not poll');
    const calls = portal.fetch.calls.length;
    await portal.clock.advance(5000);
    assert.equal(portal.fetch.calls.length, calls);
  }

  // Loading the page while connecting: keeps polling until connected.
  {
    const statusQueue = [
      { json: { phase: 'connecting' } },
      { json: { phase: 'connecting' } },
      { json: { phase: 'connected', ssid: 'HomeNet', ip: '192.168.1.10' } },
    ];
    const index = { value: 0 };
    const portal = createPortal((url) => {
      if (url === '/scan') return { json: { networks: [] } };
      if (url === '/status') return nextInQueue(statusQueue, index);
      throw new Error(`unexpected fetch ${url}`);
    });
    await portal.clock.advance(0);
    assert.match(portal.els['#status'].textContent, /CONNECTING/);
    assert.equal(portal.clock.pending(), 1);
    await portal.clock.advance(1000);
    assert.equal(statusCalls(portal), 2);
    assert.equal(portal.clock.pending(), 1);
    await portal.clock.advance(1000);
    assert.equal(statusCalls(portal), 3);
    assert.match(portal.els['#status'].textContent, /CONNECTED/);
    assert.equal(portal.clock.pending(), 0);
  }
  return 'initial connected stops; initial connecting polls to connected';
}

async function testScanErrorsVisibleAndSticky() {
  // /scan reports an error: visible in status and not overwritten by setup poll.
  {
    const portal = createPortal((url) => {
      if (url === '/scan') return { json: { networks: [], error: 'SCAN FAILED' } };
      if (url === '/status') return { json: { phase: 'setup' } };
      throw new Error(`unexpected fetch ${url}`);
    });
    await portal.clock.advance(0);
    assert.match(portal.els['#status'].textContent, /SCAN FAILED/);
    assert.equal(portal.els['#status'].className, 'status err');
    // Setup poll fires at +1000 ms; it must not replace the visible scan error
    // with "READY" (shownPhase logic).
    await portal.clock.advance(1000);
    assert.equal(statusCalls(portal), 2);
    assert.match(portal.els['#status'].textContent, /SCAN FAILED/);
    await portal.clock.advance(1000);
    assert.match(portal.els['#status'].textContent, /SCAN FAILED/);
  }

  // /scan fetch rejects: visible fallback error.
  {
    const portal = createPortal((url) => {
      if (url === '/scan') throw new Error('boom');
      if (url === '/status') return { json: { phase: 'setup' } };
      throw new Error(`unexpected fetch ${url}`);
    });
    await portal.clock.advance(0);
    assert.match(portal.els['#status'].textContent, /SCAN FAILED/);
    assert.equal(portal.els['#status'].className, 'status err');
  }

  // /scan rejected because STA is connecting: message visible.
  {
    const portal = createPortal((url) => {
      if (url === '/scan') return { json: { networks: [], error: 'CONNECT IN PROGRESS' } };
      if (url === '/status') return { json: { phase: 'setup' } };
      throw new Error(`unexpected fetch ${url}`);
    });
    await portal.clock.advance(0);
    assert.match(portal.els['#status'].textContent, /CONNECT IN PROGRESS/);
    await portal.clock.advance(1000);
    assert.match(portal.els['#status'].textContent, /CONNECT IN PROGRESS/);
  }
  return 'scan errors visible and sticky across setup polls';
}

async function testPortalGoneStopsPolling() {
  const statusQueue = [
    { json: { phase: 'setup' } },
    { json: { phase: 'connecting' } },
    { json: { phase: 'offline' } },
  ];
  const index = { value: 0 };
  const portal = createPortal((url) => {
    if (url === '/scan') return { json: { networks: [] } };
    if (url === '/status') return nextInQueue(statusQueue, index);
    if (url === '/connect') return { json: { ok: true } };
    throw new Error(`unexpected fetch ${url}`);
  });
  await portal.clock.advance(0);
  portal.els['#ssid'].value = 'HomeNet';
  portal.els['#pass'].value = 'password123';
  await portal.els['#go'].onclick();
  await portal.clock.flushMicrotasks();
  await portal.clock.advance(400); // connecting
  assert.equal(portal.clock.pending(), 1);
  await portal.clock.advance(1000); // offline: portal went away (cancelled/timeout)
  assert.match(portal.els['#status'].textContent, /CONNECTION LOST/);
  assert.equal(portal.els['#go'].disabled, false);
  assert.equal(portal.clock.pending(), 0, 'polling stops once the portal is gone');
  const calls = portal.fetch.calls.length;
  await portal.clock.advance(5000);
  assert.equal(portal.fetch.calls.length, calls);
  return 'portal-gone phase stops polling and unlocks the button';
}

async function testTransientStatusFailureRetries() {
  const statusQueue = [
    new Error('temporary wifi drop'),
    { json: { phase: 'setup' } },
    { json: { phase: 'setup' } },
  ];
  const index = { value: 0 };
  const portal = createPortal((url) => {
    if (url === '/scan') return { json: { networks: [] } };
    if (url === '/status') return nextInQueue(statusQueue, index);
    throw new Error(`unexpected fetch ${url}`);
  });
  await portal.clock.advance(0);
  assert.equal(statusCalls(portal), 1);
  // A failed status fetch must not kill polling: retry scheduled (1500 ms).
  assert.equal(portal.clock.pending(), 1, 'transient status failure schedules a retry');
  await portal.clock.advance(1500);
  assert.equal(statusCalls(portal), 2);
  assert.equal(portal.clock.pending(), 1);
  await portal.clock.advance(1000);
  assert.equal(statusCalls(portal), 3);
  return 'transient /status failure retries and recovers';
}

function testTemplateAndSafetyStatic() {
  // Placeholders are present for the root handler to substitute.
  assert.ok(html.includes('{{AP_SSID}}'), 'page must have an {{AP_SSID}} placeholder');
  assert.ok(html.includes('{{AP_PASSWORD}}'), 'page must have an {{AP_PASSWORD}} placeholder');
  assert.ok(html.includes('{{PORTAL_URL}}'), 'page must have a {{PORTAL_URL}} placeholder');
  assert.ok(html.includes('password {{AP_PASSWORD}}'), 'instructions show the setup password');
  assert.ok(html.includes('{{AP_SSID}} · password'), 'instructions show the setup AP SSID');
  assert.ok(html.includes('id="status"'), 'status line element');
  assert.ok(html.includes('id="nets"'), 'network list element');
  assert.ok(html.includes('id="ssid"'), 'SSID input');
  assert.ok(html.includes('id="pass"'), 'password input');
  assert.ok(html.includes('id="go"'), 'connect button');
  assert.ok(html.includes('class="tabs"'), 'setup portal tab bar');
  assert.ok(html.includes('href="/wifi"'), 'WIFI tab');
  assert.ok(html.includes('href="/time"'), 'TIME tab');

  // Never log the password (or anything) to the console, never persist creds.
  assert.ok(!/console\.\w+/.test(script), 'page script must not log to the console');
  assert.ok(!/localStorage|sessionStorage|document\.cookie/.test(script), 'no client storage');
  // SSID/password are sent verbatim via encodeURIComponent, never trimmed.
  assert.ok(script.includes('encodeURIComponent(ssid)'), 'SSID is URL-encoded');
  assert.ok(script.includes('encodeURIComponent(pass)'), 'password is URL-encoded');
  assert.ok(!/\.trim\(\)/.test(script), 'SSID must not be trimmed (full 32-byte SSID preserved)');
  // The password value is only read to build the POST body, never rendered.
  const passAssignments = script.match(/\$\('#pass'\)/g) || [];
  assert.ok(passAssignments.some((m) => m === "$('#pass')"), 'password element referenced');
  assert.ok(!/textContent\s*=\s*[^;]*pass\b/.test(script), 'password must not be rendered to the DOM');
  // The script must not hard-code the shared AP password; the template placeholder
  // in the hint is the only place it appears.
  assert.ok(!/lightday/.test(script), 'AP password must not be hard-coded in script');
  assert.ok(html.includes('lightday') === false || html.includes('{{AP_PASSWORD}}'));
  return 'placeholders, no console/storage, verbatim SSID/pass';
}

const results = [];
async function run(name, fn) {
  const detail = await fn();
  results.push(name);
  console.log(`PASS ${name}${detail ? ` — ${detail}` : ''}`);
}

await run('template_and_safety_static', testTemplateAndSafetyStatic);
await run('connecting_polls_connected_stops', testConnectingPollsConnectedStops);
await run('failed_resets_busy_allows_retry', testFailedResetsBusyAndAllowsRetry);
await run('connect_errors_clear_busy_preserve_input', testConnectErrorsClearBusyAndPreserveInput);
await run('empty_ssid_rejected_locally', testEmptySsidIsRejectedLocally);
await run('initial_states', testInitialStates);
await run('scan_errors_visible_sticky', testScanErrorsVisibleAndSticky);
await run('portal_gone_stops_polling', testPortalGoneStopsPolling);
await run('transient_status_failure_retries', testTransientStatusFailureRetries);

console.log(`All portal JS tests passed (${results.length} tests).`);
