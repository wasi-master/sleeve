// Runs the Kindle's own interface (sleeve.wasm) in a page: files in memory,
// cairo's calls on Canvas2D, and an e-ink panel drawn on a canvas.

const FONTS = ['Fraunces-Display', 'Fraunces-DisplayItalic', 'Fraunces-Text', 'Inter-Regular', 'Inter-Medium', 'Inter-SemiBold', 'Inter-Bold'];
export const W = 1272, H = 1696;
const utf8 = new TextDecoder(), bytes = new TextEncoder();

// ---------- files ----------

class Files {
  constructor() { this.root = this.dir(); }
  dir() { return { kids: new Map(), mtime: Date.now(), ino: Files.next++ }; }
  file(data, mtime) { return { data, size: data.length, mtime: mtime || Date.now(), ino: Files.next++ }; }
  parts(path) {
    const out = [];
    for (const p of path.split('/')) if (p === '..') out.pop(); else if (p && p !== '.') out.push(p);
    return out;
  }
  find(path) {
    let n = this.root;
    for (const p of this.parts(path)) { n = n && n.kids ? n.kids.get(p) : undefined; if (!n) return undefined; }
    return n;
  }
  up(path) { const p = this.parts(path), name = p.pop(); return [this.find(p.join('/')), name]; }
  put(path, data, mtime) {
    let n = this.root;
    const p = this.parts(path), name = p.pop();
    for (const d of p) { if (!n.kids.has(d)) n.kids.set(d, this.dir()); n = n.kids.get(d); }
    n.kids.set(name, this.file(data, mtime));
  }
}
Files.next = 1;

// A tar with the demo's library. In text files, @123@ is the time 123 seconds ago.
function untar(buf, fs) {
  const a = new Uint8Array(buf), now = Math.floor(Date.now() / 1000);
  const str = (o, n) => { let e = o; while (e < o + n && a[e]) e++; return utf8.decode(a.subarray(o, e)); };
  for (let o = 0; o + 512 <= a.length && a[o];) {
    const prefix = str(o + 345, 155), name = (prefix ? prefix + '/' : '') + str(o, 100);
    const size = parseInt(str(o + 124, 12), 8) || 0, type = a[o + 156];
    let data = a.slice(o + 512, o + 512 + size);
    if (type === 48 || type === 0) {
      if (/\.(tsv|conf|m3u|txt)$/.test(name) || name.endsWith('/context')) data = bytes.encode(utf8.decode(data).replace(/@(\d+)@/g, (_, s) => String(now - s)));
      fs.put(name, data);
    }
    o += 512 + Math.ceil(size / 512) * 512;
  }
}

// ---------- the system calls wasi asks for ----------

const E = { OK: 0, BADF: 8, EXIST: 20, INVAL: 28, ISDIR: 31, NOENT: 44, NOSYS: 52, NOTDIR: 54, NOTEMPTY: 55 };

function wasi(fs, mem) {
  const fds = [null, null, null, { node: fs.root, path: '/' }];
  const dv = () => new DataView(mem().buffer), u8 = () => new Uint8Array(mem().buffer);
  const str = (p, n) => utf8.decode(u8().slice(p, p + n));
  const full = (fd, p, n) => fds[fd].path + '/' + str(p, n);
  const open = (o) => { let i = 4; while (fds[i]) i++; fds[i] = o; return i; };
  const grow = (f, n) => { if (n > f.data.length) { const d = new Uint8Array(Math.max(n, f.data.length * 2, 256)); d.set(f.data.subarray(0, f.size)); f.data = d; } };
  const stat = (n, p) => {
    const d = dv(), t = BigInt(Math.round(n.mtime)) * 1000000n;
    d.setBigUint64(p, 1n, true); d.setBigUint64(p + 8, BigInt(n.ino), true);
    d.setBigUint64(p + 16, 0n, true); d.setUint8(p + 16, n.kids ? 3 : 4);
    d.setBigUint64(p + 24, 1n, true); d.setBigUint64(p + 32, BigInt(n.kids ? 0 : n.size), true);
    d.setBigUint64(p + 40, t, true); d.setBigUint64(p + 48, t, true); d.setBigUint64(p + 56, t, true);
  };
  const each = (iovs, n, f) => { const d = dv(); for (let i = 0; i < n; i++) if (!f(d.getUint32(iovs + i * 8, true), d.getUint32(iovs + i * 8 + 4, true))) break; };
  const read = (o, at, iovs, n) => {
    let got = 0;
    each(iovs, n, (p, len) => {
      const k = Math.max(0, Math.min(len, o.node.size - at - got));
      u8().set(o.node.data.subarray(at + got, at + got + k), p);
      got += k;
      return k === len;
    });
    return got;
  };
  let line = '';
  const calls = {
    args_sizes_get: (c, s) => { dv().setUint32(c, 0, true); dv().setUint32(s, 0, true); return 0; },
    args_get: () => 0,
    environ_sizes_get: (c, s) => { dv().setUint32(c, 0, true); dv().setUint32(s, 0, true); return 0; },
    environ_get: () => 0,
    clock_time_get: (id, prec, p) => {
      const ms = id === 0 ? Date.now() : performance.now();
      dv().setBigUint64(p, BigInt(Math.round(ms * 1000)) * 1000n, true);
      return 0;
    },
    clock_res_get: (id, p) => { dv().setBigUint64(p, 1000n, true); return 0; },
    random_get: (p, n) => { crypto.getRandomValues(u8().subarray(p, p + n)); return 0; },
    sched_yield: () => 0,
    poll_oneoff: (i, o, n, p) => { dv().setUint32(p, 0, true); return 0; },
    proc_exit: (c) => { throw new Error('Sleeve stopped (' + c + ')'); },
    fd_prestat_get: (fd, p) => { if (fd !== 3) return E.BADF; dv().setUint32(p, 0, true); dv().setUint32(p + 4, 1, true); return 0; },
    fd_prestat_dir_name: (fd, p) => { u8()[p] = 47; return 0; },
    fd_fdstat_get: (fd, p) => {
      if (fd > 2 && !fds[fd]) return E.BADF;
      const d = dv(), o = fds[fd];
      d.setBigUint64(p, 0n, true); d.setBigUint64(p + 8, 0xffffffffffffffffn, true); d.setBigUint64(p + 16, 0xffffffffffffffffn, true);
      d.setUint8(p, fd < 3 ? 2 : o.node.kids ? 3 : 4);
      if (o && o.append) d.setUint16(p + 2, 1, true);
      return 0;
    },
    fd_fdstat_set_flags: () => 0,
    fd_close: (fd) => { if (!fds[fd]) return E.BADF; fds[fd] = null; return 0; },
    fd_sync: () => 0, fd_datasync: () => 0, fd_advise: () => 0, fd_allocate: () => 0,
    fd_filestat_get: (fd, p) => { if (!fds[fd]) return E.BADF; stat(fds[fd].node, p); return 0; },
    fd_filestat_set_size: (fd, n) => { const f = fds[fd].node; n = Number(n); grow(f, n); if (n > f.size) f.data.fill(0, f.size, n); f.size = n; return 0; },
    fd_filestat_set_times: () => 0,
    fd_tell: (fd, p) => { dv().setBigUint64(p, BigInt(fds[fd].at), true); return 0; },
    fd_seek: (fd, off, whence, p) => {
      const o = fds[fd];
      if (!o) return E.BADF;
      o.at = Number(off) + (whence === 0 ? 0 : whence === 1 ? o.at : o.node.size);
      dv().setBigUint64(p, BigInt(o.at), true);
      return 0;
    },
    fd_read: (fd, iovs, n, p) => {
      const o = fds[fd];
      if (!o) return E.BADF;
      if (o.node.kids) return E.ISDIR;
      const got = read(o, o.at, iovs, n);
      o.at += got;
      dv().setUint32(p, got, true);
      return 0;
    },
    fd_pread: (fd, iovs, n, off, p) => { if (!fds[fd]) return E.BADF; dv().setUint32(p, read(fds[fd], Number(off), iovs, n), true); return 0; },
    fd_write: (fd, iovs, n, p) => {
      let got = 0;
      const o = fds[fd];
      if (fd > 2 && !o) return E.BADF;
      if (o && o.append) o.at = o.node.size;
      each(iovs, n, (q, len) => {
        const d = u8().slice(q, q + len);
        if (o) { grow(o.node, o.at + len); o.node.data.set(d, o.at); o.at += len; o.node.size = Math.max(o.node.size, o.at); o.node.mtime = Date.now(); }
        else { line += utf8.decode(d); const k = line.lastIndexOf('\n'); if (k >= 0) { console.debug(line.slice(0, k)); line = line.slice(k + 1); } }
        got += len;
        return true;
      });
      dv().setUint32(p, got, true);
      return 0;
    },
    fd_readdir: (fd, buf, len, cookie, p) => {
      const o = fds[fd];
      if (!o || !o.node.kids) return E.BADF;
      let at = 0, i = 0;
      if (cookie === 0n) o.list = [['.', o.node], ['..', o.node], ...o.node.kids];
      for (const [name, n] of o.list) {
        if (i++ < Number(cookie)) continue;
        const nm = bytes.encode(name), ent = new Uint8Array(24 + nm.length), d = new DataView(ent.buffer);
        d.setBigUint64(0, BigInt(i), true); d.setBigUint64(8, BigInt(n.ino), true); d.setUint32(16, nm.length, true); d.setUint8(20, n.kids ? 3 : 4);
        ent.set(nm, 24);
        const k = Math.min(ent.length, len - at);
        u8().set(ent.subarray(0, k), buf + at);
        at += k;
        if (at >= len) break;
      }
      dv().setUint32(p, at, true);
      return 0;
    },
    fd_renumber: () => E.NOSYS,
    path_open: (fd, look, pp, pn, oflags, r1, r2, flags, p) => {
      const path = full(fd, pp, pn);
      let n = fs.find(path);
      if (n && oflags & 4) return E.EXIST;
      if (n && oflags & 2 && !n.kids) return E.NOTDIR;
      if (!n) {
        const [d, name] = fs.up(path);
        if (!(oflags & 1) || !d || !d.kids) return E.NOENT;
        d.kids.set(name, n = fs.file(new Uint8Array(0)));
        d.mtime = Date.now();
      } else if (oflags & 8 && !n.kids) { n.size = 0; n.data = new Uint8Array(0); n.mtime = Date.now(); }
      dv().setUint32(p, open({ node: n, path, at: 0, append: flags & 1 }), true);
      return 0;
    },
    path_filestat_get: (fd, f, pp, pn, p) => { const n = fs.find(full(fd, pp, pn)); if (!n) return E.NOENT; stat(n, p); return 0; },
    path_filestat_set_times: () => 0,
    path_create_directory: (fd, pp, pn) => {
      const [d, name] = fs.up(full(fd, pp, pn));
      if (!name) return E.EXIST;
      if (!d || !d.kids) return E.NOENT;
      if (d.kids.has(name)) return E.EXIST;
      d.kids.set(name, fs.dir());
      return 0;
    },
    path_unlink_file: (fd, pp, pn) => {
      const [d, name] = fs.up(full(fd, pp, pn)), n = d && d.kids && d.kids.get(name);
      if (!n) return E.NOENT;
      if (n.kids) return E.ISDIR;
      d.kids.delete(name); d.mtime = Date.now();
      return 0;
    },
    path_remove_directory: (fd, pp, pn) => {
      const [d, name] = fs.up(full(fd, pp, pn)), n = d && d.kids && d.kids.get(name);
      if (!n) return E.NOENT;
      if (!n.kids) return E.NOTDIR;
      if (n.kids.size) return E.NOTEMPTY;
      d.kids.delete(name);
      return 0;
    },
    path_rename: (fd, pp, pn, fd2, qp, qn) => {
      const [a, x] = fs.up(full(fd, pp, pn)), [b, y] = fs.up(full(fd2, qp, qn)), n = a && a.kids && a.kids.get(x);
      if (!n || !b || !b.kids) return E.NOENT;
      a.kids.delete(x); b.kids.set(y, n);
      return 0;
    },
    path_readlink: () => E.INVAL, path_symlink: () => E.NOSYS, path_link: () => E.NOSYS,
  };
  return new Proxy(calls, { get: (t, k) => t[k] || (() => E.NOSYS) });
}

// ---------- cairo ----------

function drawing(mem, alloc, epd, light) {
  const dv = () => new DataView(mem().buffer);
  const surf = [null], ctxs = [null];
  const f64 = (p) => dv().getFloat64(p, true);
  const C = (i) => ctxs[i];
  const toC = (s) => {
    const px = s.ctx.getImageData(0, 0, s.w, s.h).data, out = new Uint8Array(mem().buffer, s.ptr, s.w * s.h * 4);
    for (let i = 0; i < px.length; i += 4) { out[i] = px[i + 2]; out[i + 1] = px[i + 1]; out[i + 2] = px[i]; out[i + 3] = px[i + 3]; }
  };
  const fromC = (s) => {
    const img = s.ctx.createImageData(s.w, s.h), px = img.data, src = new Uint8Array(mem().buffer, s.ptr, s.w * s.h * 4);
    for (let i = 0; i < px.length; i += 4) { px[i] = src[i + 2]; px[i + 1] = src[i + 1]; px[i + 2] = src[i]; px[i + 3] = s.alpha ? src[i + 3] : 255; }
    s.ctx.putImageData(img, 0, 0);
  };
  const fill = (c, keep) => { if (c.src) { c.x.save(); c.x.clip(c.rule); paint(c); c.x.restore(); } else c.x.fill(c.rule); if (!keep) c.x.beginPath(); };
  const stroke = (c, keep) => { c.x.stroke(); if (!keep) c.x.beginPath(); };
  const paint = (c) => {
    if (c.src) c.x.drawImage(c.src.s.cv, c.src.x, c.src.y);
    else { c.x.save(); c.x.resetTransform(); c.x.fillRect(0, 0, c.s.w, c.s.h); c.x.restore(); }
  };
  const color = (c, r, g, b, a) => { c.src = null; c.x.fillStyle = c.x.strokeStyle = `rgba(${Math.round(r * 255)},${Math.round(g * 255)},${Math.round(b * 255)},${a})`; };
  const arc = (c, x, y, r, a, b, back) => {
    if (c.apart) { c.x.moveTo(x + r * Math.cos(a), y + r * Math.sin(a)); c.apart = 0; }
    c.x.arc(x, y, Math.max(r, 0), a, b, back);
  };

  // Letters are placed one by one: that is what spacing and equal-width digits need,
  // and the widths of the text so far keep the fonts' own kerning.
  const ruler = document.createElement('canvas').getContext('2d');
  const widths = new Map(), digit = new Map();
  const font = (f, size) => `${size}px "Sleeve ${FONTS[f]}"`;
  const lay = (f, size, track, tab, s) => {
    const key = f + '|' + size + '|' + track + '|' + tab + '|' + s;
    let r = widths.get(key);
    if (r) return r;
    ruler.font = font(f, size);
    const ch = Array.from(s), at = [];
    let w = 0;
    if (!track && !tab) r = { whole: s, w: ruler.measureText(s).width };
    else {
      let zero = 0;
      if (tab) { const k = f + '|' + size; zero = digit.get(k); if (!zero) digit.set(k, zero = ruler.measureText('0').width); }
      let before = '', pw = 0, add = 0;
      ch.forEach((c, i) => {
        const now = ruler.measureText(before + c).width;
        let x = pw + add;
        if (tab && c >= '0' && c <= '9') { const own = now - pw; x += (zero - own) / 2; add += zero - own; }
        at.push(x);
        before += c; pw = now;
        if (i + 1 < ch.length) add += track;
      });
      w = pw + add;
      r = { ch, at, w };
    }
    if (widths.size > 6000) widths.clear();
    widths.set(key, r);
    return r;
  };
  const str = (p, n) => utf8.decode(new Uint8Array(mem().buffer).slice(p, p + n));

  return {
    cairo_image_surface_create: (fmt, w, h) => {
      const cv = document.createElement('canvas');
      cv.width = w; cv.height = h;
      const ctx = cv.getContext('2d', { willReadFrequently: true });
      if (fmt === 1) ctx.fillRect(0, 0, w, h);
      const s = { cv, ctx, w, h, alpha: fmt === 0, ptr: 0, refs: 1, id: surf.length };
      surf.push(s);
      return s.id;
    },
    cairo_surface_reference: (i) => { surf[i].refs++; return i; },
    cairo_surface_destroy: (i) => { const s = surf[i]; if (s && !--s.refs) { if (s.ptr) alloc.free(s.ptr); s.cv.width = 0; surf[i] = null; } },
    cairo_surface_flush: (i) => { if (surf[i].ptr) toC(surf[i]); },
    cairo_surface_mark_dirty: (i) => { if (surf[i].ptr) fromC(surf[i]); },
    cairo_image_surface_get_stride: (i) => surf[i].w * 4,
    cairo_image_surface_get_data: (i) => { const s = surf[i]; if (!s.ptr) { s.ptr = alloc.malloc(s.w * s.h * 4); toC(s); } return s.ptr; },
    cairo_create: (i) => {
      const s = surf[i], x = s.ctx;
      s.refs++;
      x.lineWidth = 2;
      x.fillStyle = x.strokeStyle = '#000';
      ctxs.push({ x, s, src: null, rule: 'nonzero', stack: [], apart: 0 });
      return ctxs.length - 1;
    },
    cairo_destroy: (i) => { const c = C(i); ctxs[i] = null; c.x.resetTransform(); if (!--c.s.refs) { c.s.cv.width = 0; surf[c.s.id] = null; } },
    cairo_save: (i) => { const c = C(i); c.x.save(); c.stack.push([c.src, c.rule]); },
    cairo_restore: (i) => { const c = C(i); c.x.restore(); [c.src, c.rule] = c.stack.pop(); },
    cairo_translate: (i, x, y) => C(i).x.translate(x, y),
    cairo_scale: (i, x, y) => C(i).x.scale(x, y),
    cairo_identity_matrix: (i) => C(i).x.resetTransform(),
    cairo_user_to_device: (i, px, py) => {
      const m = C(i).x.getTransform(), x = f64(px), y = f64(py);
      dv().setFloat64(px, m.a * x + m.c * y + m.e, true);
      dv().setFloat64(py, m.b * x + m.d * y + m.f, true);
    },
    cairo_new_path: (i) => C(i).x.beginPath(),
    cairo_new_sub_path: (i) => { C(i).apart = 1; },
    cairo_close_path: (i) => C(i).x.closePath(),
    cairo_move_to: (i, x, y) => { C(i).apart = 0; C(i).x.moveTo(x, y); },
    cairo_line_to: (i, x, y) => C(i).x.lineTo(x, y),
    cairo_curve_to: (i, a, b, c, d, e, f) => C(i).x.bezierCurveTo(a, b, c, d, e, f),
    cairo_arc: (i, x, y, r, a, b) => arc(C(i), x, y, r, a, b, false),
    cairo_arc_negative: (i, x, y, r, a, b) => arc(C(i), x, y, r, a, b, true),
    cairo_rectangle: (i, x, y, w, h) => C(i).x.rect(x, y, w, h),
    cairo_clip: (i) => { const c = C(i); c.x.clip(c.rule); c.x.beginPath(); },
    cairo_fill: (i) => fill(C(i)),
    cairo_fill_preserve: (i) => fill(C(i), 1),
    cairo_stroke: (i) => stroke(C(i)),
    cairo_stroke_preserve: (i) => stroke(C(i), 1),
    cairo_paint: (i) => paint(C(i)),
    cairo_set_line_width: (i, w) => { C(i).x.lineWidth = w; },
    cairo_set_line_cap: (i, k) => { C(i).x.lineCap = ['butt', 'round', 'square'][k]; },
    cairo_set_line_join: (i, k) => { C(i).x.lineJoin = ['miter', 'round', 'bevel'][k]; },
    cairo_set_dash: (i, p, n, off) => { C(i).x.setLineDash(Array.from({ length: n }, (_, k) => f64(p + k * 8))); C(i).x.lineDashOffset = off; },
    cairo_set_fill_rule: (i, r) => { C(i).rule = r ? 'evenodd' : 'nonzero'; },
    cairo_set_source_rgb: (i, r, g, b) => color(C(i), r, g, b, 1),
    cairo_set_source_rgba: (i, r, g, b, a) => color(C(i), r, g, b, a),
    cairo_set_source_surface: (i, s, x, y) => { C(i).src = { s: surf[s], x, y }; },
    web_text_width: (f, size, track, tab, p, n) => lay(f, size, track, tab, str(p, n)).w,
    web_text_draw: (i, f, size, track, tab, p, n, x, y) => {
      const c = C(i).x, r = lay(f, size, track, tab, str(p, n));
      c.font = font(f, size);
      if (r.whole !== undefined) c.fillText(r.whole, x, y);
      else r.ch.forEach((ch, k) => { if (ch !== ' ') c.fillText(ch, x + r.at[k], y); });
    },
    web_epd: epd,
    web_light: light,
    web_zone: (t) => -new Date(t * 1000).getTimezoneOffset() * 60,
  };
}

// ---------- the panel ----------

const WF_DU = 1;
const calm = matchMedia('(prefers-reduced-motion: reduce)');

// Shows parts of the frame as an e-ink panel does: quick black and white, a
// soft change for small updates, and a black flash when the whole page clears.
function panel(canvas, mem) {
  canvas.width = W; canvas.height = H;
  const ctx = canvas.getContext('2d');
  ctx.fillStyle = '#fff'; ctx.fillRect(0, 0, W, H);
  let timers = [];
  const part = (frame, stride, x, y, w, h, blend) => {
    const img = ctx.createImageData(w, h), px = img.data;
    const old = blend < 1 ? ctx.getImageData(x, y, w, h).data : null;
    for (let j = 0, o = 0; j < h; j++) for (let i = 0; i < w; i++, o += 4) {
      let v = frame[(y + j) * stride + x + i];
      if (old) v = old[o] + (v - old[o]) * blend;
      px[o] = px[o + 1] = px[o + 2] = v; px[o + 3] = 255;
    }
    ctx.putImageData(img, x, y);
  };
  return (ptr, stride, x, y, w, h, wf, full) => {
    const frame = new Uint8Array(mem().buffer).slice(ptr, ptr + stride * H);
    if (calm.matches || wf === WF_DU) { if (full) timers.forEach(clearTimeout); return part(frame, stride, x, y, w, h, 1); }
    if (full) {
      timers.forEach(clearTimeout);
      timers = [];
      const neg = frame.map((v) => 255 - v);
      part(neg, stride, x, y, w, h, 1);
      timers.push(setTimeout(() => { ctx.fillStyle = '#000'; ctx.fillRect(x, y, w, h); }, 90));
      timers.push(setTimeout(() => { ctx.fillStyle = '#fff'; ctx.fillRect(x, y, w, h); }, 200));
      timers.push(setTimeout(() => part(frame, stride, x, y, w, h, 1), 310));
      return;
    }
    part(frame, stride, x, y, w, h, 0.55);
    timers.push(setTimeout(() => part(frame, stride, x, y, w, h, 1), 110));
  };
}

// ---------- putting it together ----------

export class Sleeve {
  // on.light(level, amber), on.left() when Sleeve was closed
  constructor(canvas, on = {}) { this.canvas = canvas; this.on = on; }

  async load(base = '') {
    const [wasm, tar] = await Promise.all([
      fetch(base + 'sleeve.wasm').then((r) => r.arrayBuffer()),
      fetch(base + 'library.tar').then((r) => r.arrayBuffer()),
      ...FONTS.map(async (f) => {
        const face = new FontFace('Sleeve ' + f, `url(${base}fonts/${f}.ttf)`);
        document.fonts.add(await face.load());
      }),
    ]);
    this.module = await WebAssembly.compile(wasm);
    this.tar = tar;
    this.reset();
  }
  reset() {
    this.fs = new Files();
    this.fs.put('/tmp/.keep', new Uint8Array(0));
    untar(this.tar, this.fs);
    return this.start();
  }
  // Opens Sleeve on the files as they are.
  async start() {
    this.stop();
    const run = this.run = {}, mem = () => run.x.memory;
    const alloc = { malloc: (n) => run.x.malloc(n), free: (p) => run.x.free(p) };
    const inst = await WebAssembly.instantiate(this.module, {
      wasi_snapshot_preview1: wasi(this.fs, mem),
      sleeve: drawing(mem, alloc, panel(this.canvas, mem), (l, a) => this.on.light && this.on.light(l, a)),
    });
    if (this.run !== run) return;
    run.x = inst.exports;
    run.x._initialize();
    if (run.x.web_start()) throw new Error("Sleeve couldn't start");
    this.turn();
  }
  stop() { clearTimeout(this.timer); this.run = null; }
  turn() {
    clearTimeout(this.timer);
    if (!this.run || !this.run.x) return;
    const ms = this.run.x.web_turn();
    if (ms === -2) { this.start(); return; }
    if (ms === -1) { this.stop(); if (this.on.left) this.on.left(); return; }
    this.timer = setTimeout(() => this.turn(), Math.min(ms, 60000) + 1);
  }
  // type: 1 down, 2 move, 3 up, 4 power button; x and y in panel pixels
  touch(type, x = 0, y = 0) { if (this.run && this.run.x) { this.run.x.web_touch(type, Math.round(x), Math.round(y)); this.turn(); } }

  // The same zip the Kindle makes and reads.
  backup() {
    const x = this.run.x, lp = x.malloc(4), p = x.web_backup(lp), n = new DataView(x.memory.buffer).getUint32(lp, true);
    x.free(lp);
    return p ? new Uint8Array(x.memory.buffer).slice(p, p + n) : null;
  }
  restore(data) {
    const x = this.run.x, p = x.malloc(data.length);
    new Uint8Array(x.memory.buffer).set(data, p);
    const err = x.web_restore(p, data.length);
    x.free(p);
    if (err) { const m = new Uint8Array(x.memory.buffer); let e = err; while (m[e]) e++; return utf8.decode(m.slice(err, e)); }
    this.start();
    return null;
  }
}
