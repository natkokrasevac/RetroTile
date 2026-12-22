// RetroTile - Embedded single-page Web Dashboard UI.
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace fwd::web_ui
{

inline constexpr const char kIndexHtml[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>RetroTile Dashboard</title>
<style>
:root{--bg:#060a14;--panel:#0f1629;--panel2:#162038;--border:#243252;--text:#eef2ff;--muted:#94a3b8;--accent:#2563eb;--accent2:#38bdf8;--gold:#f5b942;--ok:#22c55e;--danger:#ef4444}
*{box-sizing:border-box}
body{margin:0;font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif;background:radial-gradient(circle at top,#121f3d 0%,var(--bg) 58%);color:var(--text);min-height:100vh}
header{position:sticky;top:0;z-index:20;background:rgba(6,10,20,.9);backdrop-filter:blur(12px);border-bottom:1px solid var(--border);padding:14px 20px;display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:12px}
.brand{display:flex;align-items:center;gap:10px;font-weight:700;font-size:18px}
.brand span{font-size:12px;color:var(--accent2);background:rgba(56,189,248,.12);padding:2px 9px;border-radius:999px;border:1px solid rgba(56,189,248,.28)}
nav{display:flex;gap:6px}
nav button{background:transparent;color:var(--muted);border:1px solid transparent;padding:8px 14px;border-radius:10px;cursor:pointer;font-size:14px;font-weight:600}
nav button.active{color:#fff;background:var(--accent)}
main{max-width:1180px;margin:22px auto;padding:0 18px 64px}
.tab{display:none}.tab.active{display:block}
.toolbar{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:10px;margin-bottom:16px}
.btn{background:var(--panel2);color:var(--text);border:1px solid var(--border);padding:8px 14px;border-radius:10px;cursor:pointer;font-size:13px;font-weight:600;display:inline-flex;align-items:center;gap:6px}
.btn:hover{border-color:#3b5280;background:#1c2947}
.btn:disabled{opacity:.5;cursor:not-allowed}
.btn-primary{background:var(--accent);border-color:#3b82f6;color:#fff}.btn-primary:hover{background:#1d4ed8}
.btn-danger{background:rgba(239,68,68,.15);border-color:rgba(239,68,68,.4);color:#fca5a5}.btn-danger:hover{background:rgba(239,68,68,.28)}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(310px,1fr));gap:14px}
.card{background:var(--panel);border:1px solid var(--border);border-radius:14px;padding:15px;display:flex;flex-direction:column;gap:11px}
.card-head{display:flex;gap:12px;align-items:center}
.card-icon{width:68px;height:68px;border-radius:14px;object-fit:cover;background:#090e1c;border:1px solid var(--border);flex-shrink:0}
.card-title{font-weight:700;font-size:15px}
.meta{font-size:12px;color:var(--muted);display:flex;flex-wrap:wrap;gap:6px;margin-top:4px}
.pill{background:var(--panel2);border:1px solid var(--border);padding:2px 7px;border-radius:6px;font-size:11px;color:#cbd5e1}
.pill.ok{border-color:rgba(34,197,94,.4);color:#86efac;background:rgba(34,197,94,.1)}
.pill.gold{border-color:rgba(245,185,66,.45);color:var(--gold);background:rgba(245,185,66,.12)}
.desc{font-size:12px;color:var(--muted);line-height:1.4;min-height:16px}
.actions{display:flex;gap:7px;flex-wrap:wrap}
.panel{background:var(--panel);border:1px solid var(--border);border-radius:14px;padding:18px;margin-bottom:16px}
.panel h2{margin:0 0 12px;font-size:16px}
label{display:block;font-size:13px;color:var(--muted);margin:10px 0 5px}
input[type=text],textarea,select{width:100%;background:#090e1c;color:var(--text);border:1px solid var(--border);border-radius:10px;padding:9px 12px;font-size:14px;outline:none;font-family:inherit}
textarea{min-height:70px;resize:vertical}
input:focus,textarea:focus,select:focus{border-color:var(--accent2)}
.row{display:grid;grid-template-columns:1fr 1fr;gap:14px}
@media(max-width:720px){.row{grid-template-columns:1fr}}
.check{display:flex;align-items:center;gap:9px;margin:10px 0;font-size:14px;cursor:pointer}
.check input{width:17px;height:17px;accent-color:var(--accent)}
.gamelist{max-height:280px;overflow:auto;border:1px solid var(--border);border-radius:10px;background:#090e1c;margin-top:8px}
.gitem{padding:9px 12px;border-bottom:1px solid rgba(36,50,82,.55);display:flex;justify-content:space-between;align-items:center;cursor:pointer;font-size:13px}
.gitem:hover{background:rgba(37,99,235,.15)}.gitem.sel{background:rgba(37,99,235,.32)}
.modal-bg{position:fixed;inset:0;background:rgba(0,0,0,.78);backdrop-filter:blur(6px);display:none;align-items:center;justify-content:center;padding:20px;z-index:40}
.modal{background:var(--panel);border:1px solid var(--border);border-radius:18px;width:min(1140px,96vw);max-height:92vh;display:flex;flex-direction:column;overflow:hidden;box-shadow:0 24px 64px rgba(0,0,0,.65)}
.modal-head{padding:18px 24px;border-bottom:1px solid var(--border);display:flex;justify-content:space-between;align-items:center;gap:12px}
.modal-body{padding:22px 24px;overflow:auto;display:flex;flex-direction:column;gap:20px}
.sec-title{font-size:12px;font-weight:700;letter-spacing:.08em;text-transform:uppercase;color:var(--accent2);margin-bottom:10px}
.cur-art{display:grid;grid-template-columns:160px 1fr 1fr 190px;gap:14px}
@media(max-width:900px){.cur-art{grid-template-columns:1fr 1fr}}
.media-card{background:#090e1c;border:1px solid var(--border);border-radius:12px;padding:12px;display:flex;flex-direction:column;gap:8px}
.media-card .mhead{display:flex;justify-content:space-between;align-items:center;font-size:12px;font-weight:700;color:var(--text)}
.media-box{height:126px;border-radius:8px;background:#050811;border:1px solid rgba(36,50,82,.6);display:flex;align-items:center;justify-content:center;overflow:hidden;position:relative;color:var(--muted);font-size:12px}
.media-box img{width:100%;height:100%;object-fit:contain;display:block}
.media-box.cover img{object-fit:cover}
.media-actions{display:flex;gap:6px;flex-wrap:wrap}
.media-actions .btn{padding:5px 9px;font-size:12px;flex:1;justify-content:center}
.art-grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(195px,1fr));gap:12px}
.art-item{background:#090e1c;border:1px solid var(--border);border-radius:10px;overflow:hidden;cursor:pointer;display:flex;flex-direction:column}
.art-item:hover{border-color:var(--accent2)}
.art-item img{width:100%;height:132px;object-fit:contain;background:#050810}
.art-item span{font-size:11px;color:var(--muted);padding:7px 9px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.toast{position:fixed;bottom:18px;right:18px;background:#111c36;border:1px solid var(--accent2);color:#fff;padding:11px 16px;border-radius:12px;font-size:13px;box-shadow:0 10px 30px rgba(0,0,0,.5);display:none;z-index:60;max-width:420px}
.toast.err{border-color:var(--danger);background:#2a1218}
.hint{font-size:12px;color:var(--muted)}
</style>
</head>
<body>
<header>
  <div class="brand">RetroTile <span id="statusPill">Connecting...</span></div>
  <nav>
    <button class="active" data-tab="tiles">Game Tiles</button>
    <button data-tab="create">New Tile</button>
  </nav>
</header>

<main>
  <section id="tab-tiles" class="tab active">
    <div class="toolbar">
      <div class="hint" id="tilesSummary">Loading tiles...</div>
      <div style="display:flex;gap:8px">
        <input type="text" id="filterInput" placeholder="Filter tiles..." style="width:210px" oninput="renderTiles()">
        <button class="btn" onclick="loadTiles()">Refresh</button>
      </div>
    </div>
    <div id="tilesGrid" class="grid"></div>
  </section>

  <section id="tab-create" class="tab">
    <div class="panel">
      <h2>Create New Game Tile</h2>
      <div class="row">
        <div>
          <label>Target Emulator / App</label>
          <select id="newTarget" onchange="loadLibrary()"></select>
        </div>
        <div>
          <label>Display Name</label>
          <input type="text" id="newName" placeholder="e.g. FlatOut 2">
        </div>
      </div>
      <label>Game Library <span class="hint" id="libCount"></span></label>
      <div id="libList" class="gamelist"><div style="padding:14px" class="hint">Select a target emulator above.</div></div>
      <div class="row">
        <div>
          <label>ROM / Game Path</label>
          <input type="text" id="newRom" placeholder="/mnt/usb0/...">
        </div>
        <div>
          <label>Home Screen Description (optional)</label>
          <div style="display:flex;gap:8px">
            <input type="text" id="newDesc" placeholder="Auto-filled or custom tagline">
            <button class="btn" onclick="fetchDesc('newName','newDesc')">Auto</button>
          </div>
        </div>
      </div>
      <label class="check"><input type="checkbox" id="newAutoArt" checked> Auto-fill Icon, Background, Logo &amp; Description on create</label>
      <label class="check"><input type="checkbox" id="newExit" checked> Exit emulator when quitting game</label>
      <div style="margin-top:14px;display:flex;gap:10px;align-items:center">
        <button class="btn btn-primary" id="btnCreate" onclick="createTile()">Create Tile</button>
        <span class="hint" id="createMsg"></span>
      </div>
    </div>
  </section>
</main>

<div id="editModal" class="modal-bg" onclick="if(event.target===this)closeEdit()">
  <div class="modal">
    <div class="modal-head">
      <div style="display:flex;align-items:center;gap:10px">
        <b id="edHeader" style="font-size:18px">Edit Tile</b>
        <span class="pill" id="edTid"></span>
        <span class="pill" id="edTarget"></span>
      </div>
      <div style="display:flex;gap:8px">
        <button class="btn btn-primary" id="btnAutoFill" onclick="autoFillEdit()">Auto-Fill All</button>
        <button class="btn btn-danger" onclick="clearArt('all')">Clear Optional</button>
        <button class="btn" onclick="closeEdit()">Close</button>
      </div>
    </div>
    <div class="modal-body">
      <div>
        <div class="sec-title">Current Art &amp; Media</div>
        <div class="cur-art">
          <div class="media-card">
            <div class="mhead"><span>Tile Icon</span><span class="pill ok" id="stIcon">Set</span></div>
            <div class="media-box cover" id="prevIcon">None</div>
            <div class="media-actions">
              <label class="btn" style="margin:0;cursor:pointer">Upload<input type="file" accept="image/*" style="display:none" onchange="uploadFile('icon',this)"></label>
            </div>
          </div>
          <div class="media-card">
            <div class="mhead"><span>Background (16:9)</span><span class="pill" id="stBg">None</span></div>
            <div class="media-box cover" id="prevBg">No background</div>
            <div class="media-actions">
              <label class="btn" style="margin:0;cursor:pointer">Upload<input type="file" accept="image/*" style="display:none" onchange="uploadFile('background',this)"></label>
              <button class="btn btn-danger" onclick="clearArt('background')">Clear</button>
            </div>
          </div>
          <div class="media-card">
            <div class="mhead"><span>Home Logo</span><span class="pill" id="stLogo">None</span></div>
            <div class="media-box" id="prevLogo">No logo</div>
            <div class="media-actions">
              <label class="btn" style="margin:0;cursor:pointer">Upload<input type="file" accept="image/*" style="display:none" onchange="uploadFile('logo',this)"></label>
              <button class="btn btn-danger" onclick="clearArt('logo')">Clear</button>
            </div>
          </div>
          <div class="media-card">
            <div class="mhead"><span>Home Music</span><span class="pill" id="stMusic">None</span></div>
            <div class="media-box" id="prevMusic" style="flex-direction:column;gap:4px">No music</div>
            <div class="media-actions">
              <label class="btn" style="margin:0;cursor:pointer">Upload<input type="file" accept="audio/*,.at9" style="display:none" onchange="uploadFile('music',this)"></label>
              <button class="btn btn-danger" onclick="clearArt('music')">Clear</button>
            </div>
          </div>
        </div>
      </div>

      <div>
        <div class="sec-title">Tile Details</div>
        <div class="row">
          <div>
            <label style="margin-top:0">Display Name</label>
            <input type="text" id="edName">
          </div>
          <div>
            <label style="margin-top:0">Description (shown under Home Logo)</label>
            <div style="display:flex;gap:8px">
              <input type="text" id="edDesc" maxlength="180" placeholder="Short game tagline...">
              <button class="btn" onclick="fetchDesc('edName','edDesc')">Auto</button>
            </div>
          </div>
        </div>
        <div style="margin-top:12px">
          <button class="btn btn-primary" onclick="saveEdit()">Save Details</button>
        </div>
      </div>

      <div>
        <div class="sec-title">SteamGridDB Art Picker</div>
        <div style="display:flex;gap:8px;flex-wrap:wrap">
          <input type="text" id="sgdbQuery" style="flex:1;min-width:220px" placeholder="Search SteamGridDB..." onkeydown="if(event.key==='Enter')searchSgdb()">
          <select id="sgdbKind" style="width:170px" onchange="if(curSgdbGame)loadSgdbAssets(curSgdbGame)">
            <option value="icon">Icons</option>
            <option value="background">Backgrounds</option>
            <option value="logo">Logos</option>
          </select>
          <button class="btn" onclick="searchSgdb()">Search</button>
        </div>
        <div id="sgdbGames" style="display:flex;gap:6px;flex-wrap:wrap;margin-top:10px"></div>
        <div id="sgdbAssets" class="art-grid" style="margin-top:12px"></div>
      </div>
    </div>
  </div>
</div>

<div id="toast" class="toast"></div>

<script>
let tiles=[], targets=[], curTile=null, curSgdbGame=0;
document.querySelectorAll('nav button').forEach(b=>b.onclick=()=>{
  document.querySelectorAll('nav button').forEach(x=>x.classList.remove('active'));
  document.querySelectorAll('.tab').forEach(x=>x.classList.remove('active'));
  b.classList.add('active');
  document.getElementById('tab-'+b.dataset.tab).classList.add('active');
  if(b.dataset.tab==='create'&&!targets.length)loadTargets();
});
function toast(msg,err=false){
  const t=document.getElementById('toast');
  t.textContent=msg;t.className='toast'+(err?' err':'');t.style.display='block';
  clearTimeout(t._tm);t._tm=setTimeout(()=>t.style.display='none',4000);
}
function esc(s){return String(s??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]))}
async function api(url,opt){
  const r=await fetch(url,opt);
  const d=await r.json().catch(()=>({ok:false,error:'Invalid response'}));
  if(!r.ok||d.ok===false)throw new Error(d.error||('HTTP '+r.status));
  return d;
}
async function loadStatus(){
  try{
    const s=await api('/api/status');
    document.getElementById('statusPill').textContent='Online · Port '+s.port;
  }catch(e){document.getElementById('statusPill').textContent='Offline';}
}
async function loadTiles(){
  try{
    const d=await api('/api/tiles');
    tiles=d.tiles||[];
    renderTiles();
  }catch(e){toast(e.message,true);}
}
function renderTiles(){
  const q=(document.getElementById('filterInput').value||'').toLowerCase();
  const list=tiles.filter(t=>!q||t.display_name.toLowerCase().includes(q)||t.title_id.toLowerCase().includes(q)||t.target_name.toLowerCase().includes(q));
  document.getElementById('tilesSummary').textContent=`${list.length} of ${tiles.length} game tile${tiles.length===1?'':'s'}`;
  const g=document.getElementById('tilesGrid');
  if(!list.length){g.innerHTML='<div class="panel" style="grid-column:1/-1;text-align:center;color:var(--muted)">No game tiles found.</div>';return;}
  const ts=Date.now();
  g.innerHTML=list.map(t=>`<div class="card">
    <div class="card-head">
      <img class="card-icon" src="/api/tiles/${esc(t.title_id)}/icon?t=${ts}" onerror="this.style.visibility='hidden'">
      <div style="min-width:0;flex:1">
        <div class="card-title">${esc(t.display_name||t.title_id)}</div>
        <div class="meta">
          <span class="pill">${esc(t.title_id)}</span>
          <span class="pill">${esc(t.target_name)}</span>
          ${t.has_backgrounds?'<span class="pill ok">BG</span>':''}
          ${t.has_logo?'<span class="pill ok">Logo</span>':''}
          ${t.has_music?'<span class="pill ok">Music</span>':''}
          ${t.ra_supported?'<span class="pill gold">RA</span>':''}
        </div>
      </div>
    </div>
    <div class="desc">${esc(t.description||'')}</div>
    <div class="actions">
      <button class="btn btn-primary" onclick="openEdit('${esc(t.title_id)}')">Edit / Art</button>
      <button class="btn btn-danger" onclick="deleteTile('${esc(t.title_id)}','${esc(t.display_name)}')">Delete</button>
    </div>
  </div>`).join('');
}
async function loadTargets(){
  try{
    const d=await api('/api/targets');
    targets=d.targets||[];
    document.getElementById('newTarget').innerHTML=targets.map(t=>`<option value="${esc(t.title_id)}">${esc(t.name)}${t.ra_supported?' (RA Trophies)':''}</option>`).join('');
    loadLibrary();
  }catch(e){toast(e.message,true);}
}
async function loadLibrary(){
  const tid=document.getElementById('newTarget').value;
  const box=document.getElementById('libList');
  box.innerHTML='<div style="padding:12px" class="hint">Scanning library...</div>';
  try{
    const d=await api('/api/library?target='+encodeURIComponent(tid));
    const games=d.games||[];
    document.getElementById('libCount').textContent=`(${games.length} found)`;
    if(!games.length){box.innerHTML='<div style="padding:12px" class="hint">No scanned games — enter a ROM path below.</div>';return;}
    box.innerHTML=games.map((g,i)=>`<div class="gitem" onclick="pickLib(${i},this)" data-name="${esc(g.name)}" data-path="${esc(g.path)}">
      <span>${esc(g.name)}</span>
      <span>${g.has_tile?'<span class="pill ok">Tile exists</span>':''} <span class="pill">${esc(g.kind||'ROM')}</span></span>
    </div>`).join('');
  }catch(e){box.innerHTML='<div style="padding:12px" class="hint">'+esc(e.message)+'</div>';}
}
function pickLib(i,el){
  document.querySelectorAll('.gitem').forEach(x=>x.classList.remove('sel'));
  el.classList.add('sel');
  document.getElementById('newName').value=el.dataset.name;
  document.getElementById('newRom').value=el.dataset.path;
}
async function fetchDesc(nameId,descId){
  const q=document.getElementById(nameId).value.trim();
  if(!q){toast('Enter a game name first',true);return;}
  toast('Fetching description...');
  try{
    const d=await api('/api/desc?q='+encodeURIComponent(q));
    if(d.description){document.getElementById(descId).value=d.description;toast('Description loaded');}
    else toast('No description found',true);
  }catch(e){toast(e.message,true);}
}
async function createTile(){
  const btn=document.getElementById('btnCreate');
  const msg=document.getElementById('createMsg');
  btn.disabled=true;msg.textContent='Creating tile (this may take a few seconds if Auto-Fill is enabled)...';
  try{
    const d=await api('/api/tiles/create',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({
      target:document.getElementById('newTarget').value,
      display_name:document.getElementById('newName').value.trim(),
      rom:document.getElementById('newRom').value.trim(),
      description:document.getElementById('newDesc').value.trim(),
      auto_art:document.getElementById('newAutoArt').checked,
      exit_after_game:document.getElementById('newExit').checked
    })});
    toast('Created '+d.title_id+'!');
    msg.textContent='Created '+d.title_id;
    await loadTiles();
    document.querySelector('nav button[data-tab="tiles"]').click();
  }catch(e){toast(e.message,true);msg.textContent=e.message;}
  finally{btn.disabled=false;}
}
function renderEditPreviews(){
  if(!curTile)return;
  const ts=Date.now();
  const tid=esc(curTile.title_id);
  document.getElementById('edHeader').textContent=curTile.display_name||curTile.title_id;
  document.getElementById('edTid').textContent=curTile.title_id;
  document.getElementById('edTarget').textContent=curTile.target_name||curTile.target;
  const setSt=(id,ok,lbl)=>{const el=document.getElementById(id);el.textContent=ok?lbl:'None';el.className='pill'+(ok?' ok':'');};
  setSt('stIcon',curTile.has_icon,'Set');
  setSt('stBg',curTile.has_backgrounds,'Set');
  setSt('stLogo',curTile.has_logo,'Set');
  setSt('stMusic',curTile.has_music,'ATRAC9');
  document.getElementById('prevIcon').innerHTML=curTile.has_icon?`<img src="/api/tiles/${tid}/icon?t=${ts}">`:'No icon';
  document.getElementById('prevBg').innerHTML=curTile.has_backgrounds?`<img src="/api/tiles/${tid}/background?t=${ts}">`:'No background';
  document.getElementById('prevLogo').innerHTML=curTile.has_logo?`<img src="/api/tiles/${tid}/logo?t=${ts}" style="padding:10px">`:'No logo';
  document.getElementById('prevMusic').innerHTML=curTile.has_music?'<div style="font-size:24px">&#9835;</div><div>snd0.at9 set</div>':'No music';
}
function openEdit(tid){
  curTile=tiles.find(t=>t.title_id===tid);
  if(!curTile)return;
  renderEditPreviews();
  document.getElementById('edName').value=curTile.display_name||'';
  document.getElementById('edDesc').value=curTile.description||'';
  document.getElementById('sgdbQuery').value=curTile.display_name||'';
  document.getElementById('sgdbGames').innerHTML='';
  document.getElementById('sgdbAssets').innerHTML='';
  curSgdbGame=0;
  document.getElementById('editModal').style.display='flex';
}
async function refreshCurTile(){
  const tid=curTile?curTile.title_id:'';
  await loadTiles();
  if(tid){curTile=tiles.find(t=>t.title_id===tid)||null;renderEditPreviews();}
}
function closeEdit(){document.getElementById('editModal').style.display='none';}
async function saveEdit(){
  if(!curTile)return;
  try{
    await api('/api/tiles/update',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({
      title_id:curTile.title_id,
      display_name:document.getElementById('edName').value.trim(),
      description:document.getElementById('edDesc').value.trim()
    })});
    toast('Tile updated!');
    await loadTiles();
  }catch(e){toast(e.message,true);}
}
async function autoFillEdit(){
  if(!curTile)return;
  const btn=document.getElementById('btnAutoFill');
  btn.disabled=true;toast('Auto-filling art & description...');
  try{
    const d=await api('/api/tiles/autofill',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({title_id:curTile.title_id})});
    toast('Auto-filled: '+(d.summary||'done'));
    await refreshCurTile();
    if(curTile)document.getElementById('edDesc').value=curTile.description||'';
  }catch(e){toast(e.message,true);}
  finally{btn.disabled=false;}
}
async function clearArt(kind){
  if(!curTile)return;
  try{
    await api('/api/tiles/clear-art',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({title_id:curTile.title_id,kind})});
    toast('Cleared '+kind);
    await refreshCurTile();
    if(kind==='all'||kind==='description')document.getElementById('edDesc').value='';
  }catch(e){toast(e.message,true);}
}
async function uploadFile(kind,input){
  if(!curTile||!input.files||!input.files[0])return;
  const f=input.files[0];
  toast('Uploading & converting '+kind+'...');
  try{
    const d=await api('/api/tiles/upload?tid='+encodeURIComponent(curTile.title_id)+'&kind='+kind+'&name='+encodeURIComponent(f.name),{method:'POST',body:f});
    toast('Updated '+kind+'!');
    await refreshCurTile();
  }catch(e){toast(e.message,true);}
  input.value='';
}
async function searchSgdb(){
  const q=document.getElementById('sgdbQuery').value.trim();
  if(!q)return;
  const gb=document.getElementById('sgdbGames');
  gb.innerHTML='<span class="hint">Searching...</span>';
  try{
    const d=await api('/api/sgdb/search?q='+encodeURIComponent(q));
    const games=d.games||[];
    if(!games.length){gb.innerHTML='<span class="hint">No games found.</span>';return;}
    gb.innerHTML=games.slice(0,8).map(g=>`<button class="btn" onclick="loadSgdbAssets(${g.id})">${esc(g.name)}</button>`).join('');
    loadSgdbAssets(games[0].id);
  }catch(e){gb.innerHTML='<span class="hint">'+esc(e.message)+'</span>';}
}
async function loadSgdbAssets(gid){
  curSgdbGame=gid;
  const kind=document.getElementById('sgdbKind').value;
  const box=document.getElementById('sgdbAssets');
  box.innerHTML='<span class="hint">Loading '+kind+'s...</span>';
  try{
    const d=await api('/api/sgdb/assets?game_id='+gid+'&kind='+kind);
    const items=d.assets||[];
    if(!items.length){box.innerHTML='<span class="hint">No '+kind+'s found.</span>';return;}
    box.innerHTML=items.slice(0,18).map(a=>`<div class="art-item" onclick="applySgdb('${kind}','${esc(a.url)}')">
      <img src="${esc(a.thumb||a.url)}" loading="lazy">
      <span>${esc(a.width+'x'+a.height+' · '+a.style)}</span>
    </div>`).join('');
  }catch(e){box.innerHTML='<span class="hint">'+esc(e.message)+'</span>';}
}
async function applySgdb(kind,url){
  if(!curTile)return;
  toast('Downloading & applying '+kind+'...');
  try{
    await api('/api/tiles/apply-sgdb',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({title_id:curTile.title_id,kind,url})});
    toast('Applied '+kind+'!');
    await refreshCurTile();
  }catch(e){toast(e.message,true);}
}
async function deleteTile(tid,name){
  if(!confirm('Delete tile '+name+' ('+tid+')?'))return;
  try{
    await api('/api/tiles/delete',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({title_id:tid})});
    toast('Deleted '+name);
    await loadTiles();
  }catch(e){toast(e.message,true);}
}
loadStatus();loadTiles();
</script>
</body>
</html>
)HTML";

} // namespace fwd::web_ui
