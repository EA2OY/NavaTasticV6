// Sierra en relieve con camara. Dibuja el terreno del motor y los nodos en su sitio (cumbre, ermita, azotea, andando, tienda).
(function (root) {
  const { height, W, H } = root.Motor, KY = .56, KZ = .17, G = 3, X0 = -420, Y0 = -330, NX = 640, NY = 440;
  const grid = new Float32Array(NX * NY); for (let j = 0; j < NY; j++) for (let i = 0; i < NX; i++) { const x = X0 + i * G, y = Y0 + j * G; let h = height(x, y); if (y < 0) h += Math.min(1, -y / 160) * (330 + 220 * Math.sin(x / 83 + 1) + 90 * Math.sin(x / 31)); grid[j * NX + i] = h; }
  const hz = (x, y) => { const a = Math.max(0, Math.min(NX - 1.01, (x - X0) / G)), b = Math.max(0, Math.min(NY - 1.01, (y - Y0) / G)), i = a | 0, j = b | 0, u = a - i, v = b - j, k = j * NX + i; return (grid[k] * (1 - u) + grid[k + 1] * u) * (1 - v) + (grid[k + NX] * (1 - u) + grid[k + NX + 1] * u) * v; };
  const wy = (x, y) => y * KY - hz(x, y) * KZ;
  const lerp = (a, b, t) => a + (b - a) * t, mix = (a, b, t) => [lerp(a[0], b[0], t), lerp(a[1], b[1], t), lerp(a[2], b[2], t)];
  const PAL = { dia: { sky: ['#5f7fd0', '#ffd9b8'], ramp: [[82, 122, 92], [126, 140, 112], [134, 122, 164], [255, 255, 255]], haze: [226, 205, 214], sh: .42 }, noche: { sky: ['#0d0b24', '#4b3a7c'], ramp: [[30, 48, 62], [44, 52, 84], [70, 62, 120], [186, 182, 226]], haze: [66, 54, 112], sh: .5 } };
  const asoma = (x, y) => { const v = wy(x, y); for (let u = 6; u < 260; u += 8) if (wy(x, y + u) < v - .5) return false; return true; };
  const PINOS = [], ROCAS = []; { const r = root.Motor.rng(7); for (let i = 0; i < 1700; i++) { const y = -40 + i / 1700 * (H + 260), x = -430 + r() * 1860, t = r(); if (hz(x, y) < 520 && Math.sin(x / 60) + Math.cos(y / 45) > .1 && asoma(x, y)) PINOS.push([x, y, t]); } for (let i = 0; i < 2600; i++) { const x = r() * W, y = i / 2600 * (H + 60), t = r(); if (asoma(x, y)) ROCAS.push([x, y, t]); } }
  class Sierra {
    constructor(cv) { this.cv = cv; this.g = cv.getContext('2d'); this.cam = { x: 500, y: 330, z: 1 }; this.goal = null; this.noche = false; this.buf = document.createElement('canvas'); this.key = ''; this.size(); }
    size() { const d = Math.min(2, devicePixelRatio || 1); this.d = d; this.w = this.cv.clientWidth; this.h = this.cv.clientHeight; this.cv.width = this.buf.width = this.w * d; this.cv.height = this.buf.height = this.h * d; this.top = this.w < 700 ? 215 : 262; const alto = (this.h - this.top - 40) / 400; this.fit = this.w < 700 ? Math.max(this.w / 1080, alto) : Math.max(this.w / 1860, Math.min(this.w / 1080, alto)); this.key = ''; }
    get s() { return this.fit * this.cam.z; }
    get cy() { return lerp(-95 - (this.top - this.h * .56) / this.fit, wy(this.cam.x, this.cam.y) - 5, Math.min(1, Math.max(0, (this.cam.z - 1) / 1.6))); }
    pt(x, y, up = 0) { const s = this.s; return [this.w / 2 + (x - this.cam.x) * s, this.h * .56 + (wy(x, y) - this.cy) * s - up * s]; }
    pick(px, py) { const x = this.cam.x + (px - this.w / 2) / this.s; for (let y = H + 60; y > -60; y -= 2) if (this.pt(x, y)[1] <= py) return [x, y]; return [x, 0]; }
    fly(x, y, z) { this.goal = { x, y, z }; }
    clampCam() { const c = this.cam; c.z = Math.max(1, Math.min(30, c.z)); const m = this.w / 2 / this.s; c.x = m > 540 ? 500 : Math.max(m - 40, Math.min(1040 - m, c.x)); c.y = Math.max(40, Math.min(H, c.y)); }
    step(dt, calm) { if (!this.goal) return; const c = this.cam, o = this.goal, k = calm ? 1 : 1 - Math.exp(-dt / 260); c.x += (o.x - c.x) * k; c.y += (o.y - c.y) * k; c.z *= Math.pow(o.z / c.z, k); this.clampCam(); if (Math.abs(Math.log(o.z / c.z)) < .004 && Math.hypot(o.x - c.x, o.y - c.y) * this.s < .6) { c.x = o.x; c.y = o.y; c.z = o.z; this.clampCam(); this.goal = null; } }
    // Pinta columnas del relieve, de cerca a lejos. xl/top: esquina en unidades de mundo proyectadas; sq: pixeles por unidad.
    cols(im, i0, i1, xl, top0, sq) {
      const P = PAL[this.noche ? 'noche' : 'dia'], R = P.ramp, D = im.data, cw = im.width, ch = im.height, st = Math.max(.05, 1.25 / sq), yn = Math.min(H + 470, (top0 + ch / sq + 170) / KY), ya = Math.max(Y0 + 4, top0 / KY);
      for (let i = i0; i < i1; i++) {
        const x = xl + i / sq; let top = ch, y = yn;
        while (y > ya && top > 0) {
          const h = hz(x, y), v = (y * KY - h * KZ - top0) * sq;
          if (v >= ch + 40) { y -= Math.max(st, (v - ch) / sq / 6); continue; }
          if (v < top) {
            const a = (hz(x + 2.5, y) - hz(x - 2.5, y)) / 5, b = (hz(x, y + 2.5) - hz(x, y - 2.5)) / 5, w1 = Math.sin(x * .9 + 2 * Math.sin(y * .7)) * Math.sin(y * 1.3 + x * .3), w2 = Math.sin(x * .11 + y * .07) + Math.sin(y * .19 - x * .05), n = h + w2 * 26 + w1 * 13 - Math.abs(a + b) * 7;
            const li = 1 + Math.max(-1, Math.min(1, (-a * .8 - b * .35) / 8)) * P.sh + w1 * .02, e = Math.max(0, Math.min(2.999, n / 290)), k = e | 0, u = k === 2 ? Math.min(1, (e - 2) * 3) : e - k, f = Math.max(0, Math.min(.85, (90 - y) / 420)), A = R[k], B = R[k + 1];
            const cr = lerp((A[0] + (B[0] - A[0]) * u) * li, P.haze[0], f), cg = lerp((A[1] + (B[1] - A[1]) * u) * li, P.haze[1], f), cb = lerp((A[2] + (B[2] - A[2]) * u) * li, P.haze[2], f), t = Math.max(0, Math.floor(v));
            for (let z = Math.min(ch, Math.ceil(top)) - 1; z >= t; z--) { const o = (z * cw + i) * 4; D[o] = cr; D[o + 1] = cg; D[o + 2] = cb; D[o + 3] = 255; } top = v;
          } y -= y > 0 ? st : st * 2;
        }
      }
    }
    put(im) { const c = document.createElement('canvas'); c.width = im.width; c.height = im.height; c.getContext('2d').putImageData(im, 0, 0); return c; }
    land() {
      const c = this.cam, s = this.s;
      if (!this.mundo || this.mundo.noche !== this.noche) { const im = new ImageData(1425, 645); this.cols(im, 0, 1425, -450, -300, .75); this.mundo = { c: this.put(im), noche: this.noche }; this.fino = this.obra = null; }
      const vista = [c.x, c.y, c.z, this.w, this.h, this.noche].join(), xl = c.x - this.w / 2 / s, tp = this.cy - this.h * .56 / s;
      if (this.goal) this.obra = null;
      else if (!this.fino || this.fino.vista !== vista || this.fino.boceto) { // primero un boceto rapido, luego el bueno
        if (!this.obra || this.obra.vista !== vista) { const boceto = !this.fino || this.fino.vista !== vista, q = boceto ? .4 : Math.min(this.d, 1.5); this.obra = { boceto, vista, q, i: 0, xl, tp, s, im: new ImageData(Math.ceil(this.w * q), Math.ceil(this.h * q)) }; }
        const o = this.obra, t0 = performance.now(); while (o.i < o.im.width && performance.now() - t0 < 11) { const n = Math.min(o.im.width, o.i + 8); this.cols(o.im, o.i, n, o.xl, o.tp, o.s * o.q); o.i = n; }
        if (o.i >= o.im.width) { this.fino = { ...o, c: this.put(o.im), im: null }; this.obra = null; this.key = ''; }
      }
      const listo = this.fino && this.fino.vista === vista; if (vista === this.key) return; this.key = vista;
      const g = this.buf.getContext('2d'), P = PAL[this.noche ? 'noche' : 'dia']; g.setTransform(this.d, 0, 0, this.d, 0, 0);
      const k = g.createLinearGradient(0, 0, 0, this.h * .6); k.addColorStop(0, P.sky[0]); k.addColorStop(1, P.sky[1]); g.fillStyle = k; g.fillRect(0, 0, this.w, this.h);
      if (this.noche) { g.fillStyle = '#fff'; for (let i = 0; i < 90; i++) { g.globalAlpha = .3 + i % 5 / 7; g.fillRect(i * 173 % 997 / 997 * this.w, i * 89 % 300 / 300 * this.h * .45, 1.6, 1.6); } g.globalAlpha = 1; }
      if (listo) g.drawImage(this.fino.c, 0, 0, this.w, this.h); else g.drawImage(this.mundo.c, (-450 - xl) * s, (-300 - tp) * s, 1425 / .75 * s, 645 / .75 * s);
      if (c.z > 4) { for (const [rx, ry, t] of ROCAS) { const [a, b] = this.pt(rx, ry), z = (.25 + t * .6) * s; if (a < -z || a > this.w + z || b < 0 || b > this.h + z) continue; g.fillStyle = this.noche ? '#3b3566' : '#8d83ad'; g.beginPath(); g.moveTo(a - z, b); g.lineTo(a - z * .6, b - z * .55); g.lineTo(a + z * .1, b - z * .75); g.lineTo(a + z * .8, b - z * .3); g.lineTo(a + z, b); g.fill(); g.fillStyle = this.noche ? '#9d96cf' : '#ffffff'; g.beginPath(); g.moveTo(a - z * .6, b - z * .55); g.lineTo(a + z * .1, b - z * .75); g.lineTo(a + z * .8, b - z * .3); g.lineTo(a, b - z * .45); g.fill(); } }
      // bosque: pinos fijos en las laderas bajas
      for (const [tx, ty, t] of PINOS) { const [a, b] = this.pt(tx, ty), z = (2.2 + t * 1.6) * s; if (a < -30 || a > this.w + 30 || b < 0 || b > this.h + z * 4) continue; g.fillStyle = this.noche ? '#16283a' : t > .5 ? '#2f5747' : '#3b6852'; g.beginPath(); for (const [u, v] of [[0, 1.5], [.7, 2.4], [1.4, 3.2]]) { g.moveTo(a, b - z * (v + .7)); g.lineTo(a + z * (1.05 - u * .45), b - z * (u * .75 + .2)); g.lineTo(a - z * (1.05 - u * .45), b - z * (u * .75 + .2)); } g.fill(); }
    }
    begin() { this.land(); const g = this.g; g.setTransform(1, 0, 0, 1, 0, 0); g.drawImage(this.buf, 0, 0); g.setTransform(this.d, 0, 0, this.d, 0, 0); this.vida(performance.now()); }
    // Cielo vivo: nubes con su sombra, pajaros, estrellas y nieve. Solo adorno.
    vida(t) {
      const g = this.g, w = this.w, h = this.h, N = this.noche, z = this.cam.z, sube = (z - 1) * 70; if (this.calm) t = 40000;
      if (!Sierra.nube) Sierra.nube = [1, 2, 3].map(s => { const c = document.createElement('canvas'); c.width = 420; c.height = 150; const q = c.getContext('2d'), r = root.Motor.rng(s); for (let i = 0; i < 34; i++) { const u = r(), x = 60 + u * 300, R = 16 + 38 * Math.sin(Math.PI * u) * (.5 + r() * .5), y = 104 - R * .75 * r(), a = q.createRadialGradient(x, y, 0, x, y, R); a.addColorStop(0, '#ffffff88'); a.addColorStop(1, '#ffffff00'); q.fillStyle = a; q.fillRect(x - R, y - R, 2 * R, 2 * R); } return c; });
      for (let i = 0; i < 5; i++) { const L = w + 700, x = ((i * 397 + t * (.006 + i * .0013) - (this.cam.x - 500) * .12 * z) % L + L) % L - 450, e = .7 + i * .13, y = h * (.03 + (i * 37 % 50) / 260) - sube; if (z < 6) { g.fillStyle = N ? '#05031a' : '#2a2352'; g.globalAlpha = .035; for (const f of [1, .8, .6, .4]) { g.beginPath(); g.ellipse(x + 260, h * (.52 + i * .09), 190 * e * f, 34 * e * f, 0, 0, 7); g.fill(); } } if (y > -160) { g.globalAlpha = this.nieva ? .7 : N ? .1 : .42; g.drawImage(Sierra.nube[i % 3], x, y, 420 * e, 150 * e); } }
      g.globalAlpha = 1;
      if (N) { if (sube < h * .2) { g.fillStyle = '#fff'; for (let i = 0; i < 14; i++) { g.globalAlpha = .5 + .5 * Math.sin(t / 420 + i * 2.1); g.beginPath(); g.arc((i * 271 % 997) / 997 * w, (i * 61 % 100) / 100 * h * .1, 1.6, 0, 7); g.fill(); } const f = t % 15000 / 700; if (f < 1 && !this.calm) { const a = w * (.62 + (t / 15000 | 0) * 37 % 30 / 100) - f * 170, b = 14 + f * 62, q = g.createLinearGradient(a, b, a + 80, b - 30); q.addColorStop(0, '#fff'); q.addColorStop(1, '#fff0'); g.globalAlpha = 1 - f * f; g.strokeStyle = q; g.lineWidth = 2; g.beginPath(); g.moveTo(a, b); g.lineTo(a + 80, b - 30); g.stroke(); } } }
      else if (!this.nieva && !this.calm && z < 5) { const c = t % 46000 / 26000; if (c < 1) { g.strokeStyle = '#2b2750'; g.lineWidth = 1.8; g.lineCap = 'round'; g.globalAlpha = .8; for (let i = 0; i < 7; i++) { const s = (i % 2 ? 1 : -1) * Math.ceil(i / 2), x = -60 + c * (w + 160) - Math.abs(s) * 17, y = h * .33 + s * 9 + Math.sin(c * 9) * 22, a = Math.sin(t / 110 + i) * 4.5; g.beginPath(); g.moveTo(x - 8, y - a); g.quadraticCurveTo(x - 3, y - 3, x, y); g.quadraticCurveTo(x + 3, y - 3, x + 8, y - a); g.stroke(); } } }
      if (this.nieva) { g.globalAlpha = .16; g.fillStyle = '#dfe3f5'; g.fillRect(0, 0, w, h); g.fillStyle = '#fff'; for (let i = 0; i < 190; i++) { const p = 1 + i % 3, y = (i * 83 + t * .03 * p) % (h + 20) - 10, x = ((i * 197 + Math.sin(t / 1300 + i) * 16 + t * .012 * p) % (w + 20)) - 10; g.globalAlpha = .4 + p * .18; g.beginPath(); g.arc(x, y, .8 + p * .65, 0, 7); g.fill(); } }
      if (this.osc) { g.globalAlpha = this.osc; g.fillStyle = '#0d0b38'; g.fillRect(0, 0, w, h); }
      g.globalAlpha = 1; g.lineCap = 'butt';
    }
    // Cobertura: donde un nodo de mano oiria a n. Celdas de 7 unidades en tres niveles de senal; se guarda dibujada hasta que algo cambie.
    cobertura(n) {
      const c = this.cam, X = n.hx ?? n.x, Y = n.hy ?? n.y, k = [X, Y, n.kind].join(), D = 7; if (!this.cob || this.cob.k !== k) { const L = [[], [], []], a = { x: X, y: Y, kind: n.kind }; let t = 0, si = 0; for (let y = 0; y < H + 40; y += D) for (let x = -20; x < W + 20; x += D) { const s = root.Motor.snr(a, { x: x + D / 2, y: y + D / 2, kind: 'mano' }); if (x >= 0 && x < W && y < H) t++; if (s < root.Motor.SNR_MIN) continue; if (x >= 0 && x < W && y < H) si++; if (asoma(x + D / 2, y + D / 2)) L[s < -2 ? 0 : s < 5 ? 1 : 2].push([x, y]); } this.cob = { k, L, pct: Math.round(si / t * 100) }; this.cobK = ''; }
      const v = [k, c.x, c.y, c.z, this.w, this.h].join(); if (v !== this.cobK) { this.cobK = v; const b = this.cobC || (this.cobC = document.createElement('canvas')); b.width = this.w; b.height = this.h; const g = b.getContext('2d'); g.fillStyle = '#ff6a2b'; this.cob.L.forEach((l, i) => { g.globalAlpha = [.3, .5, .72][i]; g.beginPath(); for (const [x, y] of l) { const p = [this.pt(x, y), this.pt(x + D, y), this.pt(x + D, y + D), this.pt(x, y + D)]; if (p[1][0] < 0 || p[0][0] > this.w) continue; g.moveTo(...p[0]); g.lineTo(...p[1]); g.lineTo(...p[2]); g.lineTo(...p[3]); g.closePath(); } g.fill(); }); }
      this.g.drawImage(this.cobC, 0, 0, this.w, this.h); return this.cob.pct;
    }
    // escala de un nodo: simbolo legible de lejos, objeto real de cerca
    k(n) { return Math.max(n.kind === 'rep' ? .62 : .5, this.s * .15); }
    ant(n) { const [x, y] = this.pt(n.x, n.y), k = this.k(n); const o = { cumbre: [0, -92], ermita: [22, -96], azotea: [17, -78], andando: [-7, -58], tienda: [30, -44] }[n.sitio]; return [x + o[0] * k * (n.dir || 1), y + o[1] * k]; }
    nodo(n, t, st) {
      const g = this.g, [x, y] = this.pt(n.x, n.y), k = this.k(n), N = this.noche; if (x < -120 * k || x > this.w + 120 * k || y < -20 || y > this.h + 140 * k) return;
      const poly = (c, ...p) => { g.fillStyle = c; g.beginPath(); p.forEach((q, i) => i ? g.lineTo(q[0], q[1]) : g.moveTo(q[0], q[1])); g.closePath(); g.fill(); }, box = (c, a, b, w, h) => { g.fillStyle = c; g.fillRect(a, b, w, h); }, luz = N ? '#ffd98a' : '#5b6fb8';
      const caja = (a, b) => { box('#ece9f6', a, b, 11, 15); box('#b9b2d6', a + 8, b, 3, 15); g.fillStyle = n.off ? '#77718f' : st.tx ? '#ffe066' : '#ff5a30'; g.beginPath(); g.arc(a + 4, b + 4, 1.7, 0, 7); g.fill(); box('#26233f', a + 2, b + 7, 5, 6); box('#ff7a55', a + 3, b + 9, 3, 3); };
      g.save(); g.translate(x, y); g.scale(k, k); g.globalAlpha = n.off ? .55 : 1; g.fillStyle = '#14102c50'; g.beginPath(); g.ellipse(6, 1, n.sitio === 'andando' ? 13 : 34, n.sitio === 'andando' ? 3 : 6, 0, 0, 7); g.fill();
      if (n.sitio === 'cumbre') {
        poly('#8d83ad', [-26, 3], [-15, -9], [4, -12], [22, -4], [29, 4]); poly('#ffffff', [-15, -9], [4, -12], [12, -8], [-4, -5]); box('#77738f', -2, -76, 4, 68); box('#55516e', 0, -76, 2, 68); g.strokeStyle = '#77738f'; g.lineWidth = .8; g.beginPath(); g.moveTo(0, -58); g.lineTo(-24, 0); g.moveTo(0, -58); g.lineTo(25, 0); g.stroke(); box('#1d1a33', -.8, -92, 1.6, 18);
        poly('#1d1a33', [-32, -40], [-5, -60], [-5, -33], [-32, -13]); poly('#3f55b4', [-30, -39], [-7, -56], [-7, -34], [-30, -17]); poly('#6d83dc', [-30, -39], [-7, -56], [-7, -50], [-30, -32]); g.strokeStyle = '#a9b6f2'; g.lineWidth = .5; g.beginPath(); for (const u of [.33, .66]) { g.moveTo(-30 + 23 * u, -39 - 17 * u); g.lineTo(-30 + 23 * u, -17 - 17 * u); } g.moveTo(-30, -28); g.lineTo(-7, -45); g.stroke(); caja(3, -52);
      } else if (n.sitio === 'ermita') {
        poly('#e9e1ef', [-30, 2], [-30, -26], [12, -26], [12, 2]); poly('#b9afcd', [12, 2], [12, -26], [32, -26], [32, 2]); poly('#b5533c', [-34, -25], [-24, -42], [10, -42], [14, -25]); box('#d9cfe4', 12, -62, 20, 38); box('#b9afcd', 24, -62, 8, 38); poly('#b5533c', [9, -61], [22, -76], [35, -61]); g.fillStyle = N ? '#ffd98a' : '#4a4169'; g.beginPath(); g.arc(20, -50, 4, Math.PI, 0); g.rect(16, -50, 8, 8); g.fill(); box('#5b3d3a', -14, -14, 9, 16); box(luz, -26, -18, 6, 8); box('#1d1a33', 21.4, -96, 1.4, 22); caja(34, -44);
      } else if (n.sitio === 'azotea') {
        box('#e8d8d0', -30, -46, 44, 49); box('#b89f9f', 14, -46, 18, 49); box('#fff3ea', -32, -49, 48, 4); box('#cdb5b2', 16, -49, 18, 4); for (let i = 0; i < 9; i++) box((i * 7 + n.x | 0) % 3 ? luz : N ? '#3a3560' : '#8794c4', -25 + i % 3 * 13, -40 + (i / 3 | 0) * 13, 7, 8); box('#5b3d3a', -11, -7, 8, 10);
        box('#cdb5b2', -22, -57, 13, 8); g.strokeStyle = '#77738f'; g.lineWidth = .7; g.beginPath(); g.moveTo(-6, -49); g.lineTo(-6, -60); g.moveTo(9, -49); g.lineTo(9, -60); g.moveTo(-6, -59); g.quadraticCurveTo(1, -56, 9, -59); g.stroke(); box('#d23f1c', -4, -58, 4, 5); box('#ffffff', 1, -57.5, 4, 6); box('#4a3fa8', 5.5, -58, 2.6, 4); box('#1d1a33', 16.3, -78, 1.4, 29); caja(18, -63);
      } else if (n.sitio === 'tienda') {
        poly('#d8622f', [-26, 2], [-4, -28], [10, 2]); poly('#a8431d', [10, 2], [-4, -28], [24, -20], [34, 0]); poly(N ? '#ffd98a' : '#4a2a2a', [-10, 2], [-4, -17], [2, 2]); if (N) { const f = 1 + Math.sin(t / 90) * .14 + Math.sin(t / 37) * .08, a = g.createRadialGradient(-38, -4, 0, -38, -4, 40 * f); a.addColorStop(0, '#ffb04ab0'); a.addColorStop(1, '#ffb04a00'); g.fillStyle = a; g.fillRect(-84, -50, 92, 92); poly('#ff7a30', [-44, 2], [-39 + f, -14 * f], [-32, 2]); poly('#ffe066', [-41, 2], [-38, -8 * f], [-35, 2]); } box('#5b3d3a', -46, 1, 16, 2.4);
        box('#77738f', 29, -30, 1.6, 32); box('#1d1a33', 29.2, -44, 1.2, 15); caja(31, -30);
      } else {
        const d = n.dir || 1, f = n.off ? 0 : Math.sin(t / 130 + n.x % 7), c = ['#d23f1c', '#4a3fa8', '#2f7f86', '#c9892a'][parseInt(n.id.slice(-1), 16) % 4]; g.scale(d, 1); g.translate(0, -Math.abs(f) * 1.2); g.lineCap = 'round'; const leg = (a, col) => { g.strokeStyle = col; g.lineWidth = 4.4; g.beginPath(); g.moveTo(0, -20); g.lineTo(a * 4, -10); g.lineTo(a * 8 - (a < 0 ? 2 : 0), 0); g.stroke(); }; leg(-f, '#2b2750'); leg(f, '#3d3870');
        g.fillStyle = '#5b3d3a'; g.beginPath(); g.roundRect(-13, -40, 9, 19, 3); g.fill(); g.fillStyle = c; g.beginPath(); g.roundRect(-5.500, -41, 11, 23, 5); g.fill(); g.strokeStyle = c; g.lineWidth = 3.6; g.beginPath(); g.moveTo(1, -36); g.lineTo(4 + f * 2, -28); g.lineTo(10, -29); g.stroke(); box('#1d1a33', 9, -33, 3.6, 6); box(st.got ? '#ffe066' : '#b9b0ff', 9.6, -32.3, 2.4, 4.4); g.fillStyle = '#e8b796'; g.beginPath(); g.arc(1, -46.500, 5, 0, 7); g.fill(); g.fillStyle = c; g.beginPath(); g.arc(.6, -47.6, 5.3, Math.PI, 0); g.fill(); box(c, 1, -48.500, 8, 1.6); box('#1d1a33', -7.600, -58, 1.2, 18); box('#ece9f6', -11, -44, 6, 6); g.fillStyle = '#ff5a30'; g.beginPath(); g.arc(-8, -41, 1, 0, 7); g.fill();
        g.strokeStyle = '#77738f'; g.lineWidth = 1; g.beginPath(); g.moveTo(8, -26); g.lineTo(12 - f * 4, 0); g.stroke();
      }
      g.restore();
    }
  }
  root.Sierra = Sierra;
})(window);
