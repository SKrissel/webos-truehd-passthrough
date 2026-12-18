// Drives the app with remote-control keys in headless Chromium against a simulated TV. SHOTS=<folder> saves pictures.
import { spawn } from 'node:child_process';
import { globSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const CHROME = process.env.CHROME || globSync(os.homedir() + '/.cache/ms-playwright/chromium_headless_shell-*/*/chrome-headless-shell')[0];
if (!CHROME) throw new Error('No headless Chromium found, set CHROME=/path/to/chrome');
const profile = mkdtempSync(os.tmpdir() + '/truehd-ui-');
const chrome = spawn(CHROME, ['--remote-debugging-port=0', '--user-data-dir=' + profile, '--window-size=1920,1080', '--hide-scrollbars', 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
const browser = await new Promise((resolve, reject) => {
  let text = '';
  chrome.stderr.on('data', d => { text += d; const m = /ws:\/\/(\S+?)\/devtools/.exec(text); if (m) resolve(m[1]); });
  chrome.on('exit', () => reject(new Error(text)));
});

// Replaces the Homebrew Channel. tv.status is what the script would print, tv.calls what the app asked for.
const fakeTv = `window.tv = { calls: [], log: LOG, fail: {}, status: Object.assign({ version: '1.1.0', state: 'off', supported: 'yes', autostart: 'off' }, SETUP) };
window.closed_ = false; window.close = () => { window.closed_ = true; };
if (!SETUP.noBridge) window.PalmServiceBridge = class { call(url, json) {
  const m = /^sh \\S*\\/app\\/init\\/truehd-ctl\\.sh (\\S+)(?: \\d+)?$/.exec(JSON.parse(json).command), c = m && m[1], s = tv.status;
  if (url !== 'luna://org.webosbrew.hbchannel.service/exec' || !c) throw new Error(json);
  tv.calls.push(c);
  let out = '', ok = true;
  if (tv.fail[c]) { out = 'ERROR: ' + tv.fail[c] + '\\n'; ok = false; }
  else if (c === 'status') out = Object.entries(s).map(e => e.join('=')).join('\\n') + '\\n';
  else if (c === 'log') out = tv.log;
  else if (c === 'on' || c === 'off') s.state = c;
  else if (c.startsWith('autostart-')) s.autostart = c.slice(10);
  else if (c.startsWith('notice-')) s.notice = c.slice(7);
  else if (c.startsWith('tracks-')) s.tracks = c.slice(7);
  const answer = SETUP.noRoot ? { returnValue: false, errorText: 'denied' } : { returnValue: ok, stdoutString: out };
  const reply = () => this.onservicecallback(JSON.stringify(answer));
  if (tv.hold && c !== 'status') tv.release = reply; else setTimeout(reply, 0);
} };`;

// a real log from the TV (test/sample-log.txt), ending with "switching on"
const SAMPLE_LOG = readFileSync(path.resolve(import.meta.dirname, 'sample-log.txt'), 'utf8');
let failed = 0;
async function page(name, setup, lang, steps) {
  const tab = await (await fetch(`http://${browser}/json/new?about:blank`, { method: 'PUT' })).json();
  const ws = new WebSocket(tab.webSocketDebuggerUrl);
  await new Promise(r => { ws.onopen = r; });
  let id = 0; const wait = {}; const errors = [];
  ws.onmessage = e => { const m = JSON.parse(e.data); if (m.id) wait[m.id](m); else if (m.method === 'Runtime.exceptionThrown') errors.push(m.params.exceptionDetails.exception.description); };
  const send = (method, params = {}) => new Promise(r => { wait[++id] = r; ws.send(JSON.stringify({ id, method, params })); });
  const js = async x => { const r = (await send('Runtime.evaluate', { expression: x, returnByValue: true, awaitPromise: true })).result; if (r.exceptionDetails) throw new Error(x + ': ' + r.exceptionDetails.exception.description); return r.result.value; };
  const until = async x => { for (let i = 0; i < 200; i++) { if (await js(x)) return true; await new Promise(r => setTimeout(r, 10)); } return false; };
  const key = async (code, k) => { for (const type of ['rawKeyDown', 'keyUp']) await send('Input.dispatchKeyEvent', { type, windowsVirtualKeyCode: code, key: k }); if (code === 13) await send('Input.dispatchKeyEvent', { type: 'char', text: '\r', windowsVirtualKeyCode: 13 }); };
  const check = async (what, x) => { const ok = await until(x); console.log(`  ${ok ? 'PASS' : 'FAIL'}  ${name}: ${what}`); if (!ok) { failed++; console.log('        ', await js('document.body.innerText'), await js('JSON.stringify(window.tv && tv.calls)')); } };
  const shot = async file => { if (process.env.SHOTS) { await new Promise(r => setTimeout(r, 250)); writeFileSync(path.join(process.env.SHOTS, file + '.png'), Buffer.from((await send('Page.captureScreenshot')).result.data, 'base64')); } };
  await send('Runtime.enable'); await send('Page.enable');
  await send('Emulation.setDeviceMetricsOverride', { width: 1920, height: 1080, deviceScaleFactor: 1, mobile: false });
  await send('Emulation.setLocaleOverride', { locale: lang });
  await send('Page.addScriptToEvaluateOnNewDocument', { source: `Object.defineProperty(navigator, 'language', { value: '${lang}' });` + fakeTv.replaceAll('SETUP', '(' + JSON.stringify(setup) + ')').replace('LOG', JSON.stringify(SAMPLE_LOG)) });
  await send('Page.navigate', { url: 'file://' + path.resolve(import.meta.dirname, '../app/index.html') });
  await until('document.readyState === "complete"');
  await steps({ js, key, check, shot, up: () => key(38, 'ArrowUp'), down: () => key(40, 'ArrowDown'), ok: () => key(13, 'Enter') });
  await check('nothing is cut off', `[...document.querySelectorAll('button,footer,#state,#log,#logTitle')].every(e => { const r = e.getBoundingClientRect(); return r.bottom <= 1080 && r.right <= 1920 && e.scrollWidth <= e.clientWidth + 1; })`);
  if (errors.length) { failed++; console.log('  FAIL ', name, errors); }
  await fetch(`http://${browser}/json/close/${tab.id}`);
}
const has = s => `document.body.innerText.includes(${JSON.stringify(s)})`;
const active = id => `document.getElementById('${id}').classList.contains('active')`;

try {
  await page('de', {}, 'de-DE', async p => {
    await p.check('starts switched off', has('TrueHD ist ausgeschaltet'));
    await p.shot('off');
    await p.js('tv.hold = true'); await p.ok();
    await p.check('shows progress', has('Wird eingeschaltet'));
    await p.ok(); await p.down(); await p.ok();
    await p.check('ignores keys meanwhile', `tv.calls.filter(c => c !== 'status' && c !== 'log').join() === 'on'`);
    await p.js('tv.hold = false; tv.release()');
    await p.check('is on', has('TrueHD wird durchgereicht') + ' && ' + active('power'));
    await p.check('track order is on', `${active('tracks')} && document.activeElement.id === 'tracks'`);
    await p.ok(); await p.check('track order off', `tv.status.tracks === 'off' && !${active('tracks')}`);
    await p.ok(); await p.check('track order on', `tv.status.tracks === 'on' && ${active('tracks')}`);
    await p.down(); await p.ok(); await p.check('autostart on', `tv.status.autostart === 'on' && ${active('autostart')}`);
    await p.ok(); await p.check('autostart off', `tv.status.autostart === 'off' && !${active('autostart')}`);
    await p.check('log is shown, newest line at the bottom', `${has('TrueHD is passed through. A restart')} && (l => l.scrollTop > 0 && l.scrollTop + l.clientHeight >= l.scrollHeight - 4)(document.getElementById('log'))`);
    await p.down(); await p.check('notice is on', `${active('notice')} && document.activeElement.id === 'notice'`);
    await p.ok(); await p.check('notice off', `tv.status.notice === 'off' && !${active('notice')}`);
    await p.ok(); await p.check('notice on', `tv.status.notice === 'on' && ${active('notice')}`);
    await p.down(); await p.check('then the explanation row', `document.activeElement.id === 'how'`);
    await p.ok(); await p.check('explanation replaces the log', `!document.getElementById('help').hidden && document.getElementById('log').hidden && document.activeElement.id === 'help' && ${has('Wie funktioniert das?')} && ${has('Bind-Mount')}`);
    await p.shot('help');
    await p.down(); await p.check('down scrolls the explanation', `document.getElementById('help').scrollTop > 0`);
    await p.key(461, 'GoBack'); await p.check('back brings the log back, app stays open', `document.getElementById('help').hidden && !document.getElementById('log').hidden && document.activeElement.id === 'how' && !closed_`);
    await p.down(); await p.check('log gets the focus', `document.activeElement.id === 'log'`);
    await p.shot('details');
    await p.js(`window.before = document.getElementById('log').scrollTop`); await p.up();
    await p.check('up scrolls the log', `document.activeElement.id === 'log' && document.getElementById('log').scrollTop < before`);
    await p.js(`document.getElementById('log').scrollTop = 0`); await p.up();
    await p.check('up at its top goes back to the rows', `document.activeElement.id === 'how'`);
    await p.up(); await p.up(); await p.up(); await p.up(); await p.ok(); await p.check('switches off', has('TrueHD ist ausgeschaltet'));
    await p.js(`tv.fail.on = 'mounting failed, everything was undone'`); await p.ok();
    await p.check('reports a failure', has('Das hat nicht geklappt') + ' && ' + has('everything was undone'));
    await p.key(461, 'GoBack'); await p.check('back closes', 'closed_');
  });
  await page('film', { state: 'on', autostart: 'on', last_start: 'x', last_seconds: '5640', last_atmos: '1', last_lost: '0' }, 'de-DE', async p => {
    await p.check('last film', has('Letzter Film: TrueHD Atmos, 1 h 34 min, kein Ton verloren')); await p.shot('on');
  });
  await page('en', { state: 'on', last_start: 'x', last_seconds: '47', last_atmos: '0', last_lost: '3' }, 'en-US', async p => {
    await p.check('english with losses', has('Last film: TrueHD, 47 s, 3 sound blocks lost')); await p.shot('en');
    for (let i = 0; i < 4; i++) await p.down();
    await p.ok(); await p.check('english explanation', has('How does it work?') + ' && ' + has('bind mounts')); await p.shot('en-help');
  });
  // the pictures for the README
  await page('readme', { state: 'on', autostart: 'on', last_start: 'x', last_seconds: '7740', last_atmos: '1', last_lost: '0' }, 'en-GB', async p => {
    await p.check('last film', has('Last film: TrueHD Atmos, 2 h 9 min, no sound lost')); await p.shot('readme-app');
    for (let i = 0; i < 4; i++) await p.down();
    await p.ok(); await p.check('explanation', has('What changes on the TV')); await p.shot('readme-help');
  });
  await page('decoded', { state: 'on', last_start: '', last_seconds: '0', last_atmos: '1', last_problem: 'decoded' }, 'en-GB', async p => {
    await p.check('decoded film explained', has('Last film: TrueHD Atmos, decoded by the TV, not passed through (TV speakers?)') + " && document.getElementById('dot').className === 'warn'");
  });
  await page('stuck', { state: 'on', last_start: 'x', last_seconds: '754', last_atmos: '1', last_problem: 'watchdog' }, 'de-DE', async p => {
    await p.check('stopped film explained', has('Letzter Film: TrueHD Atmos, 13 min, dann stumm, weil der Tonausgang hing'));
  });
  await page('blocked', { autostart: 'blocked' }, 'de-DE', async p => {
    await p.check('explains', has('Der letzte Start des TVs wurde unterbrochen')); await p.down(); await p.down(); await p.ok(); await p.check('allows again', `tv.calls.includes('autostart-on')`);
  });
  await page('unsupported', { supported: 'no' }, 'de-DE', async p => {
    await p.check('explains', has('Dieser TV wird nicht unterstützt')); await p.ok(); await p.check('cannot be switched on', `!tv.calls.includes('on')`); await p.shot('unsupported');
  });
  await page('foreign', { state: 'foreign', supported: 'unknown' }, 'de-DE', async p => { await p.check('test version', has('Die Testversion ist aktiv')); await p.ok(); await p.check('is replaced', `tv.calls.includes('on')`); });
  await page('starting', { autostart: 'on', waiting: '1' }, 'de-DE', async p => {
    await p.check('says it switches on shortly', has('Wird gleich eingeschaltet') + ' && ' + has('Der TV startet noch'));
    await p.ok(); await p.check('switches are locked meanwhile', `!tv.calls.includes('on')`);
    await p.shot('starting');
    await p.js(`tv.status.waiting = ''; tv.status.state = 'on'`); await new Promise(r => setTimeout(r, 3000));
    await p.check('looks again by itself', has('TrueHD wird durchgereicht'));
  });
  await page('no root', { noRoot: true }, 'de-DE', async p => { await p.check('explains', has('Kein Root-Zugriff')); });
  await page('browser', { noBridge: true }, 'de-DE', async p => { await p.check('explains', has('Kein Root-Zugriff')); });
} finally { chrome.kill(); await new Promise(r => chrome.once('close', r)); rmSync(profile, { recursive: true, force: true, maxRetries: 5 }); }
console.log(failed ? `${failed} FAILED` : 'ALL PASSED');
process.exit(failed ? 1 : 0);
