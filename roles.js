// ¿Que rol le pongo a mi nodo?: sitio y consejo, el mismo mensaje visto por cada rol, y dos planes a la vez en la misma sierra.
(function () {
  const { Mesh, height, airtime, rng, W, H, SLOT, SNR_MIN } = Motor, $ = i => document.getElementById(i), calm = matchMedia('(prefers-reduced-motion: reduce)').matches;
  const co = (x, d = 1) => x.toFixed(d).replace('.', ',');
  // 1. Sitio
  const SITIOS = [
    ['cumbre', 'Una cumbre', 'ROUTER', 'Solo si es un sitio estratégico y lo has hablado con tu comunidad. Si no, déjalo en <b>CLIENT</b>; con <code>set_relay text</code> repetirá siempre los textos sin ser router.'],
    ['azotea', 'Una azotea despejada', 'CLIENT', 'Repite cuando hace falta y se calla cuando ya lo han hecho otros. Una azotea no es sitio para un ROUTER.'],
    ['andando', 'La mochila o el coche', 'CLIENT_MUTE', 'Envía y recibe igual, pero no repite: desde ahí abajo casi nunca ayudaría a nadie.'],
    ['casa', 'Dentro de casa', 'CLIENT_MUTE', 'Las paredes se comen la señal. Que repita el de la azotea.']];
  let sitio = 0;
  $('sitios').innerHTML = SITIOS.map(([, t], i) => `<button data-i="${i}"><canvas width="240" height="200" aria-hidden="true"></canvas>${t}</button>`).join('');
  function dibuja(cv, s, t) {
    const g = cv.getContext('2d'), N = matchMedia('(prefers-color-scheme: dark)').matches; g.setTransform(1, 0, 0, 1, 0, 0); g.clearRect(0, 0, 240, 200);
    if (s === 'casa') { const b = (c, x, y, w, h) => { g.fillStyle = c; g.fillRect(x, y, w, h); }; b('#e8d8d0', 40, 40, 160, 146); b('#b5533c', 30, 28, 180, 16); b(N ? '#ffd98a' : '#8794c4', 70, 68, 100, 80); b('#fff3ea', 117, 68, 6, 80); b('#fff3ea', 62, 146, 116, 9); b('#ece9f6', 138, 116, 22, 30); b('#26233f', 142, 130, 12, 12); b('#1d1a33', 154, 84, 3, 32); g.fillStyle = '#ff5a30'; g.beginPath(); g.arc(146, 123, 3, 0, 7); g.fill(); return; }
    const o = Object.create(Sierra.prototype); o.g = g; o.w = 240; o.h = 200; o.noche = N; o.pt = () => [s === 'cumbre' ? 125 : 115, 186]; o.k = () => s === 'andando' ? 2.7 : s === 'azotea' ? 2.05 : 1.8;
    o.nodo({ sitio: s, kind: s === 'cumbre' ? 'rep' : 'mano', id: '0011', x: 3, y: 0 }, t, {});
  }
  const iconos = t => [...$('sitios').children].forEach((b, i) => dibuja(b.firstChild, SITIOS[i][0], t));
  function pon(i) { sitio = i; [...$('sitios').children].forEach((b, k) => b.setAttribute('aria-pressed', k === i)); const [, , r, t] = SITIOS[i]; $('rolsi').innerHTML = `<strong>${r}</strong><p>${t}</p>`; [...$('carr').querySelectorAll('li')].forEach(l => l.classList.toggle('sel', l.dataset.r === r)); }

  // 2. Los carriles: cinco nodos en el mismo sitio oyen el mismo mensaje. Corre en el mismo motor que la sierra.
  const CAR = [['ROUTER', 'normal', 'ROUTER'], ['CLIENT', 'normal', 'CLIENT'], ['CLIENT', 'text', 'CLIENT con set_relay text'], ['ROUTER_LATE', 'normal', 'ROUTER_LATE'], ['CLIENT_MUTE', 'normal', 'CLIENT_MUTE']];
  let sen = -2, car = null, t0 = 0, semilla = 3;
  const BYTES = 60, DUR = airtime(BYTES), cw = s => Math.trunc((s + 20) * 5 / 30 + 3);
  function corre(ensena) {
    const ns = [{ role: 'CLIENT', relay: 'normal' }, ...CAR.map(c => ({ role: c[0], relay: c[1] }))].map((n, i) => ({ ...n, x: 500 + i, y: 300, kind: 'mano' })), ev = ns.map(() => ({ tx: [], calla: null })), m = new Mesh(ns, { seed: semilla++, on: (k, e) => { if (k === 'tx') ev[ns.indexOf(e.n)].tx.push([e.t0, e.t1]); if (k === 'cancel') ev[ns.indexOf(e.n)].calla = m.t; } });
    m.S = ns.map((_, i) => ns.map((_, j) => i === j ? -99 : !i || !j ? sen : 6)); m.send(ns[0]); m.run(30000); if (ensena > 0 && ev[2].calla === null) return corre(ensena - 1);
    const c = cw(sen), b = [2 * c * SLOT, (16 + 2 ** c) * SLOT], fin = Math.max(DUR + b[1], ...ev.flatMap(e => e.tx.map(x => x[1]))) * 1.02, p = x => (x / fin * 100).toFixed(2) + '%';
    car = { ev, fin, hecho: false }; t0 = performance.now();
    $('carr').innerHTML = `<li><b>Llega el mensaje</b><div class="pista"><div class="ve"><i class="tx o" style="left:0;width:${p(DUR)}"></i></div></div><span></span></li>` + CAR.map(([r, , n], i) => { const e = ev[i + 1], v = r === 'CLIENT_MUTE' ? null : r === 'ROUTER' ? [DUR, DUR + b[0]] : [DUR + 16 * SLOT, DUR + b[1]]; return `<li data-r="${n}"><b>${n}</b><div class="pista">${v ? `<i class="turno" style="left:${p(v[0])};width:${p(v[1] - v[0])}"></i>` : ''}<div class="ve">${e.tx.map(x => `<i class="tx" style="left:${p(x[0])};width:${p(x[1] - x[0])}"></i>`).join('')}${e.calla ? `<i class="ca" style="left:${p(e.calla)}"></i>` : ''}</div></div><span></span></li>`; }).join('')
      + `<li class="eje"><b></b><div class="pista">${[0, .25, .5, .75].map(f => `<u style="left:${f * 100}%">${co(fin * f / 1000)} s</u>`).join('')}</div><span></span></li>`;
    pon(sitio); if (calm) avanza(1);
  }
  function avanza(f) {
    const t = f * car.fin, L = $('carr').children; $('carr').style.setProperty('--f', (1 - f) * 100 + '%');
    CAR.forEach(([r], i) => { const e = car.ev[i + 1], x = e.tx[0], s = L[i + 1].lastChild, h = t < DUR ? '' : r === 'CLIENT_MUTE' ? 'Lo lee y no repite' : x && t >= x[0] ? (r === 'ROUTER' ? 'Repite el primero' : 'Repite a los ' + co(x[0] / 1000) + ' s') : e.calla && t >= e.calla ? 'Se calla: ya lo han repetido' : 'Espera su turno…'; if (s.textContent !== h) s.textContent = h; });
    if (f >= 1) car.hecho = true;
  }
  $('sen').oninput = e => { sen = +e.target.value; $('seno').textContent = (sen > 5 ? 'muy buena' : sen > 0 ? 'buena' : sen > -4 ? 'justa' : 'mala') + ', ' + String(sen).replace('-', '−') + ' dB'; corre(); };
  $('otra').onclick = () => corre(); $('sitios').onclick = e => { const b = e.target.closest('button'); if (b) pon(+b.dataset.i); };

  // 3. Dos planes a la vez
  const TW = 300, TH = 186, suelo = document.createElement('canvas'); suelo.width = TW; suelo.height = TH;
  { const g = suelo.getContext('2d'), im = g.createImageData(TW, TH), P = [[34, 52, 72], [52, 58, 98], [96, 88, 152], [214, 210, 240]]; for (let j = 0; j < TH; j++) for (let i = 0; i < TW; i++) { const x = i / TW * W, y = j / TH * H, h = height(x, y), sh = Math.max(-1, Math.min(1, ((height(x + 4, y) - height(x - 4, y)) + (height(x, y + 4) - height(x, y - 4)) * .8) / 110)), e = Math.min(2.99, h / 330), k = e | 0, u = e - k, l = 1 - sh * .42 - (h % 120 < 7 ? .1 : 0), o = (j * TW + i) * 4; for (let c = 0; c < 3; c++) im.data[o + c] = (P[k][c] + (P[k + 1][c] - P[k][c]) * u) * l; im.data[o + 3] = 255; } g.putImageData(im, 0, 0); }
  const nombres = Object.keys(Nodos.planes), lado = ['a', 'b'].map((s, i) => ({ s, cv: $('m' + s), sel: $('p' + s), out: $('o' + s), plan: nombres[i ? nombres.length - 1 : 0], fx: [], ti: null }));
  lado.forEach(d => { d.sel.innerHTML = nombres.map(k => `<option>${k}</option>`).join(''); d.sel.value = d.plan; d.sel.onchange = () => { d.plan = d.sel.value; lanza(); mide(); }; $('v' + d.s).onclick = () => { Malla.plan(d.plan); $('app').scrollIntoView({ behavior: calm ? 'auto' : 'smooth' }); }; });
  let turno = 0, fin = 0, vis = false, vc = false; const memo = new Map(), pos = () => Malla.nodos().filter(n => !n.off), llave = k => k + pos().map(n => [Math.round(n.hx ?? n.x), Math.round(n.hy ?? n.y)]).join('|');
  const clon = k => { const c = pos().map(n => ({ ...n, x: n.hx ?? n.x, y: n.hy ?? n.y, txoff: false })); Nodos.planes[k](c); return c; };
  function lanza() {
    turno++; fin = 0; for (const d of lado) { d.ns = clon(d.plan); d.fx = []; const m = d.m = new Mesh(d.ns, { seed: turno * 7, on: (k, e) => { const t = m.t; if (k === 'tx') d.fx.push({ k, n: e.n, t, d: 900 }); if (k === 'rx') d.fx.push({ k, a: e.f.relay, n: e.n, t, d: 1e9 }); if (k === 'coll') d.fx.push({ k, n: e.m, t, d: 700 }); } }); const h = d.ns.filter(n => n.kind === 'mano'), f = h.length ? h : d.ns; d.p = f.length > 1 || d.ns.length > 1 ? m.send(f[turno % f.length]) : null; }
    if (calm) for (const d of lado) d.m.run(8000);
  }
  function pinta(d) {
    const cv = d.cv, g = cv.getContext('2d'), w = cv.clientWidth, r = Math.min(2, devicePixelRatio || 1); if (cv.width !== Math.round(w * r)) { cv.width = Math.round(w * r); cv.height = Math.round(w * r * H / W); }
    const k = cv.width / W, z = r * Math.max(.8, Math.min(1.2, w / 520)), t = d.m.t; g.imageSmoothingQuality = 'high'; g.drawImage(suelo, 0, 0, cv.width, cv.height); d.fx = d.fx.filter(e => e.t + e.d > t); g.lineCap = 'round';
    for (const e of d.fx) if (e.k === 'rx') { const u = Math.min(1, (t - e.t) / 160 + (calm ? 1 : 0)); g.strokeStyle = '#ff9a7c'; g.globalAlpha = .75; g.lineWidth = 2 * z; g.beginPath(); g.moveTo(e.a.x * k, e.a.y * k); g.lineTo((e.a.x + (e.n.x - e.a.x) * u) * k, (e.a.y + (e.n.y - e.a.y) * u) * k); g.stroke(); }
    for (const e of d.fx) { const f = (t - e.t) / e.d, x = e.n.x * k, y = e.n.y * k; if (e.k === 'tx') { g.strokeStyle = '#fff'; for (const o of [0, .25]) if (f > o) { g.globalAlpha = (1 - f) * .9; g.lineWidth = 2.5 * z; g.beginPath(); g.arc(x, y, (f - o) * 95 * z, 0, 7); g.stroke(); } } if (e.k === 'coll') { g.globalAlpha = 1 - f; g.strokeStyle = '#ffe066'; g.lineWidth = 3.5 * z; g.beginPath(); for (const s of [1, -1]) { g.moveTo(x - 10 * z, y - s * 10 * z); g.lineTo(x + 10 * z, y + s * 10 * z); } g.stroke(); } } g.globalAlpha = 1;
    for (const n of d.ns) { const x = n.x * k, y = n.y * k, q = d.p && (d.p.from === n || d.p.got.has(n)), R = (n.kind === 'rep' ? 8 : 5.5) * z; g.fillStyle = d.p && d.p.from === n ? '#ffe066' : q ? '#ff7a45' : '#8d86bb'; g.strokeStyle = '#17142e'; g.lineWidth = 2 * z; g.beginPath(); if (n.kind === 'rep') { g.moveTo(x, y - R * 1.2); g.lineTo(x + R * 1.1, y + R * .8); g.lineTo(x - R * 1.1, y + R * .8); g.closePath(); } else g.arc(x, y, R, 0, 7); g.stroke(); g.fill(); }
    const c = d.p ? [d.p.got.size + ' de ' + (d.ns.length - 1), d.p.tx, d.m.coll] : ['–', '–', '–'], q = memo.get(llave(d.plan)), h = `<div><dt>Lo tienen</dt><dd>${c[0]}</dd></div><div><dt>Emisiones</dt><dd>${c[1]}</dd></div><div><dt>Choques</dt><dd>${c[2]}</dd></div>`; if (d.h !== h) { d.h = h; d.out.innerHTML = h; } $('q' + d.s).textContent = q ? `En 100 mensajes con más tráfico: llegan al ${co(q[0] * 100, 0)} % de los nodos, con ${co(q[1])} emisiones cada uno.` : 'Midiendo 100 mensajes con más tráfico…';
  }
  let midiendo = 0;
  async function mide() {
    const yo = ++midiendo; $('duelo').textContent = ''; for (const d of lado) { const key = llave(d.plan); if (memo.has(key)) continue; const c = clon(d.plan); if (c.length < 2) return; const m0 = new Mesh(c), hs = c.filter(n => n.kind === 'mano'), src = hs.length ? hs : c; let a = 0, x = 0; for (let s = 1; s <= 100; s++) { const m = new Mesh([], { seed: s }); m.nodes = c; m.S = m0.S; c.forEach(n => m.clear(n)); const p = m.send(src[s % src.length]); for (let i = 1; i < 6; i++) m.at(i * 400, () => m.send(c[(s * 7 + i * 5) % c.length], 'telemetria')); m.run(60000); a += p.got.size / (c.length - 1); x += p.tx; if (s % 5 === 0) { await new Promise(r => setTimeout(r)); if (yo !== midiendo) return; } } memo.set(key, [a / 100, x / 100]); }
    const [A, B] = lado.map(d => memo.get(llave(d.plan))); if (!A || !B) return; const dl = Math.round((A[0] - B[0]) * 100), r = A[1] / B[1]; const L = dl > 0 ? 'izquierda' : 'derecha', G = r < 1 ? 'izquierda' : 'derecha', igual = Math.abs(dl) < 3, par = Math.abs(1 - r) < .04, pc = Math.round((1 - Math.min(r, 1 / r)) * 100);
    $('duelo').textContent = lado[0].plan === lado[1].plan ? 'Has puesto el mismo plan en los dos lados.' : igual ? 'Los dos llegan prácticamente igual' + (par ? ' y hablan casi lo mismo.' : `, y el de la ${G} gasta un ${pc} % menos de aire.`) : `Con el de la ${L}, cada mensaje llega a ${Math.abs(dl)} nodos más de cada 100` + (par ? ' hablando casi lo mismo.' : L === G ? `, y encima gasta un ${pc} % menos de aire.` : `, a cambio de gastar más aire: el de la ${G} usa un ${pc} % menos.`);
  }
  let l = 0, ic = 0; function frame(t) { requestAnimationFrame(frame); const dt = Math.min(150, t - l); l = t; if (vc) { if (car && !car.hecho) avanza(Math.min(1, (t - t0) / 5000)); if (!calm && t - ic > 60) { ic = t; dibuja($('sitios').children[2].firstChild, 'andando', t); } } if (vis && lado[0].m) { if (!calm) { for (const d of lado) d.m.run(d.m.t + dt * .28); if (lado.every(d => !d.m.q.length)) { fin += dt; if (fin > 2600) lanza(); } } lado.forEach(pinta); } }
  new IntersectionObserver(e => { const v = e[0].isIntersecting; if (v && !vc) { iconos(0); if (!car) corre(60); else if (!car.hecho) t0 = performance.now(); } vc = v; }, { threshold: .1 }).observe($('rolbox'));
  new IntersectionObserver(e => { const v = e[0].isIntersecting; if (v && !vis) { lanza(); mide(); } vis = v; }, { threshold: .1 }).observe($('dos'));
  matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => iconos(0)); requestAnimationFrame(frame);
})();
