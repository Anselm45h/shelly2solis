#pragma once
#include <Arduino.h>

static const char INDEX_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="de"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Shelly2Solis</title>
<style>
body{font-family:system-ui,sans-serif;margin:0;background:#f3f4f6;color:#111}
main{max-width:720px;margin:auto;padding:12px}
h1{font-size:1.4em;margin:8px 0}h2{font-size:1.1em;margin:0 0 8px}
section{background:#fff;border-radius:8px;padding:12px 16px;margin:12px 0;box-shadow:0 1px 2px #0002}
table{width:100%;border-collapse:collapse}td{padding:3px 4px;border-bottom:1px solid #eee}
td:first-child{color:#555;width:45%}
.big{font-size:2em;font-weight:600}.ok{color:#15803d}.bad{color:#b91c1c}.warn{color:#b45309}
label{display:block;margin:8px 0 2px;color:#333}
input,select{width:100%;box-sizing:border-box;padding:7px;font-size:1em;border:1px solid #bbb;border-radius:5px}
button{margin-top:12px;padding:9px 16px;font-size:1em;border:0;border-radius:5px;background:#2563eb;color:#fff;cursor:pointer}
button.sec{background:#6b7280}small{color:#666}
</style></head><body><main>
<h1>Shelly2Solis</h1>

<section><h2>Live</h2>
<div><span class="big" id="p">–</span> <span id="pstate"></span></div>
<table id="live"></table></section>

<section><h2>Verlauf</h2>
<div style="display:flex;gap:12px;align-items:center;flex-wrap:wrap;margin-bottom:6px">
<span><span style="display:inline-block;width:14px;height:3px;background:#2563eb;vertical-align:middle"></span> Netz (Shelly)</span>
<span><span style="display:inline-block;width:14px;height:0;border-top:2px dashed #ea580c;vertical-align:middle"></span> Regelgröße ((Netz − Offset − Laden) × Verstärkung)</span>
<span style="margin-left:auto">Punkte <select id="hn" style="width:auto;padding:3px" onchange="draw()">
<option>100</option><option selected>300</option><option>600</option></select></span>
<label style="margin:0;display:inline"><input type="checkbox" id="hpause" style="width:auto"> Pause</label>
</div>
<canvas id="chart" style="width:100%;height:260px;display:block"></canvas>
<table id="hstat" style="margin-top:8px"></table>
<small>Statistik über den angezeigten Zeitraum. Ziel der Nulleinspeisung: Mittelwert knapp über 0, wenig Einspeisung,
kleine Schwankung. Bleibt der Wert dauerhaft im Minus, hilft ein positiver Offset in den Einstellungen.</small>
</section>

<section><h2>Selbstlernen</h2>
<small>Hinweis: Ist die Kopplung an den Solis aktiv, wirkt das Abfrageintervall nicht, dann zählt nur der Offset. Der ESP32 probiert alle Kombinationen aus Abfrageintervall (300–2000 ms) und Offset (0–100 W) durch, je
45 s einschwingen und 150 s messen, in mehreren Runden in zufälliger Reihenfolge. Bewertet wird die echte
Netzleistung: Bezug + Gewicht × Einspeisung (als mittlere Leistung, kleiner = besser), pro Kombination der Median.
Die beste Kombination wird am Ende automatisch gespeichert. Messungen, bei denen der Solis gar nicht regelt
(Akku leer oder voll, Last zu groß, Lademodus an), werden verworfen und später wiederholt. Am besten starten,
wenn der Akku etwa zwischen 20 und 90 % steht. Ein Neustart bricht das Lernen ab.</small>
<div style="display:flex;gap:12px;flex-wrap:wrap">
<div><label>Runden</label><select id="trounds" style="width:auto" onchange="testim()">
<option>2</option><option selected>3</option><option>4</option><option>5</option></select></div>
<div><label>Gewicht Einspeisung</label><input id="tweight" type="number" value="2" min="0" max="10" step="0.5" style="width:90px"></div>
<div><label>Dauer etwa</label><div id="testim" style="padding:8px 0"></div></div>
</div>
<button type="button" onclick="tune('start')">Lernen starten</button>
<button type="button" class="sec" onclick="tune('stop')">Abbrechen</button>
<div id="tstate" style="margin-top:10px;font-weight:600"></div>
<div style="overflow-x:auto"><table id="tres" style="margin-top:6px;text-align:center"></table></div>
<small id="tleg"></small>
</section>

<section><h2>Akku laden (Einspeisung simulieren)</h2>
<div id="chgst" style="font-weight:600">–</div>
<small>Dem Solis wird ein entsprechend verschobener Wert gemeldet. Er regelt das
aus, indem er so viel zusätzlich aus dem Netz nimmt: der Netzbezug steigt auf etwa diesen Wert, der Akku lädt mit
diesem Wert minus Hausverbrauch (plus PV-Überschuss). Nach einem Neustart ist der Lademodus immer aus.</small>
<label>Netzbezug zum Laden in W</label><input id="chgw" type="number" min="50" max="10000" step="50">
<label>Dauer in Minuten <small>(0 = bis Stop)</small></label><input id="chgmin" type="number" min="0" max="1440" step="5">
<button type="button" onclick="charge(1)">Laden starten</button>
<button type="button" class="sec" onclick="charge(0)">Stop</button>
</section>

<section><h2>Diagnose</h2><table id="diag"></table></section>

<section><h2>Ereignisse</h2>
<small>Die letzten 40 Auffälligkeiten seit dem Start (Shelly-Fehler, Failsafe, Pausen im Solis-Polling, WLAN, ungültige Bytes).
Geht beim Neustart verloren.</small>
<table id="events"></table></section>

<section><h2>Einstellungen</h2>
<form id="cfg" method="post" action="/save">
<label>WLAN (SSID)</label>
<input name="ssid" id="ssid" list="nets" autocomplete="off">
<datalist id="nets"></datalist>
<button type="button" class="sec" onclick="scan()">WLANs suchen</button> <small id="scanst"></small>
<label>WLAN-Passwort <small>(leer lassen = unverändert)</small></label>
<input name="pass" type="password" autocomplete="new-password">
<label>Shelly Pro 3EM Adresse (IP oder Hostname)</label>
<input name="shelly" id="shelly" placeholder="192.168.1.50">
<label>Leistung für den Solis</label>
<select name="phase" id="phase">
<option value="0">Summe aller 3 Phasen (saldierend, empfohlen)</option>
<option value="1">nur Phase A</option><option value="2">nur Phase B</option><option value="3">nur Phase C</option>
</select>
<label>Offset in W <small>(z.B. 20 = Solis regelt auf ca. 20 W Bezug)</small></label>
<input name="offset" id="offset" type="number" step="1">
<label>Shelly-Messung umkehren <small>(nur wenn die Shelly-Wandler verkehrt herum sitzen: Bezug wird negativ angezeigt)</small></label>
<select name="invert" id="invert"><option value="0">nein</option><option value="1">ja</option></select>
<label>Vorzeichen zum Solis umkehren <small>(ja = Standard für Solis RAI; nur ändern, wenn der Solis wegläuft statt zu regeln)</small></label>
<select name="invsolis" id="invsolis"><option value="1">ja</option><option value="0">nein</option></select>
<label>Regelverstärkung <small>(1 = Wert 1:1 an den Solis; 0,5 = halber Fehler gemeldet: weniger Überschwingen, regelt etwas langsamer; 0,1–2)</small></label>
<input name="gain" id="gain" type="number" min="0.1" max="2" step="0.05">
<label>Lademodus: Rampe in s <small>(Start/Stop des Lademodus wird über diese Zeit eingeblendet statt als Sprung; 0 = Sprung)</small></label>
<input name="ramp" id="ramp" type="number" min="0" max="600" step="1">
<label>Modbus: Wartezeit vor der Antwort in ms <small>(Pause zwischen Solis-Anfrage und Antwort, damit der Solis seinen Sender abschalten kann; 0–100, Standard 10; bei Zählerfehlern erhöhen, z. B. 20–30)</small></label>
<input name="rdelay" id="rdelay" type="number" min="0" max="100" step="1">
<label>Shelly-Abfrage zeitlich an den Solis koppeln</label>
<select name="sync" id="sync"><option value="1">ja: Messung kommt immer kurz vor der nächsten Solis-Anfrage (empfohlen)</option>
<option value="0">nein: festes Intervall</option></select>
<label>Shelly-Abfrageintervall in ms <small>(200–10000, Standard 500; bei Kopplung nur aktiv, solange der Solis nicht fragt)</small></label>
<input name="poll" id="poll" type="number" min="200" max="10000" step="50">
<label>Failsafe: max. Datenalter in ms <small>(danach antwortet der ESP32 dem Solis nicht mehr; mind. 2 × Abfrageintervall + 500)</small></label>
<input name="maxage" id="maxage" type="number" min="1000" max="60000" step="100">
<button type="submit">Speichern und neu starten</button>
</form></section>

<section><h2>Firmware-Update</h2>
<small>firmware.bin aus <code>.pio/build/esp32dev/</code> wählen (nach <code>pio run -e esp32dev</code>).
Passwort = OTA-Passwort (Standard <code>shelly2solis</code>). Während des Updates antwortet der ESP32 dem Solis kurz nicht.</small>
<label>Datei</label><input type="file" id="fwfile" accept=".bin">
<label>OTA-Passwort</label><input type="password" id="fwpw" autocomplete="off">
<button type="button" onclick="fwup()">Hochladen und neu starten</button>
<div id="fwst" style="margin-top:8px;font-weight:600"></div>
</section>

<section><h2>Gerät</h2>
<form method="post" action="/restart" style="display:inline"><button class="sec">Neustart</button></form>
<form method="post" action="/forget" style="display:inline" onsubmit="return confirm('WLAN-Daten löschen und in den Einrichtungsmodus wechseln?')">
<button class="sec">WLAN-Daten löschen</button></form>
</section>
</main>
<script>
const $=id=>document.getElementById(id);
function rows(t,arr){t.innerHTML=arr.map(r=>`<tr><td>${r[0]}</td><td class="${r[2]||''}">${r[1]}</td></tr>`).join('')}
function f(x,d){return x==null?'–':Number(x).toFixed(d)}
function age(ms){return ms<0?'nie':ms<2000?ms+' ms':(ms/1000).toFixed(1)+' s'}
function up(s){const d=Math.floor(s/86400),h=Math.floor(s%86400/3600),m=Math.floor(s%3600/60);return (d?d+' d ':'')+h+' h '+m+' min'}
async function load(){
 try{
  const s=await (await fetch('/api/status')).json();
  $('p').textContent=f(s.grid_power_w,0)+' W';
  $('pstate').textContent=s.fresh?(s.grid_power_w>=0?'Netzbezug':'Einspeisung'):'(keine aktuellen Daten)';
  if(s.charge_active){$('chgst').textContent='Lademodus AKTIV: '+s.charge_w+' W'+(s.charge_remaining_s>=0?', noch '+Math.ceil(s.charge_remaining_s/60)+' min':', bis Stop');$('chgst').className='warn'}
  else{$('chgst').textContent='Lademodus aus (normale Nulleinspeisung)';$('chgst').className='ok'}
  $('pstate').className=s.fresh?'':'bad';
  rows($('live'),[
   ['An den Solis gemeldet (Register 13)',f(s.power_w,0)+' W',s.charge_active?'warn':''],
   ['Spannung',f(s.voltage_v,1)+' V'],['Strom',f(s.current_a,2)+' A'],
   ['Scheinleistung',f(s.apparent_va,0)+' VA'],['Leistungsfaktor',f(s.pf,2)],['Frequenz',f(s.freq_hz,2)+' Hz'],
   ['Phasen (A / B / C)',s.phases.map(x=>f(x,0)).join(' / ')+' W'],
   ['Bezug gesamt',f(s.import_kwh,2)+' kWh'],['Einspeisung gesamt',f(s.export_kwh,2)+' kWh']]);
  rows($('diag'),[
   ['WLAN',s.wifi_connected?('verbunden mit „'+s.ssid+'“'):'nicht verbunden',s.wifi_connected?'ok':'bad'],
   ['WLAN-Fehler',s.wifi_error?(s.wifi_error+(s.wifi_failed_attempts?' ('+s.wifi_failed_attempts+' Fehlversuche)':'')):'–',s.wifi_error?'bad':''],
   ['IP-Adresse',s.ip||'–'],['Signalstärke',s.wifi_connected?s.rssi+' dBm':'–',s.rssi<-80?'warn':''],
   ['Einrichtungs-WLAN (AP)',s.ap_active?('aktiv: „'+s.ap_ssid+'“, '+s.ap_ip):'aus'],
   ['Shelly',s.shelly_host||'nicht eingestellt',s.shelly_host?'':'bad'],
   ['Shelly-Daten',s.fresh?'aktuell':'veraltet / keine',s.fresh?'ok':'bad'],
   ['Alter der Daten',age(s.data_age_ms)],['Shelly-Antwortzeit',s.shelly_latency_ms+' ms'],
   ['Shelly-Abfragen ok / Fehler',s.shelly_ok+' / '+s.shelly_errors],
   ['Shelly-Wiederholungen (1. Versuch fehlgeschlagen)',s.shelly_retries],
   ['Letzter Shelly-Fehler',s.shelly_last_error||'–',s.shelly_last_error?'warn':''],
   ['Anfragen vom Solis',s.modbus_requests],
   ['beantwortet / unterdrückt (Failsafe)',s.modbus_answered+' / '+s.modbus_suppressed,s.modbus_suppressed?'warn':''],
   ['Letzte Anfrage vom Solis',age(s.last_request_ms_ago),s.last_request_ms_ago<0||s.last_request_ms_ago>5000?'bad':'ok'],
   ['Ungültige Modbus-Bytes',s.modbus_garbage],
   ['Längste Modbus-Antwortdauer (inkl. Wartezeit '+s.reply_delay_ms+' ms)',s.modbus_reply_max_ms+' ms'],
   ['Längste Zeit bis Antwortbeginn',(s.modbus_reply_start_max_us/1000).toFixed(1)+' ms'],
   ['Bus belegt während der Wartezeit',s.modbus_busy_before_reply,s.modbus_busy_before_reply?'warn':''],
   ['Kopplung an Solis',!s.sync_enabled?'aus (festes Intervall)':s.sync_active?('aktiv: Shelly-Abfrage '+s.sync_delay_ms+' ms nach jeder Anfrage'):'wartet auf Solis-Anfragen',s.sync_enabled&&!s.sync_active?'warn':s.sync_active?'ok':''],
   ['Solis-Takt',s.solis_period_ms?s.solis_period_ms+' ms':'–'],
   ['Shelly-Antwortzeit Mittel ± Streuung',s.shelly_latency_avg_ms+' ± '+s.shelly_latency_dev_ms+' ms'],
   ['Datenalter bei Solis-Anfrage (Mittel / min / max)',s.age_at_request_avg_ms<0?'–':s.age_at_request_avg_ms+' / '+s.age_at_request_min_ms+' / '+s.age_at_request_max_ms+' ms'],
   ['Messung doppelt an Solis gegeben',s.modbus_repeats],
   ['Shelly-Wert unverändert zur Vorabfrage',s.shelly_same_value+' von '+s.shelly_ok],
   ['Laufzeit',up(s.uptime_s)],['Freier Speicher',Math.round(s.free_heap/1024)+' kB'],
   ['Letzter Neustart wegen',s.reset_reason],['Firmware',s.firmware]]);
 }catch(e){$('pstate').textContent='(Gerät nicht erreichbar)';$('pstate').className='bad'}
}
async function loadCfg(){
 const c=await (await fetch('/api/config')).json();
 $('ssid').value=c.ssid;$('shelly').value=c.shelly;$('phase').value=c.phase;
 $('offset').value=c.offset;$('invert').value=c.invert?1:0;$('invsolis').value=c.invert_solis?1:0;$('maxage').value=c.maxage;
 $('poll').value=c.poll;$('sync').value=c.sync?1:0;$('gain').value=c.gain;$('ramp').value=c.ramp;$('rdelay').value=c.reply_delay;$('chgw').value=c.charge_w;$('chgmin').value=c.charge_min;
}
async function charge(on){
 const b=new URLSearchParams({on:on,watts:$('chgw').value,minutes:$('chgmin').value});
 await fetch('/api/charge',{method:'POST',body:b});load();
}
async function scan(){
 $('scanst').textContent='suche …';
 for(let i=0;i<20;i++){
  const r=await (await fetch('/api/scan')).json();
  if(r.done){$('nets').innerHTML=r.networks.map(n=>`<option value="${n.ssid.replace(/"/g,'&quot;')}">${n.rssi} dBm</option>`).join('');
   $('scanst').textContent=r.networks.length+' gefunden, ins Feld klicken';return}
  await new Promise(x=>setTimeout(x,1000));
 }
 $('scanst').textContent='Suche fehlgeschlagen';
}
let H={seq:0,now:0,t:[],g:[],r:[]};
async function hist(){
 if($('hpause').checked)return;
 try{
  const d=await (await fetch('/api/history?since='+H.seq)).json();
  if(d.seq<H.seq)H={seq:0,now:0,t:[],g:[],r:[]};
  H.t.push(...d.t);H.g.push(...d.g);H.r.push(...d.r);
  const x=H.t.length-600;if(x>0){H.t.splice(0,x);H.g.splice(0,x);H.r.splice(0,x)}
  H.seq=d.seq;H.now=d.now;draw();
 }catch(e){}
}
function nice(v){const e=Math.pow(10,Math.floor(Math.log10(v))),m=v/e;return (m<=1?1:m<=2?2:m<=5?5:10)*e}
function draw(){
 const c=$('chart'),dpr=window.devicePixelRatio||1,W=c.clientWidth,Hh=c.clientHeight;
 c.width=W*dpr;c.height=Hh*dpr;const x=c.getContext('2d');x.scale(dpr,dpr);x.clearRect(0,0,W,Hh);
 const n=+$('hn').value,t=H.t.slice(-n),g=H.g.slice(-n),r=H.r.slice(-n);
 if(t.length<2){x.fillStyle='#666';x.fillText('noch keine Daten',10,20);rows($('hstat'),[]);return}
 let lo=Math.min(0,...g,...r),hi=Math.max(0,...g,...r);
 const step=nice(Math.max(hi-lo,100)/5);lo=Math.floor(lo/step)*step;hi=Math.ceil(hi/step)*step;if(hi==lo)hi=lo+step;
 const L=52,Rr=8,T=8,B=22,pw=W-L-Rr,ph=Hh-T-B,t0=t[0],t1=Math.max(t[t.length-1],t0+1);
 const X=v=>L+(v-t0)/(t1-t0)*pw,Y=v=>T+(hi-v)/(hi-lo)*ph;
 x.font='11px system-ui';x.textBaseline='middle';x.textAlign='right';
 for(let v=lo;v<=hi+1e-6;v+=step){x.strokeStyle=v==0?'#555':'#e5e7eb';x.lineWidth=v==0?1.2:1;
  x.beginPath();x.moveTo(L,Y(v));x.lineTo(W-Rr,Y(v));x.stroke();x.fillStyle='#555';x.fillText(v+' W',L-4,Y(v))}
 x.textAlign='center';x.textBaseline='top';const span=(t1-t0)/1000,ts=nice(span/6);
 for(let s=0;s<=span+1e-6;s+=ts){const px=X(t1-s*1000);x.fillStyle='#555';x.textAlign=s==0?'right':'center';x.fillText(s==0?'jetzt':'-'+Math.round(s)+' s',s==0?W-Rr:px,Hh-B+5)}
 // Einspeisung rot hinterlegen
 x.fillStyle='rgba(220,38,38,.15)';x.beginPath();x.moveTo(X(t[0]),Y(0));
 for(let i=0;i<t.length;i++)x.lineTo(X(t[i]),Y(Math.min(0,g[i])));x.lineTo(X(t[t.length-1]),Y(0));x.fill();
 const line=(a,col,dash,w)=>{x.strokeStyle=col;x.lineWidth=w;x.setLineDash(dash);x.beginPath();
  a.forEach((v,i)=>i?x.lineTo(X(t[i]),Y(v)):x.moveTo(X(t[i]),Y(v)));x.stroke();x.setLineDash([])};
 if(r.some((v,i)=>v!=g[i]))line(r,'#ea580c',[5,4],1.5);
 line(g,'#2563eb',[],1.8);
 // Statistik
 let sum=0,abs=0,sq=0,ex=0,imp=0,exp=0,neg=0;
 for(let i=0;i<g.length;i++){sum+=g[i];abs+=Math.abs(g[i]);if(g[i]<0)neg++;
  if(i){const dt=(t[i]-t[i-1])/3600000;if(g[i]>0)imp+=g[i]*dt;else exp-=g[i]*dt}}
 const m=sum/g.length;for(const v of g)sq+=(v-m)*(v-m);
 rows($('hstat'),[['Zeitraum',Math.round(span)+' s, '+g.length+' Messungen'],
  ['Mittelwert Netz',m.toFixed(0)+' W',m<0?'bad':''],['Min / Max',Math.min(...g)+' / '+Math.max(...g)+' W'],
  ['Schwankung (Standardabw.)',Math.sqrt(sq/g.length).toFixed(0)+' W'],['mittlere Abweichung von 0',(abs/g.length).toFixed(0)+' W'],
  ['Anteil Einspeisung',(100*neg/g.length).toFixed(0)+' %',neg?'warn':'ok'],
  ['Bezug / Einspeisung im Zeitraum',imp.toFixed(1)+' / '+exp.toFixed(1)+' Wh']]);
}
function fwup(){
 const f=$('fwfile').files[0];if(!f){$('fwst').textContent='Bitte Datei wählen';return}
 const fd=new FormData();fd.append('firmware',f,f.name);
 const x=new XMLHttpRequest();x.open('POST','/update?pw='+encodeURIComponent($('fwpw').value));
 x.upload.onprogress=e=>{if(e.lengthComputable)$('fwst').textContent='Lade hoch … '+Math.round(100*e.loaded/e.total)+' %'};
 x.onload=()=>{if(x.status==200){$('fwst').textContent='Update ok, Neustart … Seite lädt in 15 s neu.';$('fwst').className='ok';setTimeout(()=>location.reload(),15000)}
  else{$('fwst').textContent='Fehler: '+x.responseText;$('fwst').className='bad'}};
 x.onerror=()=>{$('fwst').textContent='Verbindung abgebrochen';$('fwst').className='bad'};
 $('fwst').className='';x.send(fd);
}
function hm(s){s=Math.max(0,s);const h=Math.floor(s/3600),m=Math.round(s%3600/60);return (h?h+' h ':'')+m+' min'}
function testim(){$('testim').textContent=hm($('trounds').value*20*195)}
async function tune(a){
 if(a=='start'&&!confirm('Selbstlernen starten? Es dauert etwa '+$('testim').textContent+'.'))return;
 const b=new URLSearchParams({action:a,rounds:$('trounds').value,weight:$('tweight').value});
 showTune(await (await fetch('/api/tune',{method:'POST',body:b})).json());
}
function showTune(t){
 const run=['settle','measure','wait'].includes(t.state);
 const st={idle:'Noch nicht gelernt. Aktuell: '+t.poll+' ms, Offset '+t.offset+' W.',
  settle:'Läuft: Versuch '+(t.done+1)+' von '+t.total+', schwingt ein …',
  measure:'Läuft: Versuch '+(t.done+1)+' von '+t.total+', misst …',
  wait:'Pausiert 10 min: der Solis regelt gerade nicht (Akku leer/voll?), dann geht es weiter.',
  done:'Fertig. '+t.msg,aborted:t.msg};
 $('tstate').textContent=st[t.state]+(run?' Noch etwa '+hm(t.remaining_s)+'. Gültig '+t.valid+', verworfen '+t.invalid+'.':'');
 $('tstate').className=t.state=='done'?'ok':t.state=='wait'||t.state=='aborted'?'warn':'';
 if(!t.results.some(r=>r.n)){$('tres').innerHTML='';$('tleg').textContent='';return}
 let h='<tr><td style="color:#555">Intervall / Offset</td>'+t.offsets.map(o=>'<td><b>'+o+' W</b></td>').join('')+'</tr>';
 t.polls.forEach((p,i)=>{h+='<tr><td><b>'+p+' ms</b></td>';t.offsets.forEach((o,j)=>{const c=i*t.offsets.length+j,r=t.results[c];
  const bg=c==t.best?'background:#dcfce7;':c==t.current?'background:#fef9c3;':'';
  h+='<td style="'+bg+'" title="'+(r.n?'Einspeisung '+r.exp.toFixed(0)+' % der Zeit, Mittel '+r.mean.toFixed(0)+' W, '+r.n+' Messungen':'')+'">'+
   (r.n?'<b>'+r.cost.toFixed(0)+'</b><br><small>'+r.exp.toFixed(0)+' % · '+r.n+'×</small>':'–')+'</td>'});h+='</tr>'});
 $('tres').innerHTML=h;
 $('tleg').textContent='Zelle: Kosten in W (fett, kleiner = besser), darunter Anteil Einspeisung und Anzahl Messungen. Grün = bestes Ergebnis, gelb = läuft gerade.';
}
async function loadTune(){try{showTune(await (await fetch('/api/tune')).json())}catch(e){}}
async function loadEv(){try{const d=await (await fetch('/api/events')).json();
 rows($('events'),d.events.length?d.events.map(e=>['vor '+age(d.now-e.t),e.msg]):[['–','keine']])}catch(e){}}
loadEv();setInterval(loadEv,5000);
testim();loadTune();setInterval(loadTune,5000);
window.addEventListener('resize',draw);
loadCfg();load();hist();setInterval(load,2000);setInterval(hist,1000);
</script></body></html>)HTML";

static const char SAVED_HTML[] PROGMEM = R"HTML(<!DOCTYPE html><html lang="de"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Shelly2Solis</title></head>
<body style="font-family:system-ui,sans-serif;max-width:600px;margin:40px auto;padding:0 12px">
<h2>Gespeichert, das Gerät startet neu.</h2>
<p>Hat sich das WLAN geändert, verbindet sich Shelly2Solis jetzt mit dem neuen Netz. Die Seite ist danach unter
<a href="http://shelly2solis.local/">http://shelly2solis.local/</a> oder der IP-Adresse aus dem Router erreichbar.
Ist noch ein Gerät mit dem Einrichtungs-WLAN verbunden, bleibt es nach der Verbindung noch 1 Minute aktiv; die Diagnose zeigt dort die neue IP an.</p>
<p>Klappt die Verbindung nicht, erscheint das Einrichtungs-WLAN nach etwa 30 Sekunden wieder.</p>
<p><a href="/">zurück</a></p></body></html>)HTML";
