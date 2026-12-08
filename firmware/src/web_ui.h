// Weboberfläche der CEC-Bridge (eine Seite, ohne externe Abhängigkeiten).
// Alle Aktionen laufen über /api/ (ohne Authentifizierung).
#pragma once
#include <pgmspace.h>

static const char kWebUi[] PROGMEM = R"HTML(<!doctype html>
<html lang="de"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>CEC-Bridge</title>
<style>
:root{--bg:#111418;--fg:#e6e6e6;--mut:#8a9099;--card:#1b2027;--acc:#3b82f6;--bad:#ef4444;--ok:#22c55e}
*{box-sizing:border-box}body{margin:0;font:14px/1.4 system-ui,sans-serif;background:var(--bg);color:var(--fg)}
header{padding:12px 16px;display:flex;gap:12px;align-items:center;border-bottom:1px solid #2a313a}
header h1{font-size:16px;margin:0}#st{color:var(--mut);font-size:12px}
main{display:grid;gap:12px;padding:12px;grid-template-columns:repeat(auto-fit,minmax(320px,1fr))}
section{background:var(--card);border-radius:8px;padding:12px}h2{font-size:13px;margin:0 0 8px;color:var(--mut);text-transform:uppercase;letter-spacing:.05em}
button{background:#2a313a;color:var(--fg);border:0;border-radius:6px;padding:8px 10px;cursor:pointer;margin:2px}
button.p{background:var(--acc)}button:hover{filter:brightness(1.2)}
input,select{background:#0d1014;color:var(--fg);border:1px solid #2a313a;border-radius:6px;padding:7px;margin:2px}
pre{background:#0d1014;border-radius:6px;padding:8px;max-height:320px;overflow:auto;margin:6px 0 0;font-size:12px;white-space:pre-wrap}
.pad{display:grid;grid-template-columns:repeat(3,64px);gap:4px}.pad button{margin:0}
table{border-collapse:collapse;width:100%;font-size:12px}td{padding:3px 4px;border-bottom:1px solid #2a313a}
.ok{color:var(--ok)}.bad{color:var(--bad)}
</style></head><body>
<header><h1>CEC-Bridge</h1><span id="st">…</span><span style="flex:1"></span>
</header>
<main>
<section><h2>TV</h2>
<button class="p" onclick="c('on')">Einschalten + Quelle</button><button onclick="c('standby')">Standby</button>
<button onclick="c('as')">Active Source</button><button onclick="c('inactive')">Inactive Source</button>
<button onclick="c('power')">Power-Status</button><button onclick="info()">TV-Info</button>
<table id="info"></table></section>
<section><h2>Fernbedienung</h2>
<div style="display:flex;gap:16px;flex-wrap:wrap"><div class="pad">
<span></span><button onclick="k('up')">▲</button><span></span>
<button onclick="k('left')">◀</button><button onclick="k('select')">OK</button><button onclick="k('right')">▶</button>
<button onclick="k('back')">↩</button><button onclick="k('down')">▼</button><button onclick="k('root-menu')">Menü</button></div>
<div><button onclick="k('vol-up')">Vol +</button><button onclick="k('vol-down')">Vol −</button><button onclick="k('mute')">Mute</button><br>
<button onclick="k('ch-up')">CH +</button><button onclick="k('ch-down')">CH −</button><button onclick="k('input-select')">Eingang</button><br>
<button onclick="k('play')">▶</button><button onclick="k('pause')">❚❚</button><button onclick="k('stop')">■</button></div></div>
<div><select id="keys"></select><button onclick="k(keys.value)">Taste senden</button></div></section>
<section><h2>Befehl</h2>
<div><select id="ops"></select><input id="la" value="0" size="2" title="Ziel (logische Adresse)"><input id="args" placeholder="Operanden hex" size="12">
<button onclick="c('send '+ops.value+' '+la.value+' '+args.value)">send</button><button onclick="c('ask '+ops.value+' '+la.value+' '+args.value)">ask</button></div>
<div><input id="cmd" placeholder="z.B. tx 40:04 / probe 0 all / scan" size="34" onkeydown="if(event.key=='Enter')c(cmd.value)"><button class="p" onclick="c(cmd.value)">Ausführen</button></div>
<pre id="out"></pre></section>
<section><h2>Lernen &amp; Makros</h2>
<div><input id="mname" placeholder="Name" size="14"><input id="msec" value="10" size="3"> s
<button onclick="c('learn '+mname.value+' '+msec.value).then(macros)">Mitschneiden</button></div>
<div><input id="mframes" placeholder="40:04,wait 200,4F:82:10:00" size="34"><button onclick="c('macro save '+mname.value+' '+mframes.value).then(macros)">Speichern</button></div>
<table id="mac"></table></section>
<section><h2>Bus</h2><button onclick="c('scan')">Geräte suchen</button><button onclick="c('probe 0')">TV proben</button>
<button onclick="c('probe 0 all')">TV voll proben</button><button onclick="c('status')">Status</button>
<pre id="log"></pre></section>
<section><h2>Firmware-Update</h2><div>GitHub-Release: <button onclick="c('ota')">Nach Update suchen</button><button onclick="if(confirm('Neueste Firmware von GitHub installieren? Danach Neustart.'))c('ota update')">Installieren</button></div>
<div>Datei: <input type="file" id="fw" accept=".bin"><button onclick="upd()">Hochladen</button><span id="upst"></span></div></section>
</main>
<script>
const $=id=>document.getElementById(id);let since=0;
async function api(p,o={}){const r=await fetch(p,o);let j;
 try{j=await r.json()}catch(e){j={ok:false,reply:'err HTTP '+r.status}}
 j.lines=j.lines||[];j.data=j.data||{};return j}
async function c(cmd){cmd=cmd.trim();if(!cmd)return;$('out').textContent='> '+cmd+'\n…';
 try{const j=await api('/api/cmd',{method:'POST',body:cmd,headers:{'Content-Type':'text/plain'}});
 $('out').innerHTML='&gt; '+esc(cmd)+'\n'+j.lines.map(esc).join('\n')+(j.lines.length?'\n':'')+'<span class="'+(j.ok?'ok':'bad')+'">'+esc(j.reply)+'</span>';return j}
 catch(e){$('out').textContent='Fehler: '+e}}
function k(n){return c('key '+n)}
function esc(s){return String(s).replace(/[&<>]/g,m=>({'&':'&amp;','<':'&lt;','>':'&gt;'}[m]))}
async function info(){const j=await c('tvinfo 0');if(!j)return;$('info').innerHTML=Object.entries(j.data).map(([a,b])=>'<tr><td>'+esc(a)+'</td><td>'+esc(b)+'</td></tr>').join('')}
async function macros(){const j=await api('/api/macros');if(!j.ok)return;$('mac').innerHTML=j.lines.map(n=>'<tr><td>'+esc(n)+'</td><td><button onclick="c(\'play '+n+'\')">▶</button><button onclick="c(\'macro show '+n+'\')">zeigen</button><button onclick="c(\'macro del '+n+'\').then(macros)">✕</button></td></tr>').join('')}
async function status(){try{const j=await api('/api/status');$('st').textContent=j.ok?j.reply.slice(3):j.reply}catch(e){$('st').textContent='offline'}}
async function poll(){try{const j=await api('/api/log?since='+since);if(j.next!==undefined){since=j.next;const l=$('log');for(const x of j.lines)l.textContent+=(x.ms/1000).toFixed(1)+' '+x.text+'\n';l.scrollTop=l.scrollHeight}}catch(e){}setTimeout(poll,1000)}
async function fill(id,p){const j=await api(p);if(!j.ok)return;$(id).innerHTML=j.lines.map(l=>{const [h,n]=l.split(' ');return'<option value="'+n+'">'+n+' ('+h+')</option>'}).join('')}
async function upd(){const f=$('fw').files[0];if(!f)return;$('upst').textContent=' lädt…';const fd=new FormData();fd.append('firmware',f);
 try{const r=await fetch('/api/update',{method:'POST',body:fd});const j=await r.json();$('upst').textContent=' '+j.reply}catch(e){$('upst').textContent=' Fehler: '+e}}
function init(){status();macros();fill('ops','/api/ops');fill('keys','/api/keys')}
init();poll();setInterval(status,10000);
</script></body></html>)HTML";

// Setup-Seite für den AP-/Captive-Portal-Betrieb
static const char kSetupUi[] PROGMEM = R"HTML(<!doctype html>
<html lang="de"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>CEC-Bridge Setup</title>
<style>body{margin:0;font:15px/1.4 system-ui,sans-serif;background:#111418;color:#e6e6e6}
main{max-width:420px;margin:0 auto;padding:20px}h1{font-size:18px}label{display:block;margin:12px 0 4px;color:#8a9099;font-size:13px}
input,select,button{width:100%;box-sizing:border-box;padding:10px;border-radius:6px;border:1px solid #2a313a;background:#0d1014;color:#e6e6e6;font-size:15px}
button{background:#3b82f6;border:0;margin-top:16px;cursor:pointer}small{color:#8a9099}#msg{margin-top:12px;white-space:pre-wrap}#msg:empty{display:none}#msg{background:#1b2027;border:1px solid #3b82f6;border-radius:8px;padding:10px}
code{background:#0d1014;padding:2px 4px;border-radius:4px;word-break:break-all}</style></head><body><main>
<h1>CEC-Bridge: WLAN einrichten</h1>
<div id="cur" style="background:#1b2027;border-radius:8px;padding:10px;font-size:13px">…</div>
<div id="msg"></div>
<label>Netzwerk</label><select id="list" onchange="if(this.value)ssid.value=this.value"><option value="">Suche läuft…</option></select>
<label>SSID</label><input id="ssid" autocomplete="off">
<label>Passwort</label><input id="psk" type="password" autocomplete="off">
<label>Hostname <small>(optional, Standard tvcec)</small></label><input id="hostname" autocomplete="off">
<button onclick="save()">Speichern und verbinden</button></main>
<script>
const $=id=>document.getElementById(id);
async function scan(){try{const r=await fetch('/setup/scan');const l=await r.json();l.sort((a,b)=>b.rssi-a.rssi);
 $('list').innerHTML='<option value="">– auswählen ('+l.length+' gefunden) –</option>'+l.map(n=>'<option>'+n.ssid.replace(/</g,'&lt;')+'</option>').join('')}
 catch(e){$('list').innerHTML='<option value="">Scan fehlgeschlagen</option>'}}
async function save(){const b=new URLSearchParams();for(const k of['ssid','psk','hostname'])b.append(k,$(k).value);
 $('msg').textContent='Speichere…';
 try{const r=await fetch('/setup/save',{method:'POST',body:b});const j=await r.json();
 if(!j.ok){$('msg').textContent=j.reply;return}
 conn(j.host)}catch(e){$('msg').textContent='Fehler: '+e}}
async function conn(host){try{await fetch('/setup/connect',{method:'POST'})}catch(e){}
 $('msg').innerHTML='Gespeichert. Verbinde mit '+$('ssid').value.replace(/</g,'&lt;')+' …\nDer Setup-AP wechselt dabei den Kanal, dieses Fenster kann sich schließen. Danach: http://'+host+'.local/';poll(host)}
async function poll(host){for(let i=0;i<20;i++){await new Promise(r=>setTimeout(r,2000));
 try{const j=await(await fetch('/setup/state')).json();if(j.state=='connected'){$('msg').innerHTML+='\n\nVerbunden: http://'+j.ip+'/ bzw. http://'+host+'.local/\nDer Setup-AP schaltet sich gleich ab.';return}}catch(e){}}
 $('msg').innerHTML+='\n\nKeine Antwort. Entweder verbunden (dann ist der AP weg, Web-UI unter http://'+host+'.local/) oder Passwort falsch (dann kommt der AP nach 45 s–2 min wieder).'}
async function cur(){try{const j=await(await fetch('/setup/info')).json();
 $('cur').innerHTML='WLAN: '+(j.ssid||'–')+' ('+j.state+')<br>Web-UI: http://'+j.host+'.local/';
 $('hostname').placeholder=j.host}catch(e){$('cur').textContent=''}}
cur();scan();
</script></main></body></html>)HTML";
