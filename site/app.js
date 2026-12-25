// The player: plays a clip and shows the subtitles the engine wrote for it.
const $ = id => document.getElementById(id);
const stage = $('stage'), wave = $('wave'), ctx = wave.getContext('2d'), audio = new Audio();
const tongues = [...document.querySelectorAll('[data-clip]')];
let clip = CLIPS[0], started = false;
audio.preload = 'none';

const at = (cues, t) => (cues.find(c => t >= c[0] && t < c[1]) || [0, 0, ''])[2];
const clock = t => `0:${String(Math.floor(t)).padStart(2, '0')}`;

function draw() {
  const r = devicePixelRatio || 1, w = wave.clientWidth, h = 44;
  if (wave.width !== Math.round(w * r)) { wave.width = Math.round(w * r); wave.height = h * r; }
  ctx.setTransform(r, 0, 0, r, 0, 0); ctx.clearRect(0, 0, w, h);
  const n = Math.min(clip.peaks.length, Math.floor(w / 4)), done = started ? audio.currentTime / clip.length : 0;
  for (let i = 0; i < n; i++) {
    const a = Math.floor(i * clip.peaks.length / n), b = Math.max(a + 1, Math.floor((i + 1) * clip.peaks.length / n));
    const v = Math.max(2, Math.max(...clip.peaks.slice(a, b)) / 99 * h);
    ctx.fillStyle = i / n < done ? '#ffdc2b' : '#6d6d68';
    ctx.fillRect(i * w / n, (h - v) / 2, Math.max(1.5, w / n - 1.5), v);
  }
}

function show() {
  const t = audio.currentTime;
  const s = at(clip.spoken, t).replace(/\n/g, /ja|zh/.test(clip.code) ? '' : ' '), e = at(clip.english, t).replace(/\n/g, ' ');
  if ($('spoken').textContent !== s) $('spoken').textContent = s;
  if ($('english').textContent !== e) $('english').textContent = e;
  if (started) $('hint').textContent = `${clip.name}, ${clock(t)} of ${clock(clip.length)}`;
  wave.setAttribute('aria-valuenow', Math.round(t / clip.length * 100));
  wave.setAttribute('aria-valuetext', clock(t));
  draw();
}
function tick() { show(); if (!audio.paused) requestAnimationFrame(tick); }

function choose(code, from = 0) {
  clip = CLIPS.find(c => c.code === code);
  tongues.forEach(b => b.setAttribute('aria-pressed', b.dataset.clip === code));
  $('spoken').lang = code;
  audio.src = `clips/${code}.m4a`;
  if (from) audio.currentTime = from;
  start();
}
function start() {
  started = true; stage.classList.add('on');
  audio.play().catch(e => { if (e.name !== 'AbortError') $('hint').textContent = 'This browser could not play the clip.'; });
}
tongues.forEach(b => b.addEventListener('click', () => choose(b.dataset.clip)));
$('play').addEventListener('click', () => !started ? choose('hi') : audio.paused ? start() : audio.pause());
for (const e of ['play', 'pause', 'ended']) audio.addEventListener(e, () => {
  stage.classList.toggle('playing', !audio.paused);
  $('play').setAttribute('aria-label', audio.paused ? `Play the ${clip.name} clip` : 'Pause');
  tick();
});
audio.addEventListener('ended', () => {            // back to the languages, ready for another
  started = false; stage.classList.remove('on');
  tongues.forEach(b => b.setAttribute('aria-pressed', false));
  $('hint').textContent = 'Pick another language.'; draw();
});
function seek(t) {
  t = Math.max(0, Math.min(clip.length - .1, t));
  if (!started) choose(clip.code, t); else { audio.currentTime = t; show(); }
}
wave.addEventListener('click', e => { const r = wave.getBoundingClientRect(); seek((e.clientX - r.left) / r.width * clip.length); });
wave.addEventListener('keydown', e => {
  const d = { ArrowRight: 3, ArrowUp: 3, ArrowLeft: -3, ArrowDown: -3 }[e.key];
  if (d) { e.preventDefault(); seek(audio.currentTime + d); }
});
new ResizeObserver(draw).observe(wave);

// The timing repair, on a minute and a half of one of the test films.
const SPAN = 90, pct = t => t / SPAN * 100 + '%';
const FAULTS = {
  late: { f: t => t + 3, fixed: 'Moved 3 seconds earlier.' },
  drift: { f: t => t * 1.07, fixed: 'Set back to the right speed.' },
  cut: { f: t => t < 42 ? t : t + 5, fixed: 'Second part moved on its own, by 5 seconds.' },
};
let fault = 'late';
const block = (box, [a, b], i) => { const e = document.createElement('i'); e.style.left = pct(a); e.style.width = pct(b - a); e.style.setProperty('--n', i); box.append(e); };
VOICE.forEach((v, i) => { block($('voices'), v, i); block($('subs'), v, i); });
function place(broken) {
  [...$('subs').children].forEach((e, i) => {
    const [a, b] = VOICE[i].map(broken ? FAULTS[fault].f : t => t);
    e.style.left = pct(a); e.style.width = pct(b - a);
  });
  $('subs').classList.toggle('bad', broken);
  $('repair').disabled = !broken;
  $('verdict').textContent = broken ? '' : FAULTS[fault].fixed;
}
document.querySelectorAll('[data-fault]').forEach(b => b.addEventListener('click', () => {
  fault = b.dataset.fault;
  document.querySelectorAll('[data-fault]').forEach(x => x.setAttribute('aria-pressed', x === b));
  place(true);
}));
$('repair').addEventListener('click', () => place(false));
place(true);

$('copy').addEventListener('click', async () => {
  try { await navigator.clipboard.writeText($('cmd').textContent); $('copy').textContent = 'Copied'; }
  catch { getSelection().selectAllChildren($('cmd')); $('copy').textContent = 'Selected, now press Ctrl+C'; }
  setTimeout(() => $('copy').textContent = 'Copy the commands', 2500);
});
