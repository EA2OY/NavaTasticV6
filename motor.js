// Motor de malla. Reglas de repeticion tomadas de NavaTastic V6.2 (Meshtastic 2.8.4):
//   RadioInterface::getTxDelayMsecWeighted / getTxDelayMsecWeightedWorst, FloodingRouter::perhapsCancelDupe,
//   RepeatScalingModule (umbral de duplicados), Router::shouldDecrementHopLimit, NavaRelay::neverCancel.
// El terreno, la propagacion y las colisiones son un MODELO, no codigo del firmware.
(function (root) {
  const SF = 7, BW = 62.5, SYM = 2 ** SF / BW, SLOT = 4.5 * SYM + 7.6, CWMIN = 3, CWMAX = 8, SNR_MIN = -7.5;
  const W = 1000, H = 620, KM = 0.04; // 1 unidad = 40 m
  const PEAKS = [[210, 170, 95, 820], [470, 105, 80, 640], [760, 190, 110, 940], [330, 430, 90, 560], [620, 470, 100, 700], [905, 460, 75, 520], [90, 480, 70, 380], [545, 285, 60, 330]];
  const height = (x, y) => { let h = 120 + 25 * Math.sin(x / 47) * Math.cos(y / 39); for (const [a, b, r, z] of PEAKS) h += z * Math.exp(-((x - a) ** 2 + (y - b) ** 2) / (2 * r * r)); return h; };
  const airtime = bytes => (20.25 + Math.ceil((8 * bytes - 4 * SF + 44) / (4 * SF)) * 5 + 8) * SYM;
  const rng = s => () => { s |= 0; s = s + 0x6D2B79F5 | 0; let t = Math.imul(s ^ s >>> 15, 1 | s); t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t; return ((t ^ t >>> 14) >>> 0) / 4294967296; };
  function snr(a, b) {
    const dx = b.x - a.x, dy = b.y - a.y, d = Math.max(0.05, Math.hypot(dx, dy) * KM);
    const ha = height(a.x, a.y) + (a.kind === 'rep' ? 10 : 2), hb = height(b.x, b.y) + (b.kind === 'rep' ? 10 : 2);
    let worst = 0;
    for (let i = 1; i < 24; i++) { const f = i / 24; worst = Math.max(worst, height(a.x + dx * f, a.y + dy * f) - (ha + (hb - ha) * f)); }
    const loss = worst > 0 ? Math.min(45, 6 + worst * 0.13) : 0, hand = (a.kind === 'mano' ? 12 : 0) + (b.kind === 'mano' ? 12 : 0);
    return Math.min(12, 146 - 25 - (91.2 + 20 * Math.log10(d)) - hand - loss);
  }
  const cw = s => Math.trunc((Math.max(-20, Math.min(10, s)) + 20) * (CWMAX - CWMIN) / 30 + CWMIN);
  const isRouter = n => n.role === 'ROUTER' || n.role === 'ROUTER_LATE' || n.role === 'CLIENT_BASE';

  class Mesh {
    constructor(nodes, opt = {}) { this.nodes = nodes; this.rand = rng(opt.seed || 1); this.on = opt.on || (() => { }); this.hops = opt.hops ?? 3; this.t = 0; this.q = []; this.seq = 1; this.pk = new Map(); this.links(); for (const n of nodes) this.clear(n); this.tx = 0; this.air = []; this.coll = 0; this.cancel = 0; }
    clear(n) { n.seen = new Set(); n.queue = new Map(); n.rx = []; n.busy = 0; }
    links() { const N = this.nodes; const p = n => ({ kind: n.kind, x: n.hx ?? n.x, y: n.hy ?? n.y }), Q = N.map(p); this.S = Q.map(a => Q.map(b => a === b ? -99 : snr(a, b))); }
    s(a, b) { return this.S[this.nodes.indexOf(a)][this.nodes.indexOf(b)]; }
    fav(n, m) { return n.role === 'CLIENT_BASE' && m && m !== n && m.kind === 'mano' && this.s(m, n) >= SNR_MIN; } // modelo: sus favoritos son los de mano que oye directos
    favMano(n, m) { return !isRouter(m) && this.fav(n, m); } // V6.2: los favoritos con rol de router no cuentan para adelantarse ni para rellenar huecos
    at(t, f) { const e = { t, f }; let i = this.q.length; while (i && this.q[i - 1].t > t) i--; this.q.splice(i, 0, e); }
    run(until) { while (this.q.length && this.q[0].t <= until) { const e = this.q.shift(); this.t = e.t; e.f(); } this.t = until; }
    util() { const a = this.t - 60000; this.air = this.air.filter(x => x[1] > a); const ov = this.nodes.map((n, i) => this.air.reduce((s, x) => s + (x[2] === i || this.S[x[2]][i] >= SNR_MIN ? x[1] - Math.max(a, x[0]) : 0), 0)); return Math.min(100, Math.max(...ov, 0) / Math.min(60000, Math.max(8000, this.t)) * 100); }
    send(n, kind = 'text', data = null, to = null) {
      if (n.off || n.txoff) return null;
      const p = { id: this.seq++, from: n, to, kind, data, bytes: data && data.bytes ? data.bytes : kind === 'text' ? 60 : kind === 'ack' ? 30 : 44, t0: this.t, got: new Map(), tx: 0 };
      this.pk.set(p.id, p); n.seen.add(p.id); this.fire(n, { p, hop: this.hops, start: this.hops, relay: n }); return p;
    }
    fire(n, f) {
      if (n.off || n.txoff) return;
      const now = this.t, me = this.nodes.indexOf(n);
      if (n.busy > now || n.rx.some(r => r.t1 > now)) { this.at(Math.max(n.busy, ...n.rx.map(r => r.t1), now) + 1 + Math.floor(this.rand() * 2 ** CWMIN) * SLOT, () => { if (!f.token || n.queue.get(f.p.id) === f.token) this.fire(n, f); }); return; }
      n.queue.delete(f.p.id);
      const dur = airtime(f.p.bytes), t1 = now + dur; n.busy = t1; this.tx++; f.p.tx++; this.air.push([now, t1, me]);
      for (const r of n.rx) if (r.t1 > now) r.ok = false;
      this.on('tx', { n, f, t0: now, t1 });
      this.nodes.forEach((m, j) => {
        const s = this.S[me][j]; if (m === n || m.off || s < SNR_MIN) return;
        const r = { t1, s, ok: m.busy <= now };
        for (const o of m.rx) if (o.t1 > now) { if (Math.abs(o.s - s) < 6) { o.ok = r.ok = false; } else if (o.s < s) o.ok = false; else r.ok = false; }
        m.rx.push(r);
        this.at(t1, () => { m.rx = m.rx.filter(x => x !== r); if (m.off) return; if (!r.ok) { this.coll++; this.on('coll', { n, m, f }); return; } this.recv(m, { ...f, relay: n, s, token: null, pasos: n === f.p.from ? 0 : (f.pasos || 0) + 1 }); });
      });
    }
    early(n, f) { return n.role === 'ROUTER' || (this.favMano(n, f.p.from) && f.relay === f.p.from); }
    recv(n, f) {
      const p = f.p;
      if (p.from === n) { this.on('ack', { n, f }); return; }
      if (n.seen.has(p.id)) return this.dupe(n, f);
      n.seen.add(p.id); p.got.set(n, { t: this.t, hops: f.pasos || 0, s: f.s, relay: f.relay }); this.on('rx', { n, f });
      if (n === p.to || n.role === 'CLIENT_MUTE' || f.hop <= 0) return; // el destinatario no repite lo que era para el
      const first = f.relay === p.from;
      const keep = !first && isRouter(n) && isRouter(f.relay) && f.relay.kind === 'rep'; // auto-favorito entre routers directos
      const c = cw(f.s), d = this.early(n, f) ? Math.floor(this.rand() * 2 * c) * SLOT : 2 * CWMAX * SLOT + Math.floor(this.rand() * 2 ** c) * SLOT;
      this.queue(n, { ...f, hop: keep ? f.hop : f.hop - 1, dup: 0, late: false, oidos: new Set([f.relay]) }, d);
    }
    queue(n, f, d) { const tk = {}; f.token = tk; tk.f = f; n.queue.set(f.p.id, tk); this.at(this.t + d, () => { if (n.queue.get(f.p.id) === tk) this.fire(n, f); }); }
    dupe(n, f) {
      const tk = n.queue.get(f.p.id); if (!tk) return; const q = tk.f; q.oidos.add(f.relay);
      const late = () => { if (q.late || this.early(n, q)) return; this.queue(n, { ...q, late: true }, 2 * CWMAX * SLOT + 2 ** cw(q.s) * SLOT); };
      const never = n.relay === 'always' || (n.relay === 'text' && f.p.kind === 'text') || n.role === 'ROUTER' || n.role === 'ROUTER_LATE';
      if (!never) {
        // CLIENT_BASE: nunca calla lo que viene de un favorito o va para el; en difusion, espera si a alguno no le ha oido el mensaje
        const base = n.role === 'CLIENT_BASE' && (this.fav(n, f.p.from) || this.fav(n, f.p.to) || (!f.p.to && this.nodes.some(m => this.favMano(n, m) && !q.oidos.has(m))));
        if (base) late();
        else { q.dup++; if (q.dup >= ((f.p.kind === 'text' || f.p.to) && this.util() <= 10 ? 2 : 1)) { n.queue.delete(f.p.id); this.cancel++; this.on('cancel', { n, f }); } }
      }
      if (n.role === 'ROUTER_LATE') late();
    }
  }
  // Autorizacion de /nava en el canal privado de flota: mismas listas que executeCommand().
  const SOLO = /^(fav|set_relay|set_base|nireq|idr|repeaters|good_practices|set_pos |set_name|pos_clear$|ch_set|ch_del|ch_url|set_cli_chan|ch_reset$|reboot$|factory_reset$|full_reset|wipe|keys_clear$|set_preset|set_url|set_txpower|set_chem|set_vbat|set_vwake|set_role|storm|mute|txoff$|txon$|ble|test_tx|nodeinfo$|msg|bell$|admin_ls$|keys_ls$|pos$|sendtel)/;
  const NUEVOS = /^(msg|bell$|admin_ls$|keys_ls$)/;
  function nava(n, line, v5) {
    let c = line.replace(/^\/nava\s+/, '').trim(), dir = false, uno = false;
    if (c[0] === '!') { const [id, ...r] = c.split(' '); if (id.slice(1).toLowerCase() !== n.id) return null; dir = uno = true; c = r.join(' '); }
    else if (c[0] === '@') {
      const [g, ...r] = c.slice(1).split(' '); let ok = false;
      if (g === 'router' || g === 'r') ok = n.role === 'ROUTER' || n.role === 'ROUTER_LATE';
      else if (g === 'client' || g === 'c') ok = n.role === 'CLIENT' || n.role === 'CLIENT_MUTE';
      else if (g === 'all' || g === 'a') ok = true; else if (g.startsWith('name:')) ok = n.name.toLowerCase().startsWith(g.slice(5).toLowerCase());
      if (!ok) return null; dir = true; c = r.join(' ');
    }
    let solo = SOLO.test(c);
    if (v5) { if (NUEVOS.test(c) || /^(wipe|full_reset) CONFIRM$/.test(c)) solo = false; if (/^(set_relay|set_base|nireq|idr|repeaters|good_practices)/.test(c)) return { err: true, text: 'COMANDO NO EXISTE EN V5.3.1' }; }
    if (solo && !(v5 ? dir : uno)) return { err: true, text: 'ERR: COMANDO INDIVIDUAL (USA !ID O DM)' };
    return { cmd: c };
  }
  const api = { Mesh, height, snr, airtime, nava, W, H, KM, SLOT, SNR_MIN, rng };
  if (typeof module !== 'undefined') module.exports = api; else root.Motor = api;
})(typeof window === 'undefined' ? globalThis : window);
