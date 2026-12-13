// Visor en vivo de la cámara: lo sirve el ESP32-CAM en http://192.168.4.50/
// El video viene de http://<ip>:81/stream (MJPEG, otro servidor para no bloquear este).
// La página pide /estado cada ~600 ms (ROI, % oscuro, pared/libre, fps) y deja mover las ROI
// arrastrándolas sobre la imagen (esquina = tamaño), el umbral y el flash.
#pragma once

const char PAGINA_VISOR[] PROGMEM = R"HTML(<!doctype html>
<html lang="es"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Cámara del agente</title>
<style>
:root{--bg:#101317;--panel:#191e25;--borde:#2a313b;--txt:#e7eaef;--suave:#8b95a3;
--pared:#ff6161;--libre:#3fd08f;--acento:#5aa9ff}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--txt);font:14px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif}
header{display:flex;align-items:center;gap:10px;padding:10px 16px;border-bottom:1px solid var(--borde)}
h1{font-size:15px;margin:0;font-weight:600}
.punto{width:9px;height:9px;border-radius:50%;background:var(--pared);flex:none}
.punto.vivo{background:var(--libre);box-shadow:0 0 0 3px rgba(63,208,143,.18)}
#info{margin-left:auto;color:var(--suave);font-variant-numeric:tabular-nums;font-size:13px}
main{display:grid;grid-template-columns:minmax(0,1fr) 290px;gap:16px;padding:16px;max-width:1180px;margin:0 auto}
@media(max-width:820px){main{grid-template-columns:1fr}}
#vista{position:relative;aspect-ratio:4/3;background:#000;border-radius:10px;overflow:hidden;border:1px solid var(--borde)}
#vista img,#vista svg{position:absolute;inset:0;width:100%;height:100%;display:block}
#vista svg{touch-action:none}
#aviso{position:absolute;inset:0;display:grid;place-items:center;color:var(--suave);text-align:center;padding:16px}
.roi rect.caja{fill:transparent;stroke-width:2;vector-effect:non-scaling-stroke;cursor:move}
.roi rect.asa{cursor:nwse-resize;stroke:#000;stroke-width:1;vector-effect:non-scaling-stroke}
.roi text{font:600 11px system-ui,sans-serif;paint-order:stroke;stroke:#000;stroke-width:3px;pointer-events:none}
.oculto .roi{display:none}
aside{display:flex;flex-direction:column;gap:12px}
.tarjeta{background:var(--panel);border:1px solid var(--borde);border-radius:10px;padding:12px}
.tarjeta h2{font-size:12px;letter-spacing:.06em;text-transform:uppercase;color:var(--suave);margin:0 0 10px;font-weight:600}
.fila{display:flex;align-items:center;justify-content:space-between;gap:8px}
.medida+.medida{margin-top:12px}
.nombre{font-weight:600}
.estado{font-size:12px;font-weight:700;padding:2px 8px;border-radius:99px}
.estado.pared{background:rgba(255,97,97,.15);color:var(--pared)}
.estado.libre{background:rgba(63,208,143,.15);color:var(--libre)}
.barra{position:relative;height:8px;background:#0c0f13;border-radius:99px;margin-top:6px;overflow:hidden}
.barra i{position:absolute;inset:0 auto 0 0;border-radius:99px;transition:width .25s}
.barra b{position:absolute;top:-2px;bottom:-2px;width:2px;background:var(--txt);opacity:.7}
.pct{color:var(--suave);font-variant-numeric:tabular-nums;font-size:13px}
input[type=range]{width:100%;accent-color:var(--acento)}
.botones{display:grid;grid-template-columns:1fr 1fr;gap:8px}
button,.boton{appearance:none;border:1px solid var(--borde);background:#222933;color:var(--txt);border-radius:8px;
padding:8px 10px;font:inherit;cursor:pointer;text-align:center;text-decoration:none}
button:hover,.boton:hover{border-color:var(--acento)}
button.activo{background:var(--acento);border-color:var(--acento);color:#06121f;font-weight:600}
.nota{color:var(--suave);font-size:12px;margin:8px 0 0}
#msg{min-height:18px;color:var(--suave);font-size:12px}
</style></head>
<body>
<header><span class="punto" id="punto"></span><h1>Cámara del agente</h1><span id="info">conectando…</span></header>
<main>
  <div>
    <div id="vista">
      <div id="aviso">Esperando video…</div>
      <img id="img" alt="Video en vivo de la cámara">
      <svg id="svg" viewBox="0 0 320 240" preserveAspectRatio="none"></svg>
    </div>
    <p class="nota">Arriba = adelante (lejos). Arrastra una ROI para moverla y su esquina para cambiar el tamaño; se guarda al soltar.</p>
  </div>
  <aside>
    <div class="tarjeta"><h2>Paredes</h2><div id="medidas"></div></div>
    <div class="tarjeta">
      <h2>Umbral</h2>
      <div class="fila"><span>% oscuro para "pared"</span><span class="pct" id="umbralTxt">–</span></div>
      <input type="range" id="umbral" min="1" max="90" step="1">
    </div>
    <div class="tarjeta">
      <h2>Controles</h2>
      <div class="botones">
        <button id="bPausa">Pausar</button>
        <button id="bRoi" class="activo">ROI</button>
        <button id="bFlash">Flash</button>
        <a class="boton" href="/foto" target="_blank">Foto</a>
      </div>
      <p id="msg"></p>
    </div>
  </aside>
</main>
<script>
const $=s=>document.querySelector(s);
const img=$('#img'),svg=$('#svg'),vista=$('#vista');
const COLOR={1:'var(--pared)',0:'var(--libre)'};
let est=null,arr=null,pausado=false,flash=false,errores=0;

function abrir(){img.src='http://'+location.hostname+':81/stream?t='+Date.now()}
img.onload=()=>{$('#aviso').style.display='none'};
img.onerror=()=>{if(pausado)return;$('#aviso').style.display='';$('#aviso').textContent='Sin video, reintentando…';setTimeout(abrir,1500)};

function msg(t){$('#msg').textContent=t;clearTimeout(msg.t);msg.t=setTimeout(()=>$('#msg').textContent='',3000)}

function pintarRois(){
  if(!est)return;
  svg.innerHTML=est.rois.map((r,i)=>{
    const c=COLOR[r.pared];
    return `<g class="roi"><rect class="caja" data-i="${i}" data-m="mover" x="${r.x}" y="${r.y}" width="${r.w}" height="${r.h}" stroke="${c}"/>
    <rect class="asa" data-i="${i}" data-m="tam" x="${r.x+r.w-6}" y="${r.y+r.h-6}" width="10" height="10" fill="${c}"/>
    <text x="${r.x+3}" y="${r.y+13}" fill="${c}">${r.n} ${r.pct}%</text></g>`}).join('');
}

function pintarPanel(){
  $('#medidas').innerHTML=est.rois.map(r=>`<div class="medida">
    <div class="fila"><span class="nombre">${r.n}</span><span class="pct">${r.pct}%</span>
    <span class="estado ${r.pared?'pared':'libre'}">${r.pared?'PARED':'LIBRE'}</span></div>
    <div class="barra"><i style="width:${Math.min(100,r.pct)}%;background:${COLOR[r.pared]}"></i><b style="left:${est.umbral}%"></b></div></div>`).join('');
  $('#umbralTxt').textContent=est.umbral+'%';
  if(document.activeElement!==$('#umbral'))$('#umbral').value=est.umbral;
  $('#info').textContent=(est.camara?'':'⚠ cámara sin foto · ')+est.fps.toFixed(1)+' fps · Wi-Fi '+est.rssi+' dBm';
  flash=est.flash;$('#bFlash').classList.toggle('activo',flash);
}

async function estado(){
  try{
    const r=await fetch('/estado',{cache:'no-store'});
    const nuevo=await r.json();
    errores=0;$('#punto').classList.add('vivo');
    if(arr)nuevo.rois[arr.i]=Object.assign(nuevo.rois[arr.i],arr.r);
    est=nuevo;pintarPanel();if(!arr)pintarRois();
  }catch(e){
    if(++errores>2){$('#punto').classList.remove('vivo');$('#info').textContent='sin conexión con la cámara'}
  }
  setTimeout(estado,600);
}

function punto(e){const p=svg.createSVGPoint();p.x=e.clientX;p.y=e.clientY;return p.matrixTransform(svg.getScreenCTM().inverse())}
const lim=(v,a,b)=>Math.max(a,Math.min(b,Math.round(v)));
svg.addEventListener('pointerdown',e=>{
  const t=e.target;if(!t.dataset.m||!est)return;
  const i=+t.dataset.i,r=est.rois[i];
  arr={i,m:t.dataset.m,p0:punto(e),r0:{...r},r:{x:r.x,y:r.y,w:r.w,h:r.h}};
  svg.setPointerCapture(e.pointerId);e.preventDefault();
});
svg.addEventListener('pointermove',e=>{
  if(!arr)return;
  const p=punto(e),dx=p.x-arr.p0.x,dy=p.y-arr.p0.y,r0=arr.r0,r=arr.r;
  if(arr.m==='mover'){r.x=lim(r0.x+dx,0,320-r0.w);r.y=lim(r0.y+dy,0,240-r0.h)}
  else{r.w=lim(r0.w+dx,8,320-r0.x);r.h=lim(r0.h+dy,8,240-r0.y)}
  Object.assign(est.rois[arr.i],r);pintarRois();
});
async function soltar(){
  if(!arr)return;const {i,r}=arr;arr=null;
  try{const t=await(await fetch(`/roi?i=${i}&x=${r.x}&y=${r.y}&w=${r.w}&h=${r.h}`)).text();msg(t)}
  catch(e){msg('No se pudo guardar la ROI')}
}
svg.addEventListener('pointerup',soltar);svg.addEventListener('pointercancel',soltar);

$('#umbral').addEventListener('input',e=>$('#umbralTxt').textContent=e.target.value+'%');
$('#umbral').addEventListener('change',async e=>{try{msg(await(await fetch('/umbral?v='+e.target.value)).text())}catch(_){msg('No se pudo guardar')}});
$('#bPausa').onclick=e=>{
  pausado=!pausado;e.target.textContent=pausado?'Reanudar':'Pausar';e.target.classList.toggle('activo',pausado);
  if(pausado){img.removeAttribute('src');$('#aviso').style.display='';$('#aviso').textContent='Video en pausa'}else abrir();
};
$('#bRoi').onclick=e=>{vista.classList.toggle('oculto');e.target.classList.toggle('activo')};
$('#bFlash').onclick=async()=>{flash=!flash;$('#bFlash').classList.toggle('activo',flash);try{await fetch('/flash?v='+(flash?1:0))}catch(_){}};

abrir();estado();
</script>
</body></html>)HTML";
