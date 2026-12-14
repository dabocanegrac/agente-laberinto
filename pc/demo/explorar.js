// Pestaña «Exploración con cámara»: el carro no conoce las paredes; en cada pose nueva la ESP32-CAM le manda una
// foto de 64x48 por cable, la red neuronal del ESP32-S3 dice qué paredes ve, el carro arma su mapa (CREENCIA),
// planea con A* y da un paso. Esta página dibuja todo eso a partir de las líneas que manda el carro, en vivo o
// repitiendo un log guardado en resultados/exploracion/ (sirve sin el carro).
"use strict";

const ex = {
  filas: 0, cols: 0, inicio: null, meta: null,
  pose: null, angulo: 0, visitadas: new Set(),
  lados: new Map(),        // "h,f,c" (línea horizontal sobre la fila f) / "v,f,c" (vertical a la izquierda de c) -> {pared, fuente, nueva}
  plan: [], consultas: 0, t0: 0, tFin: 0, corriendo: false,
  repeticion: null,        // {lineas, i, timer}
  creenciaFilas: null,     // filas de un bloque CREENCIA que va llegando
  ultimaPrediccion: null,
};
const XC = 100, XM = 34;
const OR = "NESO", ANGULO = { N: 0, E: 90, S: 180, O: 270 };
const DIR = [[-1, 0], [0, 1], [1, 0], [0, -1]];
const SALIDAS_RED = [
  ["izq1", "Siguiente · izquierda"], ["der1", "Siguiente · derecha"], ["fondo1", "Siguiente · fondo"],
  ["izq2", "2 adelante · izquierda"], ["der2", "2 adelante · derecha"], ["fondo2", "2 adelante · fondo"],
];

// ---------- lados del laberinto ----------
function claveLado(f, c, o) {
  if (o === 0) return `h,${f},${c}`;
  if (o === 2) return `h,${f + 1},${c}`;
  if (o === 3) return `v,${f},${c}`;
  return `v,${f},${c + 1}`;
}
function esBorde(k) {
  const [t, a, b] = k.split(","); const i = +a, j = +b;
  return t === "h" ? i === 0 || i === ex.filas : j === 0 || j === ex.cols;
}
function todosLosLados() {
  const r = [];
  for (let f = 0; f <= ex.filas; f++) for (let c = 0; c < ex.cols; c++) r.push(`h,${f},${c}`);
  for (let f = 0; f < ex.filas; f++) for (let c = 0; c <= ex.cols; c++) r.push(`v,${f},${c}`);
  return r;
}
function ladoReal(k) {   // del mapa elegido en «Mapa conocido», si tiene el mismo tamaño
  const m = e.mapa;
  if (!m || m.filas !== ex.filas || m.cols !== ex.cols) return null;
  const [t, a, b] = k.split(","); const i = +a, j = +b;
  if (t === "h") return i < ex.filas ? !!(m.paredes[i][j] & 1) : !!(m.paredes[i - 1][j] & 4);
  return j < ex.cols ? !!(m.paredes[i][j] & 8) : !!(m.paredes[i][j - 1] & 2);
}
function anotarLado(k, pared, fuente) {
  if (esBorde(k)) return;
  const antes = ex.lados.get(k);
  if (antes && antes.fuente === "seguro" && fuente !== "seguro") return;
  ex.lados.set(k, { pared, fuente, nueva: !antes || antes.pared !== pared });
}

// ---------- inicio de una corrida ----------
function empezarExploracion(filas, cols, f, c, o, mf, mc) {
  Object.assign(ex, {
    filas, cols, inicio: [f, c, o], meta: [mf, mc], pose: { f, c, o }, angulo: ANGULO[o],
    visitadas: new Set([f + "," + c]), lados: new Map(), plan: [], consultas: 0,
    t0: performance.now(), tFin: 0, corriendo: true, creenciaFilas: null,
  });
  for (const k of todosLosLados()) if (esBorde(k)) ex.lados.set(k, { pared: true, fuente: "borde" });
  $("ex-eventos").innerHTML = "";
  dibujarExploracion();
  estadisticas();
}

// ---------- lo que manda el carro ----------
const RE_CAM = /sig izq=([\d.]+) der=([\d.]+) fondo=([\d.]+)(?: \| 2adel izq=([\d.]+) der=([\d.]+) fondo=([\d.]+))?(?: \| foto (\d+) ms, red (\d+) us)?/;

function lineaExploracion(t, repitiendo = false) {
  let m;
  if ((m = t.match(/^OK EXPLORAR (\d+)x(\d+) desde \((\d+),(\d+),([NESO])\) a \((\d+),(\d+)\)/))) {
    empezarExploracion(+m[1], +m[2], +m[3], +m[4], m[5], +m[6], +m[7]);
    evento("🚀", `Explorar un laberinto de ${m[1]}x${m[2]} sin conocer las paredes, de (${m[3]},${m[4]}) a la meta (${m[6]},${m[7]}).`);
    if (!repitiendo) { e.moviendo = e.enRuta = true; actualizarBotones(); }
    return;
  }
  if (t.startsWith("CREENCIA ")) { filaCreencia(t.slice(9).trim()); return; }
  if (t.startsWith("OK creencia")) { ex.creenciaFilas = []; return; }
  if (t.startsWith("IMG ")) { dibujarFoto(t, "La foto que vio la red: 64x48 en grises, llegó por cable a 115200 baud."); return; }
  if ((m = t.match(/^OK cam (.*)/))) { prediccion(m[1], null); return; }
  if (!ex.filas) return;

  if ((m = t.match(/^# cámara en \((\d+),(\d+),([NESO])\): (.*)/))) {
    irA(+m[1], +m[2], m[3]);
    prediccion(m[4], ex.pose);
    if (repitiendo === true) fotoDeReferencia(ex.pose);   // la corrida no guardó fotos: una de entrenamiento
  } else if ((m = t.match(/^# plan \((\w+)\) desde \((\d+),(\d+),([NESO])\): ([FLR ]*)/))) {
    irA(+m[2], +m[3], m[4]);
    trazarPlan(m[5].trim().split(/\s+/).filter(Boolean));
  } else if ((m = t.match(/^# paso ([FLR]) -> \((\d+),(\d+),([NESO])\)/))) {
    irA(+m[2], +m[3], m[4]);
    ex.plan.shift();
    dibujarPlan();
  } else if ((m = t.match(/^# sin camino: desconfío de (\d+)/))) {
    evento("🤔", `Con lo que vio no hay camino: desconfía de ${m[1]} pared(es) dudosa(s) y vuelve a planear.`, "aviso");
  } else if ((m = t.match(/^# la red dijo pared en \((\d+),(\d+),([NESO])\)/))) {
    anotarLado(claveLado(+m[1], +m[2], OR.indexOf(m[3])), false, "seguro");
    evento("🔧", `La red vio pared en (${m[1]},${m[2]}) mirando ${m[3]}, pero el sensor de adelante no la encontró: la borra.`, "aviso");
    dibujarExploracion();
  } else if ((m = t.match(/^# (?:los laterales pisaron.*pared enfrente de|tanteo: hay pared enfrente de) \((\d+),(\d+),([NESO])\)/))) {
    irA(+m[1], +m[2], m[3]);
    anotarLado(claveLado(+m[1], +m[2], OR.indexOf(m[3])), true, "seguro");
    evento("🛑", `Los sensores infrarrojos pisaron una línea: pared enfrente de (${m[1]},${m[2]}). Vuelve y replanea.`, "aviso");
    dibujarExploracion();
  } else if (/^# centrar: los laterales/.test(t)) {
    evento("🎯", "Se centró contra la pared de enfrente antes de girar.");
  } else if ((m = t.match(/^OK META explorando en ([\d.]+) s \(cámara (\d+) veces, (\d+) paredes/))) {
    ex.corriendo = false; ex.tFin = +m[1];
    evento("🏁", `¡Llegó a la meta en ${m[1]} s! Miró ${m[2]} veces con la cámara y descubrió ${m[3]} paredes.`, "ok");
    aviso(`🏁 ¡Llegó a la meta explorando en ${m[1]} s!`, "ok", 8000);
    $("ex-lienzo").classList.add("celebra");
    setTimeout(() => $("ex-lienzo").classList.remove("celebra"), 2500);
    terminarCorrida(repitiendo);
  } else if (t.startsWith("ERR") && ex.corriendo) {
    ex.corriendo = false;
    evento("❌", t.replace(/^ERR\s*/, ""), "err");
    terminarCorrida(repitiendo);
  } else if (t === "OK stop" && ex.corriendo) {
    ex.corriendo = false;
    evento("■", "Detenido con STOP.", "err");
    terminarCorrida(repitiendo);
  }
  estadisticas();
}

function terminarCorrida(repitiendo) {
  ex.plan = [];
  dibujarExploracion();
  if (!repitiendo) {
    e.moviendo = e.enRuta = false; actualizarBotones();
    setTimeout(() => cmd("CREENCIA", true), 600);   // el mapa final que armó el carro
    setTimeout(cargarRepeticiones, 7000);            // el servidor ya la guardó
  }
}

function filaCreencia(fila) {
  if (!ex.creenciaFilas) ex.creenciaFilas = [];
  ex.creenciaFilas.push(fila);
  if (ex.creenciaFilas.length < 2 * ex.filas + 1) return;
  // bloque completo: es el mapa que tiene el carro, manda sobre lo que se dedujo aquí
  const g = ex.creenciaFilas;
  ex.creenciaFilas = null;
  for (let r = 0; r < g.length; r++) for (let q = 0; q < g[r].length; q++) {
    if (r % 2 === q % 2) continue;
    const k = r % 2 === 0 ? `h,${r / 2},${(q - 1) / 2}` : `v,${(r - 1) / 2},${q / 2}`;
    if (esBorde(k)) continue;
    const ch = g[r][q], antes = ex.lados.get(k);
    if (ch === "?") { if (antes && antes.fuente !== "seguro") ex.lados.delete(k); continue; }
    const pared = ch === "1";
    if (!antes || antes.pared !== pared) ex.lados.set(k, { pared, fuente: antes && antes.pared === pared ? antes.fuente : "cam", nueva: true });
  }
  dibujarExploracion();
  estadisticas();
}

// ---------- el carro se mueve ----------
function irA(f, c, o) {
  if (!ex.pose) return;
  const antes = ex.pose;
  if (antes.f !== f || antes.c !== c) {
    const d = DIR.findIndex(([df, dc]) => antes.f + df === f && antes.c + dc === c);
    if (d >= 0) anotarLado(claveLado(antes.f, antes.c, d), false, "seguro");   // lo cruzó: está abierto
    if (!ex.visitadas.has(f + "," + c)) ex.visitadas.add(f + "," + c);
  }
  let delta = ANGULO[o] - (((ex.angulo % 360) + 360) % 360);
  if (delta > 180) delta -= 360;
  if (delta < -180) delta += 360;
  ex.angulo += delta;
  ex.pose = { f, c, o };
  dibujarExploracion();
}

function trazarPlan(acciones) {
  const p = { ...ex.pose };
  const puntos = [[p.f, p.c]];
  ex.plan = acciones;
  for (const a of acciones) {
    let o = OR.indexOf(p.o);
    if (a === "R") o = (o + 1) % 4; else if (a === "L") o = (o + 3) % 4;
    else { p.f += DIR[o][0]; p.c += DIR[o][1]; puntos.push([p.f, p.c]); }
    p.o = OR[o];
  }
  ex.puntosPlan = puntos;
  dibujarPlan();
  evento("🧭", `A* sobre lo que cree: ${acciones.join(" ")} (${puntos.length - 1} celdas hasta la meta).`, "plan");
}

// ---------- lo que vio la red ----------
function prediccion(texto, pose) {
  const m = texto.match(RE_CAM);
  if (!m) return;
  const p = m.slice(1, 7).map((x) => (x === undefined ? null : +x));
  ex.ultimaPrediccion = p;
  if (pose) {
    ex.consultas++;
    // lo mismo que anotarVista() en el carro: paredes de la celda siguiente y de la de 2 adelante
    const o = OR.indexOf(pose.o);
    const lados = [(o + 3) % 4, (o + 1) % 4, o];
    for (let k = 1; k <= 2; k++) {
      const f = pose.f + k * DIR[o][0], c = pose.c + k * DIR[o][1];
      if (f < 0 || c < 0 || f >= ex.filas || c >= ex.cols) break;
      lados.forEach((lado, i) => {
        const v = p[(k - 1) * 3 + i];
        if (v === null) return;
        const key = claveLado(f, c, lado);
        if (k === 2 && ex.lados.has(key)) return;   // lo de lejos no pisa lo que se vio de cerca
        anotarLado(key, v > 0.5, "cam");
      });
    }
    const ve = ["a la izquierda", "a la derecha", "al fondo"].filter((_, i) => p[i] > 0.5);
    const hacia = { N: "el norte", E: "el este", S: "el sur", O: "el oeste" }[pose.o];
    evento("📷", `Mira desde (${pose.f},${pose.c}) hacia ${hacia}: en la celda siguiente ve pared ${ve.length ? ve.join(", ") : "en ningún lado"}.` + (m[8] ? ` Red: ${(+m[8] / 1000).toFixed(1)} ms.` : ""), "cam");
    dibujarExploracion();
  }
  barras(p, m[7] && +m[7], m[8] && +m[8]);
  dibujarPrediccion(p);
  pulsoRed(p);
}

function barras(p, msFoto, usRed) {
  const caja = $("ex-barras");
  caja.innerHTML = "";
  SALIDAS_RED.forEach(([id, nombre], i) => {
    const v = p[i];
    const d = document.createElement("div");
    d.className = "ex-barra" + (v === null ? " vacia" : v > 0.5 ? " si" : "");
    d.innerHTML = `<span>${nombre}</span><div class="ex-tubo"><div style="width:${v === null ? 0 : (v * 100).toFixed(0)}%"></div></div><b>${v === null ? "—" : (v * 100).toFixed(0) + "%"}</b>`;
    caja.appendChild(d);
  });
  $("ex-tiempos").textContent = (msFoto ? `foto ${msFoto} ms · ` : "") + (usRed ? `inferencia ${(usRed / 1000).toFixed(1)} ms en el ESP32-S3` : "");
}

function dibujarFoto(linea, nota) {
  const [, w, h, hex] = linea.split(" ");
  const ancho = +w, alto = +h;
  if (!hex || hex.length < ancho * alto * 2) return;
  const px = new Uint8Array(ancho * alto);
  for (let i = 0; i < px.length; i++) px[i] = parseInt(hex.substr(2 * i, 2), 16);
  let lo = 255, hi = 0;
  for (const v of px) { lo = Math.min(lo, v); hi = Math.max(hi, v); }
  const cv = $("ex-foto"), ctx = cv.getContext("2d");
  cv.width = ancho; cv.height = alto;
  const img = ctx.createImageData(ancho, alto);
  for (let i = 0; i < px.length; i++) {
    const g = hi > lo ? Math.round((255 * (px[i] - lo)) / (hi - lo)) : px[i];   // el mismo estirado que usa la red
    img.data.set([g, g, g, 255], 4 * i);
  }
  ctx.putImageData(img, 0, 0);
  $("ex-foto-nota").textContent = nota;
  cv.classList.remove("flash"); void cv.offsetWidth; cv.classList.add("flash");
}

async function fotoDeReferencia(pose) {
  try {
    const r = await fetch(`/api/foto?f=${pose.f}&c=${pose.c}&o=${pose.o}`);
    if (!r.ok) return;
    const j = await r.json();
    dibujarFoto(`IMG ${j.ancho} ${j.alto} ${j.hex}`, `Repetición: foto de entrenamiento tomada en esta misma pose (${j.archivo}); la de la corrida no se guardó.`);
  } catch (_) {}
}

// ---------- dibujo del mapa que arma el carro ----------
const cx = (c) => XM + c * XC + XC / 2, cy = (f) => XM + f * XC + XC / 2;

function dibujarExploracion() {
  const svg = $("ex-lienzo");
  if (!ex.filas) { svg.innerHTML = ""; return; }
  const W = ex.cols * XC + 2 * XM, H = ex.filas * XC + 2 * XM;
  svg.setAttribute("viewBox", `0 0 ${W} ${H}`);
  svg.innerHTML = "";
  el("rect", { x: XM, y: XM, width: ex.cols * XC, height: ex.filas * XC, fill: "var(--piso)" }, svg);
  const gv = el("g", {}, svg);
  for (const k of ex.visitadas) {
    const [f, c] = k.split(",").map(Number);
    el("rect", { x: XM + c * XC + 4, y: XM + f * XC + 4, width: XC - 8, height: XC - 8, rx: 10, fill: "var(--visitada)" }, gv);
  }
  const gt = el("g", { fill: "var(--suave)", "font-size": 15, "text-anchor": "middle", "dominant-baseline": "central" }, svg);
  for (let c = 0; c < ex.cols; c++) el("text", { x: cx(c), y: XM / 2 }, gt).textContent = c;
  for (let f = 0; f < ex.filas; f++) el("text", { x: XM / 2, y: cy(f) }, gt).textContent = f;
  // meta
  const [mf, mc] = ex.meta;
  el("rect", { x: cx(mc) - XC / 2 + 6, y: cy(mf) - XC / 2 + 6, width: XC - 12, height: XC - 12, rx: 12, fill: "none", stroke: "var(--meta)", "stroke-width": 5, class: "ex-meta" }, svg);
  el("text", { x: cx(mc), y: cy(mf) - 27, fill: "var(--meta)", "font-size": 14, "font-weight": 700, "text-anchor": "middle" }, svg).textContent = "META";
  // mapa real de fondo (comparar)
  const comparar = $("ex-real").checked;
  if (comparar) {
    const gr = el("g", { stroke: "var(--meta)", "stroke-width": 16, opacity: 0.18, "stroke-linecap": "round" }, svg);
    for (const k of todosLosLados()) if (ladoReal(k)) linea(k, gr);
  }
  // campo de visión de la cámara: celda siguiente y 2 adelante
  if (ex.pose) {
    const o = OR.indexOf(ex.pose.o), x = cx(ex.pose.c), y = cy(ex.pose.f);
    const clip = el("clipPath", { id: "ex-recorte" }, el("defs", {}, svg));
    el("rect", { x: XM, y: XM, width: ex.cols * XC, height: ex.filas * XC }, clip);
    const g = el("g", { transform: `translate(${x} ${y}) rotate(${ANGULO[ex.pose.o]})`, class: "ex-vision-cono" }, el("g", { "clip-path": "url(#ex-recorte)" }, svg));
    el("path", { d: `M-14,-40 L14,-40 L${XC * 0.62},${-XC * 2.55} L${-XC * 0.62},${-XC * 2.55} Z` }, g);
    void o;
  }
  // lados: sin ver (punteado), pared vista por la cámara, pared segura (sensores), borde
  const gs = el("g", { stroke: "var(--rejilla)", "stroke-width": 2, "stroke-dasharray": "6 7" }, svg);
  const gp = el("g", { "stroke-width": 9, "stroke-linecap": "square" }, svg);
  const gl = el("g", { stroke: "var(--ok)", "stroke-width": 2, opacity: 0.55 }, svg);
  for (const k of todosLosLados()) {
    const s = ex.lados.get(k);
    if (!s) { linea(k, gs); continue; }
    const real = comparar ? ladoReal(k) : null;
    if (s.pared) {
      const mal = real === false;
      const n = linea(k, gp, { stroke: mal ? "var(--error)" : s.fuente === "seguro" ? "var(--carro)" : s.fuente === "borde" ? "var(--pared)" : "var(--acento)" });
      if (s.nueva) { n.classList.add("ex-nueva"); s.nueva = false; }
    } else {
      const mal = real === true;
      const n = linea(k, mal ? gp : gl, mal ? { stroke: "var(--error)", "stroke-dasharray": "4 10", "stroke-width": 6 } : { "stroke-dasharray": "2 6" });
      if (s.nueva) { n.classList.add("ex-nueva"); s.nueva = false; }
    }
  }
  // plan
  el("g", { id: "ex-plan" }, svg);
  dibujarPlan();
  // carro con su cámara
  if (ex.pose) {
    const carro = el("g", { id: "ex-carro" }, svg);
    el("rect", { x: -20, y: -24, width: 40, height: 46, rx: 11, fill: "var(--carro)" }, carro);
    el("path", { d: "M0,-16 L11,4 L0,-1 L-11,4 Z", fill: "#fff" }, carro);
    el("circle", { cx: 0, cy: -27, r: 6, fill: "var(--texto)", stroke: "#fff", "stroke-width": 2 }, carro);
    carro.style.transform = `translate(${cx(ex.pose.c)}px, ${cy(ex.pose.f)}px) rotate(${ex.angulo}deg)`;
  }
}

function linea(k, padre, attrs = {}) {
  const [t, a, b] = k.split(","); const i = +a, j = +b;
  const p = t === "h"
    ? { x1: XM + j * XC, y1: XM + i * XC, x2: XM + (j + 1) * XC, y2: XM + i * XC }
    : { x1: XM + j * XC, y1: XM + i * XC, x2: XM + j * XC, y2: XM + (i + 1) * XC };
  return el("line", { ...p, ...attrs }, padre);
}

function dibujarPlan() {
  const g = $("ex-plan");
  if (!g) return;
  g.innerHTML = "";
  if (!ex.plan.length || !ex.puntosPlan || !ex.pose) return;
  // desde donde está ahora, lo que queda del plan
  let i = ex.puntosPlan.findIndex(([f, c]) => f === ex.pose.f && c === ex.pose.c);
  if (i < 0) return;
  const pts = ex.puntosPlan.slice(i).map(([f, c]) => `${cx(c)},${cy(f)}`).join(" ");
  el("polyline", { points: pts, fill: "none", stroke: "var(--acento)", "stroke-width": 6, "stroke-linecap": "round", "stroke-linejoin": "round", "stroke-dasharray": "2 14", class: "ex-hormigas" }, g);
}

// ---------- la red (diagrama) ----------
function dibujarArquitectura() {
  const svg = $("ex-arq");
  svg.innerHTML = "";
  const capas = [
    { x: 8, w: 64, h: 48, n: 1, t: "foto", s: "64×48×1" },
    { x: 104, w: 40, h: 30, n: 8, t: "conv 3×3", s: "32×24×8" },
    { x: 186, w: 26, h: 20, n: 16, t: "conv 3×3", s: "16×12×16" },
    { x: 262, w: 16, h: 12, n: 32, t: "conv 3×3", s: "8×6×32" },
  ];
  const yc = 62;
  capas.forEach((c, k) => {
    const g = el("g", { class: "ex-capa", style: `animation-delay:${k * 0.12}s` }, svg);
    const hojas = Math.min(c.n, 6);
    for (let i = hojas - 1; i >= 0; i--) {
      el("rect", { x: c.x + i * 4, y: yc - c.h / 2 - i * 4, width: c.w, height: c.h, rx: 2, fill: k === 0 ? "var(--rejilla)" : "var(--acento)", "fill-opacity": k === 0 ? 1 : 0.18 + 0.12 * i, stroke: "var(--acento)", "stroke-opacity": 0.6 }, g);
    }
    el("text", { x: c.x + c.w / 2 + 8, y: 112, "text-anchor": "middle", "font-size": 10.5, fill: "var(--suave)" }, svg).textContent = c.t;
    el("text", { x: c.x + c.w / 2 + 8, y: 124, "text-anchor": "middle", "font-size": 9.5, fill: "var(--suave)", "font-family": "var(--mono)" }, svg).textContent = c.s;
  });
  // salidas
  const g = el("g", { class: "ex-capa", style: "animation-delay:.5s" }, svg);
  SALIDAS_RED.forEach(([id], i) => {
    const y = 18 + i * 17;
    el("line", { x1: 304, y1: yc, x2: 352, y2: y, stroke: "var(--borde)" }, svg);
    el("circle", { cx: 358, cy: y, r: 7, id: "ex-n-" + id, fill: "var(--rejilla)", stroke: "var(--acento)", "stroke-opacity": 0.6 }, g);
    el("text", { x: 370, y: y + 3.5, "font-size": 10, fill: "var(--suave)", "font-family": "var(--mono)" }, svg).textContent = id;
  });
  el("text", { x: 358, y: 124, "text-anchor": "middle", "font-size": 10.5, fill: "var(--suave)" }, svg).textContent = "6 sigmoides";
}

function pulsoRed(p) {
  const svg = $("ex-arq");
  svg.classList.remove("pulso"); void svg.getBoundingClientRect(); svg.classList.add("pulso");
  SALIDAS_RED.forEach(([id], i) => {
    const n = document.getElementById("ex-n-" + id);
    if (!n) return;
    const v = p[i];
    n.setAttribute("fill", v === null ? "var(--rejilla)" : v > 0.5 ? "var(--carro)" : "var(--piso)");
    n.setAttribute("fill-opacity", v === null ? 1 : 0.35 + 0.65 * Math.abs(v - 0.5) * 2);
  });
}

// Las 2 celdas que tiene delante, vistas desde el carro: grosor/opacidad = probabilidad de pared.
function dibujarPrediccion(p) {
  const svg = $("ex-pred");
  svg.innerHTML = "";
  const C = 70, x0 = 25, piso = (y) => el("rect", { x: x0, y, width: C, height: C, fill: "var(--piso)", stroke: "var(--rejilla)" }, svg);
  piso(10); piso(10 + C);
  el("rect", { x: x0, y: 10 + 2 * C, width: C, height: C, fill: "var(--visitada)", stroke: "var(--rejilla)" }, svg);
  // la línea de enfrente de su propia celda: bajo la nariz, la cámara no la ve
  el("line", { x1: x0, y1: 10 + 2 * C, x2: x0 + C, y2: 10 + 2 * C, stroke: "var(--suave)", "stroke-width": 3, "stroke-dasharray": "3 4" }, svg);
  el("text", { x: x0 + C + 6, y: 14 + 2 * C, "font-size": 9.5, fill: "var(--suave)" }, svg).textContent = "no la ve";
  const pared = (x1, y1, x2, y2, v) => {
    if (v === null) return;
    el("line", { x1, y1, x2, y2, stroke: v > 0.5 ? "var(--acento)" : "var(--suave)", "stroke-width": 2 + 7 * v, "stroke-opacity": v > 0.5 ? 0.35 + 0.65 * v : 0.25, "stroke-linecap": "round", "stroke-dasharray": v > 0.5 ? "" : "3 6" }, svg);
    return v;
  };
  for (let k = 0; k < 2; k++) {
    const y = 10 + (1 - k) * C;
    pared(x0, y, x0, y + C, p[3 * k]);          // izq
    pared(x0 + C, y, x0 + C, y + C, p[3 * k + 1]);   // der
    pared(x0, y, x0 + C, y, p[3 * k + 2]);       // fondo
  }
  const g = el("g", { transform: `translate(${x0 + C / 2} ${10 + 2.55 * C})` }, svg);
  el("rect", { x: -13, y: -16, width: 26, height: 30, rx: 7, fill: "var(--carro)" }, g);
  el("circle", { cx: 0, cy: -18, r: 4, fill: "var(--texto)", stroke: "#fff", "stroke-width": 1.5 }, g);
  el("text", { x: x0 + C + 6, y: 10 + 1.5 * C, "font-size": 9.5, fill: "var(--suave)" }, svg).textContent = "siguiente";
  el("text", { x: x0 + C + 6, y: 10 + 0.5 * C, "font-size": 9.5, fill: "var(--suave)" }, svg).textContent = "2 adelante";
}

// ---------- estadísticas y eventos ----------
function estadisticas() {
  const interiores = todosLosLados().filter((k) => !esBorde(k));
  const conocidos = interiores.filter((k) => ex.lados.has(k));
  let bien = 0, comparables = 0;
  for (const k of conocidos) {
    const r = ladoReal(k);
    if (r === null) continue;
    comparables++;
    if (r === ex.lados.get(k).pared) bien++;
  }
  const t = ex.tFin || (ex.corriendo && ex.t0 ? (performance.now() - ex.t0) / 1000 : 0);
  $("ex-s-tiempo").textContent = ex.filas ? t.toFixed(1) + " s" : "—";
  $("ex-s-cam").textContent = ex.filas ? ex.consultas : "—";
  $("ex-s-celdas").textContent = ex.filas ? `${ex.visitadas.size}/${ex.filas * ex.cols}` : "—";
  $("ex-s-lados").textContent = ex.filas ? `${Math.round((100 * conocidos.length) / Math.max(1, interiores.length))}%` : "—";
  $("ex-s-acierto").textContent = comparables ? `${Math.round((100 * bien) / comparables)}%` : "—";
  $("ex-s-acierto-nota").textContent = comparables ? `${bien} de ${comparables} lados vistos coinciden con el mapa real` : "elige el mapa real en «Mapa conocido»";
}
setInterval(() => { if (ex.corriendo) estadisticas(); }, 200);

function evento(icono, texto, clase = "") {
  const caja = $("ex-eventos");
  const d = document.createElement("div");
  d.className = "ex-evento " + clase;
  const t = ex.t0 ? ((performance.now() - ex.t0) / 1000).toFixed(1) + " s" : "";
  d.innerHTML = `<span class="ex-ico">${icono}</span><span class="ex-txt"></span><span class="ex-t">${t}</span>`;
  d.querySelector(".ex-txt").textContent = texto;
  caja.prepend(d);
  while (caja.childElementCount > 80) caja.lastChild.remove();
}

// ---------- repeticiones ----------
function nombreCorrida(c) {
  const f = c.nombre.replace(/^fallidas\//, "").match(/^(\d{4})-(\d\d)-(\d\d)(?:_(\d\d)(\d\d))?/);
  const fecha = f ? `${f[3]}/${f[2]}${f[4] ? ` ${f[4]}:${f[5]}` : ""}` : c.nombre;
  return c.exitosa ? `🏁 ${fecha} · meta en ${c.segundos} s` : `✗ ${fecha} · fallida`;
}

async function cargarRepeticiones() {
  const lista = await (await fetch("/api/repeticiones")).json();
  ex.corridas = lista;
  const sel = $("ex-rep");
  const antes = sel.value;
  sel.innerHTML = "";
  for (const c of lista.filter((c) => c.exitosa)) sel.add(new Option(nombreCorrida(c), c.nombre));
  if (lista.some((c) => c.nombre === antes)) sel.value = antes;
  $("ex-repetir").disabled = !sel.options.length;
  if (window.corridas) corridas.mostrar(lista);
}

async function repetir(nombre) {
  pararRepeticion();
  const r = await fetch("/api/repeticion?nombre=" + encodeURIComponent(nombre || $("ex-rep").value));
  const j = await r.json();
  if (!r.ok) { aviso(j.error, "err"); return; }
  ex.repeticion = { lineas: j.lineas, i: 0 };
  $("ex-repetir").textContent = "■ Parar repetición";
  aviso("Repitiendo: " + (j.nota || j.nombre), "info", 6000);
  const vel = +$("ex-vel").value;
  const paso = () => {
    const rep = ex.repeticion;
    if (!rep) return;
    if (rep.i >= rep.lineas.length) { pararRepeticion(); return; }
    const t = rep.lineas[rep.i++];
    const tieneFotos = rep.lineas.some((l) => l.startsWith("IMG "));
    if (t.startsWith("IMG ")) dibujarFoto(t, "La foto que vio la red en esta corrida (64x48, grises).");
    else lineaExploracion(t, !tieneFotos ? true : "con-fotos");
    const espera = /^# cámara en/.test(t) ? 1500 : /^# plan/.test(t) ? 900 : /^CREENCIA|^IMG/.test(t) ? 0 : 350;
    rep.timer = setTimeout(paso, espera / vel);
  };
  paso();
}

function pararRepeticion() {
  if (ex.repeticion) clearTimeout(ex.repeticion.timer);
  ex.repeticion = null;
  $("ex-repetir").textContent = "▶ Repetir";
}

// ---------- botones ----------
function botonesExploracion() {
  const c = e.conectado, mov = e.moviendo;
  $("ex-go").disabled = !c || mov;
  $("ex-mirar").disabled = !c || mov;
  $("ex-enviar").disabled = !c || mov;
  $("ex-stop").disabled = !c;
}

$("ex-go").onclick = () => { pararRepeticion(); cmd("EXPLORAR"); };
$("ex-mirar").onclick = () => cmd("CAM");
$("ex-stop").onclick = () => { pararRepeticion(); cmd("STOP"); };
$("ex-enviar").onclick = () => $("b-enviar").click();
$("ex-repetir").onclick = () => (ex.repeticion ? pararRepeticion() : repetir());
window.repetirCorrida = (nombre) => {   // desde la pestaña Corridas
  document.querySelector('.modos button[data-modo="modo-explorar"]').click();
  if ([...$("ex-rep").options].some((o) => o.value === nombre)) $("ex-rep").value = nombre;
  repetir(nombre);
};
$("ex-real").onchange = () => { dibujarExploracion(); estadisticas(); };

async function cargarModelo() {
  try {
    const j = await (await fetch("/api/modelo")).json();
    const ac = j.acierto.map((a, i) => `${SALIDAS_RED[i][0]} ${Math.round(a * 100)}%`).join(" · ");
    $("ex-modelo").textContent = `Modelo: ${(j.bytes / 1024).toFixed(1)} KB en int8, entrenado con ${(j.nota.match(/^(\d+) fotos/) || [, "?"])[1]} fotos. Acierto en validación: ${ac}.`;
  } catch (_) {}
}

window.explorador = { linea: (t) => lineaExploracion(t), botones: botonesExploracion, redibujar: () => { dibujarExploracion(); estadisticas(); } };
dibujarArquitectura();
dibujarPrediccion([null, null, null, null, null, null]);
barras([null, null, null, null, null, null]);
cargarRepeticiones().then(() => {   // ?repetir=<nombre> (o ?repetir) arranca una repetición al abrir
  const q = new URLSearchParams(location.search);
  if (!q.has("repetir")) return;
  if (q.get("repetir")) $("ex-rep").value = q.get("repetir");
  if (q.get("vel")) $("ex-vel").value = q.get("vel");
  repetir();
});
cargarModelo();
botonesExploracion();

// ---------- pestaña «Corridas»: todas las exploraciones guardadas ----------
window.corridas = {
  mostrar(lista) {
    const tarjeta = (c) => {
      const d = document.createElement("div");
      d.className = "co-tarjeta " + (c.exitosa ? "ok" : "mal");
      d.innerHTML = `<div class="co-titulo"></div>
        <div class="co-datos">
          <span><b>${c.exitosa ? c.segundos + " s" : "—"}</b>tiempo</span>
          <span><b>${c.consultas}</b>miradas</span>
          <span><b>${c.fotos ? "sí" : "no"}</b>fotos reales</span>
          <span><b>${c.tamano || "—"}</b>laberinto</span>
        </div>
        <p class="nota co-nota"></p>
        <button class="primario">▶ Repetir</button>`;
      d.querySelector(".co-titulo").textContent = nombreCorrida(c);
      d.querySelector(".co-nota").textContent = c.nota;
      d.querySelector("button").onclick = () => repetirCorrida(c.nombre);
      return d;
    };
    const buenas = lista.filter((c) => c.exitosa), malas = lista.filter((c) => !c.exitosa);
    $("co-buenas").replaceChildren(...buenas.map(tarjeta));
    $("co-malas").replaceChildren(...malas.map(tarjeta));
    $("co-n-buenas").textContent = buenas.length;
    $("co-n-malas").textContent = malas.length;
    if (!buenas.length) $("co-buenas").innerHTML = '<p class="nota">Todavía no hay corridas que lleguen a la meta.</p>';
    if (!malas.length) $("co-malas").innerHTML = '<p class="nota">Ninguna.</p>';
  },
};
if (ex.corridas) corridas.mostrar(ex.corridas);
