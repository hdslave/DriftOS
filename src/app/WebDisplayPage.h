// Served from the executable so a stick needs no web root or third-party assets.
#pragma once

#include <string_view>

namespace app
{
inline constexpr std::string_view kWebDisplayPage = R"HTML(<!doctype html>
<html lang="en">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>DriftOS · Web Display</title>
<style>
:root{color-scheme:dark;--ink:#f1f4f5;--muted:#a7b2bb;--accent:#71ebd1;--edge:#34404b}
*{box-sizing:border-box}
[hidden]{display:none!important}
body{margin:0;background:#0e1216;color:var(--ink);font:15px/1.5 system-ui,sans-serif;
     display:grid;place-items:center;min-height:100vh;min-height:100dvh;padding:16px}
main{width:min(100%,1050px,calc((100dvh - 152px)*5/3));min-width:min(100%,315px)}
header,nav,footer,label{display:flex;align-items:center;gap:14px}
header{height:52px;margin-bottom:10px}
main:has(form:not([hidden])){max-width:415px}
svg{color:var(--accent)}
strong{font-size:21px;letter-spacing:-.6px}
#status{margin-left:auto;color:var(--muted);font:600 12px ui-monospace,monospace;letter-spacing:1.4px}
#status:before{content:"";display:inline-block;width:7px;height:7px;border-radius:50%;background:currentColor;margin-right:8px}
#status.live{color:var(--accent)}
button,input{font:inherit;border-radius:7px;padding:9px 15px;border:1px solid var(--edge);color:inherit;background:#202931}
button{cursor:pointer;font-weight:550}
button:hover{background:#2f3e48}
:focus-visible{outline:2px solid var(--accent);outline-offset:3px}
form{max-width:415px;margin:0 auto;background:#171e24;border:1px solid var(--edge);border-radius:16px;padding:30px}
h1{margin:0 0 6px;letter-spacing:-.7px;font-size:25px}
p{color:var(--muted);margin:0 0 22px}
label{font-size:13px;font-weight:600;margin-bottom:8px}
input{width:100%;margin-bottom:14px;font:22px ui-monospace,monospace;letter-spacing:6px;padding:13px;background:#0b1015}
form button{width:100%;background:var(--accent);border-color:transparent;color:#102724}
form button:hover{background:#9cf7e1}
#message{display:block;color:#ffba87;margin-top:12px}
#message:empty{display:none}
canvas{display:block;width:100%;height:auto;background:black;touch-action:none;user-select:none;cursor:crosshair;
       outline:1px solid var(--edge);box-shadow:0 10px 40px #0005}
canvas:fullscreen{width:100%;height:100%;object-fit:contain;outline:none}
footer{justify-content:center;flex-wrap:wrap;margin-top:20px;gap:8px 24px;font-size:13px;color:var(--muted)}
b{font-weight:550;color:var(--ink)}footer b{margin-right:5px}
@media(max-width:680px){body{padding:8px}header,nav{gap:8px}nav button{font-size:12px;padding:7px}form{padding:22px}
header svg{display:none}footer{font-size:12px}strong{font-size:18px}}
</style>
<main>
<header>
<svg width="32" height="26" viewBox="0 0 32 26" fill="none" aria-hidden="true">
<path d="M1 14H6L10 4L15 22L20 7L24 14H31" stroke="currentColor" stroke-width="3" stroke-linejoin="round"/></svg>
<strong>DriftOS</strong>
<span id="status" role="status">READY TO PAIR</span>
<nav hidden><button id="full">Full screen</button><button id="leave">Disconnect</button></nav>
</header>
<form>
<h1>Connect to your display</h1>
<p>On your sampler, find the code under<br><b>Utility › Display › Web Display</b>.</p>
<label for="code">8-digit code</label>
<input id="code" inputmode="numeric" autocomplete="off" maxlength="8" pattern="[0-9]{8}" required autofocus>
<button>Connect</button><span id="message" role="alert"></span>
</form>
<section hidden>
<canvas width="800" height="480" aria-label="DriftOS live touch screen"></canvas>
<footer><span><b>Click</b>Tap</span><span><b>Drag</b>Slide</span>
<span><b>Wheel</b>Turn selector</span><span><b>Right-click</b>Press selector</span></footer>
</section>
</main>
<script>
'use strict';
const find = s => document.querySelector(s);
const form = find('form'), code = find('#code'), canvas = find('canvas'), statusText = find('#status');
const ctx = canvas.getContext('2d', {alpha:false});
const client = Array.from(crypto.getRandomValues(new Uint32Array(4)), n => n.toString(16)).join('-');
let session = null, pointer = null, position = '', wheel = 0, lastWheel = 0;
function statusLabel(text) {
  statusText.textContent = text;
  statusText.classList.toggle('live', text === 'LIVE');
}
function disconnect(message = '') {
  if (document.fullscreenElement) document.exitFullscreen();
  session = pointer = null;
  ctx.clearRect(0,0,800,480);
  find('section').hidden = find('nav').hidden = true;
  form.hidden = false;
  form.querySelector('button').disabled = false;
  find('#message').textContent = message;
  code.value = '';
  code.focus();
  statusLabel('READY TO PAIR');
}
async function request(s, path, headers) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 2500);
  try {
    const response = await fetch(path, {method:'POST', cache:'no-store', credentials:'omit',
      signal:controller.signal, headers:{'X-Drift-Code':s.pin,'X-Drift-Client':client,...headers}});
    if (session !== s) return;
    if (!response.ok) {
      const why = {403:'Check the code on the sampler.',409:'Another tab is connected. Try again in a moment.',
                   429:'Wait a second and try again.'};
      disconnect(why[response.status] || 'Connection interrupted. Please reconnect.');
      return;
    }
    const data = response.status === 200 ? await response.arrayBuffer() : null;
    if (session === s) return {data, frame:response.headers.get('X-Drift-Frame')};
  } catch {
    if (session === s) disconnect('Connection lost. Check the Ethernet cable and browser address.');
  } finally { clearTimeout(timer); }
}
async function refresh(s) {
  if (s !== session) return;
  const result = await request(s, '/frame', {'X-Drift-Frame':s.frame});
  if (!result || s !== session) return;
  if (result.data) {
    if (result.data.byteLength !== 800*480*4) return disconnect('Incomplete display frame.');
    ctx.putImageData(new ImageData(new Uint8ClampedArray(result.data),800,480),0,0);
    s.frame = result.frame;
    form.hidden = true;
    find('section').hidden = find('nav').hidden = false;
    statusLabel('LIVE');
  }
  setTimeout(() => refresh(s), document.hidden ? 500 : 35);
}
form.onsubmit = e => {
  e.preventDefault();
  if (session) return;
  find('#message').textContent = '';
  form.querySelector('button').disabled = true;
  session = {pin:code.value, frame:'0', queue:[], sending:false};
  code.value = '';
  statusLabel('PAIRING');
  refresh(session);
};
find('#leave').onclick = () => disconnect();
find('#full').hidden = !document.fullscreenEnabled;
find('#full').onclick = () => canvas.requestFullscreen();
async function send(action) {
  const s = session;
  if (!s) return;
  // Serialize the edges of every gesture. Only the latest unsent motion matters.
  const q = s.queue;
  if (action.startsWith('move ') && q.length && q[q.length-1].startsWith('move ')) q.pop();
  if (q.length >= 32) return disconnect('Input delayed. Please reconnect.');
  q.push(action);
  if (s.sending) return;
  s.sending = true;
  while (q.length && session === s) await request(s, '/input', {'X-Drift-Input':q.shift()});
  s.sending = false;
}
function point(e, clamp) {
  const r = canvas.getBoundingClientRect(), scale = Math.min(r.width/800, r.height/480);
  const x = Math.floor((e.clientX-r.left-r.width/2)/scale+400);
  const y = Math.floor((e.clientY-r.top-r.height/2)/scale+240);
  if (!clamp && (x<0 || x>=800 || y<0 || y>=480)) return '';
  return Math.min(799,Math.max(0,x))+' '+Math.min(479,Math.max(0,y));
}
canvas.oncontextmenu = e => e.preventDefault();
canvas.onpointerdown = e => {
  if (pointer !== null || !point(e,false)) return;
  e.preventDefault();
  if (e.button === 2) return send('click');
  if (e.button !== 0) return;
  pointer = e.pointerId;
  canvas.setPointerCapture(pointer);
  position = point(e,true);
  send('down '+position);
};
canvas.onpointermove = e => {
  if (pointer !== e.pointerId) return;
  if (!(e.buttons & 1)) return lift();
  const next = point(e,true);
  if (next !== position) send('move '+(position=next));
};
function lift() {
  if (pointer === null) return;
  pointer = null;
  send('up '+position);
}
canvas.onpointerup = e => {
  if (e.pointerId === pointer) {
    position = point(e,true);
    lift();
  }
};
canvas.onlostpointercapture = canvas.onpointercancel = e => { if (e.pointerId === pointer) lift(); };
window.addEventListener('blur', lift);
window.addEventListener('pagehide', lift);
document.addEventListener('visibilitychange', () => { if (document.hidden) lift(); });
setInterval(() => { if (pointer !== null) send('hold'); }, 300);
canvas.addEventListener('wheel', e => {
  if (e.ctrlKey || !point(e,false) || !e.deltaY) return;
  e.preventDefault();
  if (e.timeStamp-lastWheel > 180 || wheel*e.deltaY < 0) wheel = 0;
  lastWheel = e.timeStamp;
  // A discrete wheel event is one detent. Accumulate smaller trackpad movements.
  wheel += e.deltaY;
  if (e.deltaMode || Math.abs(wheel) >= 40) {
    send('turn '+(-Math.sign(wheel)));
    wheel = 0;
  }
}, {passive:false});
</script>
</html>)HTML";
} // namespace app
