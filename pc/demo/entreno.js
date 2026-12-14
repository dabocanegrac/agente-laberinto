// Pestaña «Entrenamiento»: juntar fotos con el carro, entrenar la red y subirla, sin terminal (pc/demo_entreno.py).
"use strict";

const en = { epocas: 40, vals: [], ocupado: null };
const NOMBRES_SALIDA = ["izq1", "der1", "fondo1", "izq2", "der2", "fondo2"];

async function post(ruta, cuerpo = {}) {
  const r = await fetch(ruta, { method: "POST", body: JSON.stringify(cuerpo) });
  const j = await r.json();
  if (!r.ok || j.error) aviso(j.error || "No se pudo", "err", 7000);
  return r.ok && !j.error;
}

function enLog(texto, clase = "") {
  const log = $("en-log");
  const d = document.createElement("div");
  d.className = clase;
  d.textContent = texto;
  log.appendChild(d);
  while (log.childElementCount > 400) log.firstChild.remove();
  log.scrollTop = log.scrollHeight;
}

function enEstado(est) {
  if (!est) return;
  en.ocupado = est.ocupado;
  $("en-total").textContent = est.fotos;
  const s = est.sesion || {};
  $("en-sesion").textContent = s.total ? `${s.paradas}/${s.total} paradas · ${s.fotos} fotos nuevas` : "—";
  $("en-barra").style.width = s.total ? `${(100 * s.paradas) / s.total}%` : "0";
  $("en-restaurar").disabled = !est.respaldo || !!est.ocupado;
  enBotones();
}

function enBotones() {
  const c = e.conectado, oc = en.ocupado;
  $("en-juntar").disabled = !c || !!oc || e.moviendo;
  $("en-parar").disabled = oc !== "juntar";
  $("en-entrenar").disabled = !!oc;
  $("en-subir").disabled = !c || !!oc;
  $("en-ocupado").textContent = oc ? { juntar: "juntando fotos…", entrenar: "entrenando…", subir: "subiendo al carro…" }[oc] : "";
}

// Una foto con su etiqueta: las paredes que dice el mapa, dibujadas encima.
function tarjetaFoto(f) {
  const d = document.createElement("div");
  d.className = "en-foto";
  const cv = document.createElement("canvas");
  cv.width = 64; cv.height = 48;
  const ctx = cv.getContext("2d"), img = ctx.createImageData(64, 48);
  let lo = 255, hi = 0;
  const px = [];
  for (let i = 0; i < 64 * 48; i++) { const v = parseInt(f.hex.substr(2 * i, 2), 16); px.push(v); lo = Math.min(lo, v); hi = Math.max(hi, v); }
  px.forEach((v, i) => { const g = hi > lo ? Math.round((255 * (v - lo)) / (hi - lo)) : v; img.data.set([g, g, g, 255], 4 * i); });
  ctx.putImageData(img, 0, 0);
  d.appendChild(cv);
  const t = document.createElement("div");
  const marca = (v) => (v < 0 ? "·" : v ? "■" : "□");
  const [i1, d1, f1, i2, d2, f2] = f.etiqueta;
  t.innerHTML = `<b>(${f.pose[0]},${f.pose[1]},${f.pose[2]})</b> sig ${marca(i1)}${marca(f1)}${marca(d1)} · 2ad ${marca(i2)}${marca(f2)}${marca(d2)}`;
  t.title = "izquierda · fondo · derecha (■ pared, □ libre, · fuera del laberinto)";
  d.appendChild(t);
  return d;
}

async function cargarFotos() {
  const lista = await (await fetch("/api/entreno/fotos?n=12")).json();
  $("en-galeria").replaceChildren(...lista.map(tarjetaFoto));
}

function graficaVal() {
  const svg = $("en-grafica"), n = en.epocas;
  const pts = en.vals.map((v, i) => `${(400 * (i + 1)) / n},${110 - 100 * v}`).join(" ");
  svg.innerHTML = `<line x1="0" y1="10" x2="400" y2="10" stroke="var(--rejilla)" stroke-dasharray="4 4"/>
    <text x="4" y="22" font-size="10" fill="var(--suave)">100 %</text>
    <line x1="0" y1="60" x2="400" y2="60" stroke="var(--rejilla)" stroke-dasharray="4 4"/>
    <text x="4" y="72" font-size="10" fill="var(--suave)">50 %</text>
    <polyline points="${pts}" fill="none" stroke="var(--acento)" stroke-width="2.5" vector-effect="non-scaling-stroke"/>`;
}

function resultado(r) {
  $("en-resultado").innerHTML = NOMBRES_SALIDA.map((k) => {
    const v = +r[k];
    return `<div class="ex-barra ${v >= 0.85 ? "si" : ""}"><span>${k}</span><div class="ex-tubo"><div style="width:${(v * 100).toFixed(0)}%"></div></div><b>${(v * 100).toFixed(0)}%</b></div>`;
  }).join("");
}

window.entreno = {
  evento(d) {
    if (d.estado) enEstado(d.estado);
    if (d.mensaje) { enLog(d.mensaje, d.ok === false ? "err" : "ok"); }
    if (d.fase === "foto" && d.foto) {
      $("en-galeria").prepend(tarjetaFoto(d.foto));
      while ($("en-galeria").childElementCount > 12) $("en-galeria").lastChild.remove();
    }
    if (d.fase === "entrenar" && d.epocas) { en.epocas = d.epocas; en.vals = []; graficaVal(); $("en-resultado").innerHTML = ""; }
    if (d.linea) enLog(d.linea, "h");
    if (d.epoca) { $("en-epoca").textContent = `época ${d.epoca[0]} de ${d.epoca[1]}`; en.epocas = d.epoca[1]; }
    if (d.val !== undefined) { en.vals.push(d.val); graficaVal(); }
    if (d.resultado) resultado(d.resultado);
    if (d.fase === "fin_juntar") aviso(d.mensaje, d.ok ? "ok" : "err", 7000);
    if (d.fase === "fin_entrenar") { aviso(d.mensaje, d.ok ? "ok" : "err", 7000); if (window.explorador) cargarModeloInfo(); }
    if (d.fase === "fin_subir") aviso(d.mensaje, d.ok ? "ok" : "err", 9000);
    if (d.fase === "libre") enBotones();
  },
  botones: enBotones,
};

function cargarModeloInfo() { fetch("/api/modelo").then((r) => r.json()).then((j) => { $("en-modelo").textContent = j.nota; }); }

$("en-juntar").onclick = async () => {
  if (!e.mapa) return;
  if (!confirm(`El carro va a recorrer todo «${e.mapa.nombre || $("sel-mapa").value}» desde la salida sacando fotos. ¿Está en la salida, mirando como dice el mapa?`)) return;
  await post("/api/entreno/juntar", { ruta: $("sel-mapa").value, tomas: +$("en-tomas").value, pausa: +$("en-pausa").value });
};
$("en-parar").onclick = () => post("/api/entreno/parar");
$("en-entrenar").onclick = () => post("/api/entreno/entrenar", { epocas: +$("en-epocas").value, fuerte: $("en-fuerte").checked });
$("en-restaurar").onclick = async () => { if (await post("/api/entreno/restaurar")) cargarModeloInfo(); };
$("en-subir").onclick = () => { if (confirm("Compilar el firmware con el modelo actual y subirlo al carro por Wi-Fi (se reinicia)?")) post("/api/entreno/subir"); };

fetch("/api/entreno/estado").then((r) => r.json()).then(enEstado);
cargarFotos();
cargarModeloInfo();
