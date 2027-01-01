// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
//
// The web page: one file, the coordinator's colours and controls (OEPL2_Coordinator static/css/app.css).
#pragma once
static const char PAGE_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>OEPL2 AP</title>
<style>
:root{--nav:#0d1a2e;--nav-ink:#c8d3e6;--nav-muted:#7d8ba3;--bg:#eef1f5;--card:#fff;--ink:#1c2430;--muted:#66707f;--line:#dde2e9;
--soft:#f5f7fa;--primary:#1c7ed6;--ok:#2f9e44;--fair:#e0b000;--bad:#e03131;--radius:10px;
--shadow:0 1px 2px rgba(16,24,40,.06),0 1px 3px rgba(16,24,40,.08);--mono:ui-monospace,"SFMono-Regular",Menlo,Consolas,monospace}
@media (prefers-color-scheme:dark){:root{--bg:#11161d;--card:#1a212b;--ink:#e5e9ef;--muted:#96a0ae;--line:#2a333f;--soft:#212a35;--shadow:0 1px 2px rgba(0,0,0,.4)}}
*{box-sizing:border-box}body{margin:0;font:14px/1.45 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;background:var(--bg);color:var(--ink)}
header{background:var(--nav);color:var(--nav-ink);padding:14px 20px;display:flex;align-items:center;gap:12px}
header b{font-size:17px;color:#fff}header span{color:var(--nav-muted);font-size:13px}
main{max-width:760px;margin:0 auto;padding:18px;display:grid;gap:14px}
.card{background:var(--card);border:1px solid var(--line);border-radius:var(--radius);box-shadow:var(--shadow);padding:14px 16px}
h2{font-size:15px;margin:0 0 10px}.row{display:flex;gap:10px;align-items:center;flex-wrap:wrap}.spacer{flex:1}
.kv{display:grid;grid-template-columns:150px 1fr;gap:4px 12px}.kv div:nth-child(odd){color:var(--muted)}
.mono{font-family:var(--mono);font-size:12px}.muted{color:var(--muted)}.small{font-size:12px}
.btn{display:inline-flex;align-items:center;gap:6px;padding:7px 12px;border:1px solid var(--line);border-radius:7px;background:var(--card);cursor:pointer;font:inherit;font-size:13px;color:inherit}
.btn:hover{background:var(--soft)}.btn.primary{background:var(--primary);border-color:var(--primary);color:#fff}.btn.danger{color:var(--bad)}
.btn:disabled{opacity:.5;cursor:default}
.input{padding:7px 10px;border:1px solid var(--line);border-radius:7px;background:var(--card);color:inherit;font:inherit;min-width:0}
.pill{display:inline-block;padding:1px 9px;border-radius:10px;font-size:12px;color:#fff;background:var(--muted)}
.pill.ok{background:var(--ok)}.pill.fair{background:var(--fair)}.pill.bad{background:var(--bad)}.pill.info{background:var(--primary)}
.nets{border:1px solid var(--line);border-radius:7px;max-height:220px;overflow:auto;margin:8px 0}
.nets div{padding:6px 10px;border-bottom:1px solid var(--line);cursor:pointer;display:flex}.nets div:hover{background:var(--soft)}
.nets div:last-child{border-bottom:0}pre{background:var(--soft);border-radius:7px;padding:8px;overflow:auto;margin:8px 0 0;font-size:11px}
.warn{border-left:3px solid var(--fair);padding:6px 10px;background:var(--soft);border-radius:4px}
.bar{height:8px;background:var(--soft);border-radius:4px;overflow:hidden;margin-top:6px}.bar i{display:block;height:100%;background:var(--primary)}
</style></head><body>
<header><b>OEPL2 AP</b><span id="dev"></span><span class="spacer"></span><span id="top"></span></header>
<main>
<div class="card" id="setup" hidden><h2>Setup</h2><p class="muted" style="margin-top:0">This access point has no WiFi connection yet.
Choose your network below. Once it is connected, add it in the coordinator: <b>Access points, Add access point, By IP</b>.</p></div>
<div class="card"><h2>Access point</h2><div class="kv" id="ap"></div></div>
<div class="card"><h2>WiFi</h2><div class="kv" id="wifi"></div>
 <form id="wf" class="row" style="margin-top:12px"><input class="input" name="ssid" id="ssid" placeholder="network" style="flex:1 1 160px">
 <input class="input" name="pass" type="password" placeholder="passphrase" style="flex:1 1 160px">
 <button class="btn primary">Save and join</button><button class="btn" type="button" id="scan">Find networks</button></form>
 <div class="nets" id="nets" hidden></div><div class="small muted" id="wmsg"></div></div>
<div class="card"><h2>Radio (ESP32-C6)</h2><div class="kv" id="c6"></div><div id="c6bar"></div>
 <div class="row" style="margin-top:12px"><button class="btn" id="c6r">Restart the radio</button>
 <button class="btn danger" id="c6f">Write OEPL2 AP again</button><span class="spacer"></span></div>
 <pre id="c6log" class="mono"></pre></div>
<div class="card"><h2>This firmware</h2><div class="kv" id="fw"></div>
 <form id="uf" class="row" style="margin-top:12px"><input type="file" name="f" accept=".bin" class="input" style="flex:1">
 <button class="btn">Install</button></form>
 <p class="small muted warn">An OEPL1 firmware file installed here takes this AP back to OEPL1. The coordinator updates this firmware by itself.</p>
 <div class="row"><span class="spacer"></span><button class="btn danger" id="rb">Restart</button></div></div>
</main>
<script>
const $=s=>document.querySelector(s),esc=s=>String(s==null?"":s).replace(/[&<>"]/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;"}[c]));
const kv=o=>Object.entries(o).map(([k,v])=>`<div>${esc(k)}</div><div>${v}</div>`).join("");
const pill=(t,c)=>`<span class="pill ${c}">${esc(t)}</span>`;
const post=(u,b)=>fetch(u,{method:"POST",body:b}).then(r=>r.text());
function dur(s){return s<120?s+" s":s<7200?Math.round(s/60)+" min":Math.round(s/3600)+" h"}
async function tick(){
 let s;try{s=await (await fetch("/api/status")).json()}catch(e){$("#top").innerHTML=pill("not reachable","bad");return}
 $("#dev").textContent=s.device+" · "+s.mac;
 const w=s.wifi;$("#setup").hidden=!w.hotspot||w.mode=="connected";
 $("#top").innerHTML=s.c6.state=="flashing"?pill("writing the radio","info"):!s.link.connected?pill("no coordinator","fair"):pill("linked","ok");
 $("#ap").innerHTML=kv({"Coordinator link":s.link.connected?pill("connected","ok")+` <span class="mono">${esc(s.link.peer)}</span>, ${dur(s.link.since_s)}`:pill("waiting","fair")+` on TCP port ${s.link.port}`,
  "Display channel":s.side.connected?pill("connected","ok")+` <span class="mono">${esc(s.side.peer)}</span>`:`<span class="muted">not connected (TCP port ${s.side.port})</span>`,
  "Name":esc(s.side.name||"–"),"Channel":s.side.channel>0?s.side.channel:(s.c6.channel||"–"),
  "Tags":s.side.connected?`${s.side.tags[1]} of ${s.side.tags[0]} online`:"–",
  "Traffic":`${Math.round(s.link.to_c6/1024)} KB to the radio, ${Math.round(s.link.from_c6/1024)} KB from it`});
 $("#wifi").innerHTML=kv({"Status":w.mode=="connected"?pill("connected","ok"):w.mode=="setup"?pill("setup","info"):pill("joining","fair"),
  "Network":esc(w.ssid||"–"),"Address":w.ip?`<span class="mono">${esc(w.ip)}</span>`:"–","Signal":w.rssi?w.rssi+" dBm":"–",
  "Setup hotspot":w.hotspot?esc(w.hotspot)+" (open)":"off"});
 const c=s.c6,st={running:pill("running","ok"),flashing:pill("writing "+c.flash_percent+"%","info"),failed:pill("failed","bad"),starting:pill("starting","fair"),unknown:pill("not answering","fair")}[c.state];
 $("#c6").innerHTML=kv({"State":st,"Firmware":c.version?"OEPL2 AP "+esc(c.version):"–","Coordinator session":c.coordinator?"yes":"no",
  "Channel":c.channel||"–","Carried image":"OEPL2 AP "+esc(c.image),"Last write":esc(c.flash_msg||"–")});
 $("#c6bar").innerHTML=c.state=="flashing"?`<div class="bar"><i style="width:${c.flash_percent}%"></i></div>`:"";
 $("#c6log").textContent=c.log.join("\n")||"(nothing from the radio's console yet)";
 $("#fw").innerHTML=kv({"Firmware":esc(s.marker),"Up":dur(s.uptime),"Update":s.ota.active||s.ota.msg?esc(s.ota.msg)+(s.ota.active?" "+s.ota.percent+"%":""):"–"});
}
$("#scan").onclick=async()=>{$("#nets").hidden=false;$("#nets").innerHTML='<div class="muted">Looking…</div>';
 const l=await (await fetch("/api/scan")).json();l.sort((a,b)=>b.rssi-a.rssi);
 $("#nets").innerHTML=l.map(n=>`<div data-s="${esc(n.ssid)}"><span>${esc(n.ssid)||"<i>hidden</i>"}</span><span class="spacer"></span><span class="muted">${n.rssi} dBm${n.open?" · open":""}</span></div>`).join("")||'<div class="muted">No networks found</div>'};
$("#nets").onclick=e=>{const d=e.target.closest("[data-s]");if(d){$("#ssid").value=d.dataset.s;$("#wf").pass.focus()}};
$("#wf").onsubmit=async e=>{e.preventDefault();$("#wmsg").textContent=await post("/api/wifi",new URLSearchParams(new FormData(e.target)))};
$("#c6r").onclick=()=>post("/api/c6/reset");
$("#c6f").onclick=()=>{if(confirm("Write the OEPL2 AP firmware to the radio again? It loses its link key: the coordinator must claim it again within 10 minutes."))post("/api/c6/flash")};
$("#rb").onclick=()=>{if(confirm("Restart this access point?"))post("/api/reboot")};
$("#uf").onsubmit=async e=>{e.preventDefault();const f=e.target.f.files[0];if(!f)return;
 if(!confirm("Install "+f.name+" on this access point?"))return;const d=new FormData();d.append("f",f,f.name);alert(await post("/api/update",d))};
tick();setInterval(tick,2000);
</script></body></html>)HTML";
