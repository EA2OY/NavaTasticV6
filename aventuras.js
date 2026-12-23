// Dos aventuras sobre la sierra: un temporal que duerme repetidores y poner un repetidor propio.
(function () {
  const $ = i => document.getElementById(i), hud = $('hud'), cv = $('map'), { snr, SNR_MIN, Mesh } = Motor, N = () => Malla.nodos(), esc = s => String(s).replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);
  let modo = null;
  const vf = v => (v / 1000).toFixed(2).replace('.', ',') + ' V', lista = a => a.length < 2 ? a.join('') : a.slice(0, -1).join(', ') + ' y ' + a.at(-1), pinta = h => { hud.hidden = false; hud.innerHTML = h; };
  const bot = () => { $('temB').setAttribute('aria-pressed', modo === 'temporal'); $('ponB').setAttribute('aria-pressed', modo === 'poner'); };

  // --- Temporal. Misma bateria, corte y despertar que la pagina del invierno (Faketec, V6.1). Panel y bateria de cada sitio, inventados.
  const OCV = [3100, 3300, 3420, 3530, 3630, 3720, 3800, 3890, 3990, 4050, 4190], CUT = 3500, WAKE = 3710, DIA = 7000, SOL = [1, .02, .02, .02, .02, .02, 1, 1], ND = SOL.length;
  const ocv = q => { const x = Math.min(9.999, Math.max(0, q * 10)), k = x | 0; return OCV[k] + (OCV[k + 1] - OCV[k]) * (x - k); }, luz = h => h > 8.6 && h < 17.6 ? Math.sin(Math.PI * (h - 8.6) / 9) : 0;
  const EQ = { 'Mesa Grande': [1500, 1, .8], 'Collado': [2000, 1, .8], 'Peña Alta': [2500, 1, .85], 'Tres Mojones': [3000, 2, .85] };
  let T, corre, paso, msgs, frase, prox, voz, vivo, antes = 1;
  const reps = () => N().filter(n => n.kind === 'rep');
  function carga(n) { const [cap, pan, q0] = EQ[n.name] || [8000, 3, .9]; n.bat ??= { q: q0, v: ocv(q0), cap, pan }; return n.bat; }
  function temporal() {
    cierra(); modo = 'temporal'; T = 0; paso = 0; corre = true; msgs = []; prox = 900; voz = 0; vivo = null; frase = 'Hace sol y las baterías están casi llenas.'; Malla.cambia(N()); reps().forEach(n => { delete n.bat; carga(n); }); Malla.S().noche = false; Malla.S().key = ''; antes = Malla.vel(3); Malla.ver(null);
    pinta(`<div class="hf"><div><h2 id="tdia"></h2><p id="tfr" aria-live="polite"></p></div><div class="row"><button id="tpa">Pausa</button><button id="tfi">Terminar</button></div></div><canvas id="tira" aria-label="Alcance de cada mensaje durante el temporal"></canvas><p class="hint">Cada barra es un mensaje: cuanto más alta, a más gente llega. Un segundo equivale a unas tres horas y media. El corte (3,50 V) y el despertar (3,71 V) son los de una Faketec con la V6.1; el panel y la batería de cada sitio, inventados. El despertar está pendiente de confirmar en banco.</p>`);
    $('tpa').onclick = () => { corre = !corre; $('tpa').textContent = corre ? 'Pausa' : 'Seguir'; }; $('tfi').onclick = cierra; bot(); hud.scrollIntoView({ block: 'nearest' });
  }
  const gente = p => [...p.got.keys()].filter(n => n.kind === 'mano').length, total = p => N().filter(n => n.kind === 'mano' && !n.off && n !== p.from).length;
  function apunta() { if (!vivo) return; const m = vivo; m.r = gente(m.p) / Math.max(1, total(m.p)); if (T - m.t > .34) { vivo = null; if (T >= voz) { const d = reps().filter(n => n.dormido).map(n => n.name); frase = m.r > .99 ? d.length ? `Aun sin ${lista(d)}, el mensaje da un rodeo y llega a todos.` : 'Todos despiertos: el mensaje llega a todos.' : `El último mensaje se queda en ${gente(m.p)} de ${total(m.p)} personas` + (d.length ? ': sin ' + lista(d) + ', la sierra está partida.' : '.'); } } }
  function anda(dt) {
    if (corre && T < ND) {
      T = Math.min(ND, T + dt / DIA);
      while (paso < T * 144) { const h = paso % 144 / 6, s = SOL[Math.min(ND - 1, paso / 144 | 0)]; for (const n of reps()) { const b = carga(n), ic = b.pan * 1000 * luz(h) * s * .55 * .65 / 3.9; b.q = Math.min(1, Math.max(0, b.q + (ic - (n.dormido ? 1 : 20)) / 6 / b.cap)); b.v = b.q >= 1 ? 4190 : Math.min(4200, ocv(b.q) + (b.q < .97 ? ic * .06 : 0));
        if (!n.off && b.v < CUT) { n.off = n.dormido = true; Malla.mesh().clear(n); frase = `${n.name} baja de ${vf(CUT)} y se duerme para no agotarse.`; voz = T + .3; Malla.side(); } else if (n.dormido && b.v >= WAKE) { n.off = n.dormido = false; Malla.mesh().clear(n); frase = `${n.name} llega a ${vf(WAKE)}, despierta y vuelve a repetir.`; voz = T + .3; Malla.side(); } } paso++; }
      if ((prox -= dt) < 0) { prox = 2500; const h = N().filter(n => n.kind === 'mano' && !n.off && !n.txoff); if (h.length > 1) { const p = Malla.send(h[msgs.length * 3 % h.length]); if (p) { vivo = { t: T, p, r: 0 }; msgs.push(vivo); } } }
      apunta(); if (T >= ND) { const min = Math.min(1, ...msgs.filter(m => m !== vivo).map(m => m.r)); frase = min < .99 ? 'Ha vuelto el sol y han despertado solos. ' + (min ? `En el peor momento, un mensaje llegó solo al ${Math.round(min * 100)} % de la gente.` : 'En el peor momento hubo mensajes que no llegaron a nadie.') : 'Ha vuelto el sol. El mensaje ha llegado siempre a todos.'; $('tpa').textContent = 'Repetir'; $('tpa').onclick = temporal; }
    }
    const S = Malla.S(), d = Math.min(ND - 1, T | 0), h = T >= ND ? 13 : T * 24 % 24; S.nieva = SOL[d] < .5; S.osc = .62 * (1 - Math.min(1, luz(h) * 2.4));
    const t = T >= ND ? 'Fin del temporal' : `Día ${d + 1}, ${String(h | 0).padStart(2, '0')}:00, ${S.nieva ? 'nevando' : luz(h) ? 'sol' : 'noche despejada'}`; if ($('tdia').textContent !== t) $('tdia').textContent = t; if ($('tfr').textContent !== frase) $('tfr').textContent = frase; tira(); pilas();
  }
  function tira() {
    const c = $('tira'), r = Math.min(2, devicePixelRatio || 1), w = c.clientWidth, h = c.clientHeight; if (c.width !== Math.round(w * r) || c.height !== Math.round(h * r)) { c.width = Math.round(w * r); c.height = Math.round(h * r); } const g = c.getContext('2d'); g.setTransform(r, 0, 0, r, 0, 0);
    for (let i = 0; i < ND; i++) { const x = i / ND * w; g.fillStyle = SOL[i] < .5 ? '#66608f' : '#ffd65c'; g.fillRect(x, 0, w / ND - 1, h); g.fillStyle = SOL[i] < .5 ? '#fff' : '#17142e'; g.font = '600 14px Overpass, sans-serif'; g.textAlign = 'left'; g.fillText((w > 620 ? 'Día ' : '') + (i + 1), x + 6, 17); }
    const H = h - 26; for (const m of msgs) { const x = m.t / ND * w; g.fillStyle = '#17142e'; g.fillRect(x, h - Math.max(3, m.r * H), Math.max(4, w / ND / 5), Math.max(3, m.r * H)); } g.fillStyle = '#ff5a30'; g.fillRect(Math.min(w - 3, T / ND * w), 0, 3, h);
  }
  function pilas() {
    const S = Malla.S(), g = S.g; for (const n of reps()) { const b = n.bat; if (!b) continue; const [x, y] = S.pt(n.x, n.y), X = x - 33, Y = y + 31, p = Math.max(.06, Math.min(1, (b.v - 3300) / 890)); g.fillStyle = '#17142ee0'; g.beginPath(); g.roundRect(X - 5, Y, 76, 19, 5); g.fill(); g.strokeStyle = '#fff'; g.lineWidth = 1.2; g.strokeRect(X, Y + 5, 18, 9); g.fillStyle = '#fff'; g.fillRect(X + 18, Y + 8, 2, 3); g.fillStyle = b.v < 3600 ? '#ff7a45' : '#8fe0a0'; g.fillRect(X + 1.5, Y + 6.5, 15 * p, 6); g.fillStyle = '#fff'; g.font = '600 12px Overpass, sans-serif'; g.textAlign = 'left'; g.fillText(vf(b.v), X + 25, Y + 14); if (n.dormido) { const t = performance.now() / 1500, a = S.ant(n); for (let i = 0; i < 3; i++) { const f = S.calm ? .3 + i * .2 : (t + i / 3) % 1; g.globalAlpha = 1 - f; g.font = `800 ${12 + f * 10}px Overpass, sans-serif`; g.fillText('z', a[0] + 8 + f * 16, a[1] + 20 - f * 34); } g.globalAlpha = 1; } }
  }

  // --- Pon tu repetidor, y el reto de cubrir la sierra con tres.
  const SOLUCION = [[330, 430], [620, 470], [905, 460]]; let reto, guardado, poniendo, raton, firma, quieto, midiendo = 0, res;
  const mios = () => N().filter(n => n.mio), tope = 3;
  async function medir(ns) {
    const yo = midiendo, c = ns.filter(n => !n.off).map(n => ({ ...n, x: n.hx ?? n.x, y: n.hy ?? n.y, txoff: false })), h = c.filter(n => n.kind === 'mano'); if (h.length < 2) return 0; const m0 = new Mesh(c); let a = 0;
    for (let s = 1; s <= 60; s++) { const m = new Mesh([], { seed: s }); m.nodes = c; m.S = m0.S; c.forEach(n => m.clear(n)); const p = m.send(h[s % h.length]); m.run(30000); a += gente(p) / (h.length - 1); if (s % 6 === 0) { await new Promise(r => setTimeout(r)); if (yo !== midiendo) return null; } } return Math.round(a / 60 * 100);
  }
  function poner(r) {
    cierra(); modo = 'poner'; reto = r === true; res = null; firma = ''; raton = null; guardado = reto ? N().map(n => ({ ...n })) : null; if (reto) Malla.cambia(N().filter(n => n.kind === 'mano').map(n => ({ ...n }))); poniendo = mios().length < tope; Malla.ver(null); hudPoner(); bot(); hud.scrollIntoView({ block: 'nearest' });
  }
  function hudPoner() {
    const k = mios().length, q = tope - k; let t;
    if (reto) t = !k ? 'Has dejado la sierra sin repetidores y nadie se oye. Tienes tres: colócalos para que un mensaje llegue a todos. Aquí van de ROUTER, porque serán los puntos clave.' : (res ? `Cada mensaje llega al <b>${res[1]} %</b> de la gente.` : 'Probando 60 mensajes…') + (q ? ` Te ${q === 1 ? 'queda uno' : 'quedan ' + q}.` : res ? res[1] >= 99 ? ' ¡Toda la sierra conectada con solo tres repetidores!' : ' Se puede llegar al 100 %. Arrastra los tuyos y prueba otra vez.' : '');
    else t = !k ? 'Toca un punto de la sierra. Las líneas te dicen a quién oirías desde ahí.' : res ? `Cada mensaje llega al <b>${res[1]} %</b> de la gente; sin ${k === 1 ? 'tu repetidor' : 'los tuyos'}, al <b>${res[0]} %</b>. ` + (res[1] - res[0] > 2 ? 'Buen sitio.' : res[1] - res[0] < -2 ? 'Aquí estorba más que ayuda.' : 'Aquí no hace falta: la malla ya llegaba sin él.') + ' Puedes arrastrarlo.' : 'Probando 60 mensajes…';
    pinta(`<div class="hf"><div><h2>${reto ? 'El reto: tres para toda la sierra' : 'Pon tu repetidor'}</h2><p aria-live="polite">${t}</p></div><div class="row">` + (q && k && !reto ? `<button id="pmas" aria-pressed="${poniendo}">Poner otro</button>` : '') + (reto ? (q ? '' : '<button id="psol">Ver una solución</button>') + '<button id="pre0">Empezar otra vez</button><button id="pfin">Salir del reto</button>' : '<button id="pret">Reto: solo con tres</button>' + (k ? `<button id="pqui">${k === 1 ? 'Quitarlo' : 'Quitarlos'}</button>` : '') + `<button id="pfin">${k ? 'Dejarlo así' : 'Cancelar'}</button>`) + '</div></div>');
    const on = (i, f) => { if ($(i)) $(i).onclick = f; }; on('pmas', () => { poniendo = !poniendo; hudPoner(); }); on('pfin', cierra); on('pret', () => poner(true)); on('pre0', () => { Malla.cambia(N().filter(n => !n.mio)); poniendo = true; res = null; firma = ''; hudPoner(); }); on('pqui', () => { Malla.cambia(N().filter(n => !n.mio)); cierra(); });
    on('psol', () => { mios().forEach((n, i) => { [n.x, n.y] = SOLUCION[i]; n.hx = n.x; n.hy = n.y; }); Malla.mesh().links(); res = null; hudPoner(); }); cv.style.cursor = poniendo ? 'crosshair' : '';
  }
  const donde = e => { const r = cv.getBoundingClientRect(), [x, y] = Malla.S().pick(e.clientX - r.left, e.clientY - r.top); return { x: Math.max(20, Math.min(Motor.W - 20, x)), y: Math.max(20, Math.min(Motor.H - 20, y)), kind: 'rep' }; };
  cv.addEventListener('pointerdown', e => { if (modo !== 'poner' || !poniendo) return; e.stopImmediatePropagation(); e.preventDefault(); const p = donde(e), k = [1, 2, 3].find(i => !N().some(n => n.id === 'a7c4010' + i)); raton = null; res = null; Malla.mas({ name: 'Tuyo ' + k, id: 'a7c4010' + k, ...p, hx: p.x, hy: p.y, sitio: 'cumbre', role: reto ? 'ROUTER' : 'CLIENT', relay: 'normal', mio: true }); poniendo = reto && mios().length < tope; hudPoner(); }, true);
  cv.addEventListener('pointermove', e => { if (modo === 'poner' && poniendo && e.pointerType === 'mouse') raton = donde(e); }); cv.addEventListener('pointerleave', () => { raton = null; });
  function fantasma(t) {
    if (raton && poniendo) { const S = Malla.S(), g = S.g, f = { ...raton, sitio: 'cumbre', id: '0', name: '' }, a = S.ant(f); let k = 0; g.setLineDash([6, 5]); g.lineWidth = 2; g.strokeStyle = '#ffe066'; for (const n of N()) if (!n.off && snr({ kind: n.kind, x: n.hx ?? n.x, y: n.hy ?? n.y }, raton) >= SNR_MIN) { k++; const b = S.ant(n); g.beginPath(); g.moveTo(...a); g.lineTo(...b); g.stroke(); } g.setLineDash([]); g.globalAlpha = .75; S.nodo(f, t, {}); g.globalAlpha = 1; const [x, y] = S.pt(f.x, f.y), l = 'Oye a ' + k + (k === 1 ? ' nodo' : ' nodos'); g.font = '800 14px Overpass, sans-serif'; g.textAlign = 'center'; const w = g.measureText(l).width + 14; g.fillStyle = '#ffe066'; g.beginPath(); g.roundRect(x - w / 2, y + 7, w, 21, 6); g.fill(); g.fillStyle = '#17142e'; g.fillText(l, x, y + 22); }
    const f = N().map(n => [n.id, Math.round(n.hx ?? n.x), Math.round(n.hy ?? n.y), n.role, n.relay, !!n.off]).join(); if (f !== firma) { firma = f; quieto = t; midiendo++; if (res) { res = null; hudPoner(); } } else if (quieto && t - quieto > 350) { quieto = 0; if (mios().length) mide(); }
  }
  async function mide() { const yo = midiendo; res = null; hudPoner(); const a = reto ? 0 : await medir(N().filter(n => !n.mio)), b = await medir(N()); if (yo !== midiendo || modo !== 'poner' || a === null || b === null) return; res = [a, b]; hudPoner(); }

  function cierra() {
    midiendo++; const m = modo; modo = null; poniendo = false; raton = null; cv.style.cursor = ''; hud.hidden = true; hud.innerHTML = '';
    if (m === 'temporal') { for (const n of N()) { if (n.dormido) { n.off = false; Malla.mesh().clear(n); } delete n.dormido; delete n.bat; } Malla.S().osc = 0; Malla.vel(antes); Malla.tema(); Malla.side(); }
    if (m === 'poner' && reto) { reto = false; Malla.cambia(guardado); } bot();
  }
  Malla.fin = cierra; Malla.extra = (t, dt) => { if (modo === 'temporal') anda(dt); else if (modo === 'poner') fantasma(t); };
  $('temB').onclick = () => modo === 'temporal' ? cierra() : temporal(); $('ponB').onclick = () => modo === 'poner' ? cierra() : poner();
})();
