import { createServer } from 'node:http';
import { pathToFileURL } from 'node:url';
import { once } from 'node:events';
import { randomBytes } from 'node:crypto';
import { readFileSync, writeFileSync, existsSync, readdirSync } from 'node:fs';

const opencodeSession = 'ses_' + randomBytes(16).toString('hex');

export const PROVIDER_IDS = ['groq','surplus','any','gemini','gigachat','cloudru','deepseek','openrouter','zai','opencode','llm7','kilo'];

const baseOrder = ['groq','surplus','any','gemini','gigachat','cloudru','deepseek','openrouter','zai','opencode','llm7','kilo'];

const appliedSet = {};

const cloudruTokCache = { token: '', exp: 0, started: false, lastErr: '' };
async function refreshCloudruToken(env){
  const key = env.CLOUDRU_KEY || '';
  if (!key) { cloudruTokCache.lastErr = 'no key'; return; }
  const parts = key.split('.');
  if (parts.length !== 2) { cloudruTokCache.lastErr = 'key not dot-split'; return; }
  const basic = Buffer.from(parts[0] + ':' + parts[1]).toString('base64');
  const rq = 'xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx'.replace(/[xy]/g, c => c === 'x' ? (Math.random() * 16 | 0).toString(16) : (Math.random() * 4 | 0x8).toString(16));
  for (const grant of ['client_credentials', 'urn:ietf:params:oauth:grant-type:sa-key']) {
    try {
      const r = await fetch('https://ngw.devices.sberbank.ru/api/v2/oauth', { method: 'POST', headers: { Authorization: 'Basic ' + basic, RqUID: rq, 'Content-Type': 'application/x-www-form-urlencoded' }, body: new URLSearchParams({ grant_type: grant }).toString(), signal: AbortSignal.timeout(20000) });
      const t = await r.text();
      let j = null; try { j = JSON.parse(t); } catch {}
      if (j && j.access_token) { cloudruTokCache.token = env.CLOUDRU_KEY = j.access_token; cloudruTokCache.exp = Date.now() + 25 * 60 * 1000; cloudruTokCache.usingToken = true; console.error('[cloudru-oauth] exchanged OK len=' + j.access_token.length + ' grant=' + grant); return; }
      cloudruTokCache.lastErr = 'http ' + r.status + ' ' + t.slice(0, 80);
    } catch (e) { cloudruTokCache.lastErr = e.message; }
  }
  console.error('[cloudru-oauth] exchange FAILED (' + cloudruTokCache.lastErr + ') — keeping raw key as Bearer (cloud.ru service-key style) + chain falls through on 401');
}


const orderFile = () => process.env.CHAIN_ORDER_FILE || 'chain-order.json';
function writeOrderFile(list){ try{ const p=orderFile(); writeFileSync(p, JSON.stringify({order:list.slice(), set:appliedSet},null,2),'utf8'); console.error('[dbg-write] WROTE '+p+' order len='+list.length); return true; }catch(e){ console.error('[dbg-write] FAIL '+e.message); return false; } }
function currentOrder(){ let out = baseOrder.slice(); try{ const j=JSON.parse(readFileSync(orderFile(),'utf8')); if(Array.isArray(j.order)&&j.order.length){
      const known = new Set(j.order.filter(id=>PROVIDER_IDS.includes(id)));
      const missing = baseOrder.filter(id=>!known.has(id));
      out = missing.length ? [...j.order.slice(), ...missing] : j.order.slice();
    } }catch{} return out; }
function ensureOrderFileHasCloudru(){ try{ const p=orderFile(); const raw=readFileSync(p,'utf8'); if(!raw || !raw.trim()){ writeOrderFile(baseOrder); return; } const j=JSON.parse(raw); if(Array.isArray(j.order)&&!j.order.includes('cloudru')){ const known=new Set(j.order.filter(id=>PROVIDER_IDS.includes(id))); const out=[...j.order.slice(), ...baseOrder.filter(id=>!known.has(id))]; writeOrderFile(out); } }catch(e){ try{ writeOrderFile(baseOrder); }catch{} } }


function loadOrderFile(env){ try { const raw = readFileSync(orderFile(),'utf8'); if (!raw || !raw.trim()){ ensureOrderFileHasCloudru(); return false; } const j = JSON.parse(raw); if (Array.isArray(j.order) && j.order.length) currentOrder(); if (j.set && typeof j.set === 'object') for (const [id,v] of Object.entries(j.set)) { if (v !== '') applySlotValue(env, String(id), v); } return true; } catch { return false; } }
function saveOrderFile(){ try { writeFileSync(orderFile(), JSON.stringify({order:currentOrder().slice(), set:appliedSet},null,2),'utf8'); return true; } catch { return false; } }
console.error('[cloudru-oauth] startup key present: ' + (!!process.env.CLOUDRU_KEY) + ' dot-split: ' + ((process.env.CLOUDRU_KEY || '').split('.').length === 2));
loadOrderFile(process.env);
ensureOrderFileHasCloudru();

const profilesFile = () => process.env.CHAIN_PROFILES_FILE || 'chain-profiles.json';
let profiles = {};
let activeProfile = null;
const profileNameRe = /^[A-Za-z0-9_-]{1,48}$/;
function loadProfilesFile(env){
  try {
    const j = JSON.parse(readFileSync(profilesFile(),'utf8'));
    if (j && typeof j === 'object') {
      if (j.profiles && typeof j.profiles === 'object') profiles = j.profiles;
      if (typeof j.active === 'string' && profiles[j.active]) { activeProfile = j.active; applyProfile(env, profiles[j.active], false); }
      else activeProfile = null;
      return true;
    }
  } catch {}
  return false;
}
function saveProfilesFile(){ try { writeFileSync(profilesFile(), JSON.stringify({profiles, active:activeProfile||null},null,2),'utf8'); return true; } catch { return false; } }
function applyProfile(env, p, persist){
  let changed = false;
  if (p && typeof p === 'object') {
    if (Array.isArray(p.order) && p.order.length) {
      const out = [];
      const seen = new Set();
      for (const raw of p.order){ const id = String(raw).trim(); if (id && PROVIDER_IDS.includes(id) && !seen.has(id)){ seen.add(id); out.push(id); } }
      for (const id of baseOrder){ if (!seen.has(id)){ seen.add(id); out.push(id); } }
      if (out.length) writeOrderFile(out), changed = true;
    }
    if (p.set && typeof p.set === 'object') for (const [id,v] of Object.entries(p.set)) { applySlotValue(env, String(id), v); changed = true; }
  }
  if (persist && changed) { saveOrderFile(); saveProfilesFile(); }
  return changed;
}
function sanitizeProfileName(n){ return profileNameRe.test(n) ? n : null; }

export const keyEnv = id => ({
  groq:'GROQ_KEY_1 / GROQ_KEY_2', surplus:'SURPLUS_KEY', any:'ANYMODEL_KEY', gemini:'GEMINI_KEY',
  gigachat:'GIGACHAT_KEY', cloudru:'CLOUDRU_KEY', deepseek:'DEEPSEEK_KEY', openrouter:'OPENROUTER_KEY',
  opencode:'OPENCODE_KEY', zai:'ZAI_KEY', llm7:'ENABLE_LLM7=1', kilo:'ENABLE_KILO=1'
})[id] || '';
const keyOneEnv = id => ({ groq:'GROQ_KEY_1', surplus:'SURPLUS_KEY', any:'ANYMODEL_KEY', gemini:'GEMINI_KEY',
  gigachat:'GIGACHAT_KEY', cloudru:'CLOUDRU_KEY', deepseek:'DEEPSEEK_KEY', openrouter:'OPENROUTER_KEY',
  opencode:'OPENCODE_KEY', zai:'ZAI_KEY', llm7:'LLM7_KEY', kilo:'KILO_KEY' })[id] || '';
const urlEnv = id => ({ groq:'GROQ_URL', surplus:'SURPLUS_URL', any:'ANYMODEL_URL', gemini:'GEMINI_URL',
  gigachat:'GIGACHAT_URL', cloudru:'CLOUDRU_URL', deepseek:'DEEPSEEK_URL', openrouter:'OPENROUTER_URL',
  opencode:'OPENCODE_URL', zai:'ZAI_URL', llm7:'LLM7_URL', kilo:'KILO_URL' })[id] || '';
const modelEnv = id => ({ groq:'GROQ_MODEL', surplus:'SURPLUS_MODEL', any:'ANYMODEL_MODEL', gemini:'GEMINI_MODEL',
  gigachat:'GIGACHAT_MODEL', cloudru:'CLOUDRU_MODEL', deepseek:'DEEPSEEK_MODEL', openrouter:'OPENROUTER_MODEL',
  opencode:'OPENCODE_MODEL', zai:'ZAI_MODEL', llm7:'LLM7_MODEL', kilo:'KILO_MODEL' })[id] || '';
const enableEnv = id => ({ llm7:'ENABLE_LLM7', kilo:'ENABLE_KILO' })[id] || '';
const providerHint = id => ({ groq:'key; free-tier 10 rpm (gpt-oss-120b)', surplus:'key', any:'key; free models + router', gemini:'key; generous free-tier', gigachat:'key; works from RF (Sber Studio, freemium)', cloudru:'key; free GigaChat 700B tier, works from RF (cloud.ru)', deepseek:'key; prepaid, no free tier - low priority', openrouter:'key; :free variants, no credits needed', zai:'key / often no card; works from RF, GLM-Flash', opencode:'key (anon header bypass is dead - 400)', llm7:'no key (keyless free-tier)', kilo:'no key / flag, free-tier' })[id] || '';

function applySlotValue(env, id, value){
  if (!id || !PROVIDER_IDS.includes(id)) return false;
  const t = String(value).trim();
  const clear = t === '-' || t.startsWith('!');
  if ((id==='llm7'||id==='kilo') && !clear && (t==='1'||t==='0'||t==='on'||t==='off')){
    const on = t==='1'||t==='on';
    const ef = enableEnv(id);
    if (ef) { if (on) env[ef]='1'; else delete env[ef]; }
    appliedSet[id] = on ? '1' : '0';
    return true;
  }
  const parts = t.split('|').map(s => s.trim());
  const key = clear ? '' : (parts[0] || '');
  const u = clear ? '' : (parts[1] || '');
  const md = clear ? '' : (parts[2] || '');
  const ke = keyOneEnv(id), ue = urlEnv(id), me = modelEnv(id), ef = enableEnv(id);
  if (ke) { if (key) env[ke] = key; else delete env[ke]; }
  if (ue) { if (u) env[ue] = u; else delete env[ue]; }
  if (me && (md || clear)) { if (md) env[me] = md; else delete env[me]; }
  if (ef && key) env[ef] = '1';
  appliedSet[id] = clear ? '' : t;
  return true;
}

function json(res, code, data) {
  res.writeHead(code, {'content-type':'application/json; charset=utf-8','cache-control':'no-store'});
  res.end(JSON.stringify(data));
}
const fail = (res, code, message) => json(res, code, {error:{message}});

function mk(n,u,model,key,hdr){ return {name:n,url:u,key:key||undefined,model,hdr:hdr||undefined}; }
const k1 = v => v ? [v] : [];

function slotsOf(env){
  const u = (id, def) => env[urlEnv(id)] || def;
  return {
    groq:     { n:'Groq',      u:u('groq','https://api.groq.com/openai/v1/chat/completions'),
      keys:[...new Set([env.GROQ_KEY_1,env.GROQ_KEY_2].filter(Boolean))] },
    surplus:  { n:'Surplus',   u:u('surplus','https://api.surplusintelligence.ai/v1/chat/completions'),
      keys:k1(env.SURPLUS_KEY) },
    any:      { n:'AnyModel',  u:u('any','https://anymodel.org/v1/chat/completions'),
      keys:k1(env.ANYMODEL_KEY) },
    gemini:   { n:'Gemini',    u:u('gemini','https://generativelanguage.googleapis.com/v1beta/openai/chat/completions'),
      keys:k1(env.GEMINI_KEY) },
    gigachat: { n:'GigaChat',  u:u('gigachat','https://gigachat.devices.sberbank.ru/api/v1/chat/completions'),
      keys:k1(env.GIGACHAT_KEY) },
    cloudru:  { n:'Cloud.ru',  u:u('cloudru','https://foundation-models.api.cloud.ru/v1'),
      keys:k1(env.CLOUDRU_KEY) },
    deepseek: { n:'DeepSeek',  u:u('deepseek','https://api.deepseek.com/chat/completions'),
      keys:k1(env.DEEPSEEK_KEY) },
    openrouter:{n:'OpenRouter',u:u('openrouter','https://openrouter.ai/api/v1/chat/completions'),
      keys:k1(env.OPENROUTER_KEY) },
    zai:      { n:'Z AI',      u:u('zai','https://open.bigmodel.cn/api/paas/v4/chat/completions'),
      keys:k1(env.ZAI_KEY) },
    llm7:     { n:'LLM7',      u:u('llm7','https://api.llm7.io/v1/chat/completions'),
      ann:env.ENABLE_LLM7==='1', keys:k1(env.LLM7_KEY) },
    kilo:     { n:'Kilo',      u:u('kilo','https://ai-gateway.kilo.ai/api/v1/chat/completions'),
      ann:env.ENABLE_KILO==='1', keys:k1(env.KILO_KEY) },
    opencode: { n:'OpenCode',  u:u('opencode','https://opencode.ai/zen/v1/chat/completions'),
      keys:k1(env.OPENCODE_KEY),
      hdr:{
        'User-Agent':'opencode/latest/2.0.29/cli',
        'HTTP-Referer':'https://opencode.ai',
        'X-Title':'opencode',
        'X-Session-ID': env.OPENCODE_SESSION_ID || opencodeSession
      } }
  };
}

function modelOf(env,id){
  if (id==='groq')    return env.GROQ_MODEL || env.GROQ_DEEP || 'openai/gpt-oss-120b';
  if (id==='surplus') return env.SURPLUS_MODEL || env.SURPLUS_DEEP || 'openai-gpt-oss-120b';
  if (id==='any')     return env.ANYMODEL_MODEL || 'ds/deepseek-v4-flash';
  if (id==='gemini')  return env.GEMINI_MODEL || 'gemini-3.1-flash-lite';
  if (id==='gigachat')return env.GIGACHAT_MODEL || 'GigaChat:latest';
  if (id==='cloudru') return env.CLOUDRU_MODEL || 'GigaChat:latest';
  if (id==='deepseek')return env.DEEPSEEK_MODEL || 'deepseek-chat';
  if (id==='openrouter')return env.OPENROUTER_MODEL || 'openrouter/free';
  if (id==='zai')     return env.ZAI_MODEL || 'glm-4.7-flash';
  if (id==='llm7')    return env.LLM7_MODEL || 'default';
  if (id==='kilo')    return env.KILO_MODEL || 'kilo-auto/free';
  if (id==='opencode')return env.OPENCODE_MODEL || 'gpt-4o';
  return 'default';
}

function chainOf(env){
  const ones = slotsOf(env);
  return currentOrder().flatMap(id => {
    const s = ones[id];
    if (!s) return [];
    if (s.keys.length) return s.keys.map(k => mk(s.n,s.u,modelOf(env,id),k,s.hdr));
    if (s.ann) return [mk(s.n,s.u,modelOf(env,id),undefined,s.hdr)];
    return [];
  });
}

function planFor(env,model){
  if (['agent-fast','agent-normal','agent-deep'].includes(model)) return chainOf(env);
  return undefined;
}

function applyOrder(list){
  const seen = new Set();
  const out = [];
  for (const id of list){
    const s = String(id).trim();
    if (!s || !PROVIDER_IDS.includes(s) || seen.has(s)) continue;
    seen.add(s); out.push(s);
  }
  for (const id of baseOrder){ if (!seen.has(id)){ seen.add(id); out.push(id); } }
  return out;
}

function routes(env) {
  return new Map([
    ['agent-fast',   chainOf(env)],
    ['agent-normal', chainOf(env)],
    ['agent-deep',   chainOf(env)]
  ]);
}

async function* content(response) {
  if (!response.headers.get('content-type')?.includes('text/event-stream')) {
    const data = await response.json();
    const text = data.choices?.[0]?.message?.content;
    if (typeof text === 'string') yield text;
    return;
  }
  let pending = '';
  for await (const part of response.body.pipeThrough(new TextDecoderStream())) {
    pending += part;
    if (pending.length > 1024 * 1024) throw Error('oversize event');
    const lines = pending.split('\n');
    pending = lines.pop();
    for (const line of lines) {
      if (!line.startsWith('data:')) continue;
      const value = line.slice(5).trim();
      if (value === '[DONE]') return;
      const event = JSON.parse(value);
      if (event.error) throw Error('upstream stream error');
      const delta = event.choices?.[0]?.delta?.content;
      if (typeof delta === 'string' && delta) yield delta;
    }
  }
  throw Error('incomplete stream');
}

function snapshotOf(env){
  const ones = slotsOf(env);
  return {
    providers: PROVIDER_IDS.map(id => {
      const s = ones[id] || { n:id, u:'', keys:[], ann:false };
      return {
        id, name:s.n, env:keyEnv(id), url:s.u,
        model: modelOf(env,id),
        hasKey:s.keys.length>0, anonymous:s.ann,
        active: s.keys.length>0 || s.ann,
        hint: providerHint(id)
      };
    }),
    chain: chainOf(env).map(t => ({ name:t.name, model:t.model, hasKey:!!t.key })),
    order: currentOrder().slice(),
    flags: { llm7: (env.ENABLE_LLM7==='1'), kilo: (env.ENABLE_KILO==='1') },
    profiles: Object.keys(profiles),
    activeProfile: activeProfile || null,
    persistedOrderFile: orderFile()
  };
}

function htmlEscape(s){ return String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c]); }

let RESOLVED_UI = null;
function walkUiNear(root, depth){ if (!root || typeof readdirSync !== 'function') return null;
  try { const ents = readdirSync(root, {withFileTypes:true}); for (const e of ents){ const p = root + '/' + e.name; if (e.name === 'config.html' && !e.isDirectory()) return p; } for (const e of ents){ if (e.isDirectory() && depth > 0){ const p = root + '/' + e.name; const hit = walkUiNear(p, depth-1); if (hit) return hit; } } } catch {}
  return null;
}
function resolveUiPath(){
  if (RESOLVED_UI) return RESOLVED_UI;
  const tried = [];
  const d = (typeof import.meta.dirname === 'string') ? import.meta.dirname : '';
  const c = process.cwd();
  const scriptDir = (typeof import.meta.url === 'string') ? (new URL('.', import.meta.url).pathname.replace(/\/$/, '')) : '';
  const cands = [d + '/config.html', c + '/config.html', d + '/provider/config.html', c + '/provider/config.html', scriptDir + '/config.html', scriptDir + '/provider/config.html'];
  for (const p of cands){ if (p && existsSync(p)) { console.error('[ui] config.html found at', p); return p; } tried.push(p + ':no'); }
  const walks = [d, c, d + '/provider', c + '/provider'].filter(Boolean);
  for (const root of walks){ const hit = walkUiNear(root, 2); if (hit) { RESOLVED_UI = hit; console.error('[ui] config.html found at', hit + ' (walk)'); return hit; } }
  console.error('[ui] config.html NOT FOUND; tried', tried.join(' '), '| walked near:', [d,c].join(','));
  return null;
}
function readUiHtml(){
  const p = resolveUiPath();
  if (!p) return null;
  try { return readFileSync(p, 'utf8'); } catch(e){ RESOLVED_UI = null; const p2 = resolveUiPath(); if (p2) { try { return readFileSync(p2,'utf8'); } catch(e2){ console.error('[ui] read fail2', p2, e2.message); return null; } } console.error('[ui] read fail', p, e.message); return null; }
}
function fallbackHtml(){ return `<!doctype html><html lang="en"><head><meta charset="utf-8"><title>Agent7XP - provider setup</title>
<style>body{background:#f4f1e8;color:#17212b;font-family:Segoe UI,Arial,sans-serif;font-size:15px;line-height:1.5;margin:0;padding:16px}
.cols{display:grid;grid-template-columns:1fr 1fr 1fr;gap:16px}@media(max-width:1100px){.cols{grid-template-columns:1fr 1fr}}@media(max-width:720px){.cols{grid-template-columns:1fr}}
.card{background:#fff;border:1px solid #e0d9cc;border-radius:12px;padding:14px}.muted{color:#5f6d7b;font-size:12.5px}
.row{display:flex;gap:6px;flex-wrap:wrap;margin:8px 0}button{background:#eef3ee;border:1px solid #d6cfc0;border-radius:8px;padding:7px 10px;cursor:pointer}
button.primary{background:#1f6b4a;color:#fff}input{background:#fff;border:1px solid #d6cfc0;border-radius:8px;padding:7px 9px;min-width:160px}
.li{display:flex;gap:8px;align-items:center;padding:5px 0;border-bottom:1px solid #efe9dc}.idx{color:#8a939e;min-width:16px}
.on{background:#e6f3ea;color:#1f6b4a;border-radius:8px;padding:2px 8px;font-size:12px}.off{background:#f9e8e5;color:#a3332a;border-radius:8px;padding:2px 8px;font-size:12px}
</style></head><body><div class="eyebrow" style="font-size:11px;font-weight:700;letter-spacing:.16em;text-transform:uppercase;color:#c03716">Agent7XP</div>
<h1>Provider setup</h1><p class="muted">One queue for every mode. Keys on the left, queue in the middle, what really runs on the right. No key/flag = route is skipped and does not burn a try.</p>
<div class="cols"><div class="card"><h2>1. This agent</h2>
<div class="row"><button data-preset="fast">Fast</button><button data-preset="rufree">RU-free</button><button data-preset="paid">Paid</button><button data-preset="all">All</button></div>
<div class="row"><input id="pname" placeholder="agent name (lat, -, _)"><button id="psave">Save agent</button><button id="puse">Load</button></div>
<div class="muted" id="pbox"></div></div>
<div class="card"><h2>2. Queue</h2><div class="row"><input id="order" placeholder="groq,groq,surplus,any,gemini,gigachat,cloudru,llm7,kilo"><button id="apply" class="primary">Apply</button></div>
<div class="muted">Saved agent = its keys + its own order. Preset buttons fill the queue for that agent.</div></div>
<div class="card"><h2>3. Live view</h2><div id="chain"></div>
<div class="row"><label><input type="checkbox" id="flg-llm7"> LLM7 free tier</label><label style="margin-left:10px"><input type="checkbox" id="flg-kilo"> Kilo free tier</label></div>
<div id="ok" class="muted"></div></div></div>
<script>
const q='';let order=[];try{const m=__store.load();order=(m&&m.order)||JSON.parse('__ORDER__')}catch(order=[]);const __store={load(){try{return JSON.parse(localStorage.getItem('a7xp_fb')||'{}')}catch{return{}}},save(d){try{localStorage.setItem('a7xp_fb',JSON.stringify(d))}catch{}}};const presets={fast:['groq','gemini','cloudru'],rufree:['cloudru','gigachat','llm7','kilo'],paid:['gemini','any','openrouter','surplus'],all:['groq','surplus','any','gemini','gigachat','cloudru','deepseek','openrouter','zai','opencode','llm7','kilo']};
const postJson=async b=>{try{return (await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify(b)})).ok}catch{return false}};
const refresh=async()=>{try{const j=await(await fetch('/config.json'+q)).json();if(Array.isArray(j.chain)){const c=document.getElementById('chain');if(c)c.innerHTML=j.chain.map(t=>'<div class="li"><span class="idx">'+(j.chain.indexOf(t)+1)+'.</span><span style="font-weight:600">'+esc(t.name)+'</span> <small class="muted">'+(t.model||'')+'</small><span class="'+ (t.hasKey?'on':'off')+'">'+ (t.hasKey?'has key':'no key')+'</span></div>').join('');} if(j.flags){document.getElementById('flg-llm7').checked=j.flags.llm7==='1'||j.flags.llm7===true;document.getElementById('flg-kilo').checked=j.flags.kilo==='1'||j.flags.kilo===true;} if(Array.isArray(j.order))order=j.order;const io=document.getElementById('order');if(io&&document.activeElement!==io)io.value=order.join(', ');}catch{} };
const esc=s=>String(s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
document.addEventListener('click',async e=>{const t=e.target;const pr=t.dataset.preset;if(pr){await postJson({order:(presets[pr]||[]).join(',')});await refresh();} if(t.id==='apply'){const v=document.getElementById('order').value;if(v&&v.trim()){await postJson({order:v});await refresh();document.getElementById('ok').textContent='Applied: '+v;}} if(t.id==='psave'){const n=document.getElementById('pname').value.trim();if(!n){document.getElementById('ok').textContent='Give the agent a name.';return;}const ok=await postJson({profile:n});document.getElementById('ok').textContent=ok?'Saved agent: '+n:'Error saving';if(ok)await refresh();} if(t.id==='puse'){const n=document.getElementById('pname').value.trim();const ok=await postJson({use:n});document.getElementById('ok').textContent=ok?'Loaded agent: '+n:'Error loading';await refresh();}});
const qf=document.getElementById('flg-llm7');if(qf)qf.onchange=async()=>{await postJson({set:{llm7:qf.checked?'1':'0'}});await refresh();};
const qk=document.getElementById('flg-kilo');if(qk)qk.onchange=async()=>{await postJson({set:{kilo:qk.checked?'1':'0'}});await refresh();};
const __keep=()=>{try{__store.save({order:order,flags:{llm7:document.getElementById('flg-llm7')&&document.getElementById('flg-llm7').checked,kilo:document.getElementById('flg-kilo')&&document.getElementById('flg-kilo').checked}})}catch{}};refresh();setInterval(refresh,10000);setInterval(__keep,5000);;
</script></body></html>`; }

function tokenOk(req, clients){
  if (clients.size === 0) return true;
  const h = req.headers.authorization;
  if (h && clients.has(h)) return true;
  try { const q = new URL(req.url,'http://x').searchParams.get('token');
    if (q && clients.has('Bearer '+q)) return true; } catch {}
  return false;
}

export function createGateway(env, request = fetch) {
  if (!cloudruTokCache.started) { cloudruTokCache.started = true; refreshCloudruToken(env).catch(() => {}); setInterval(() => refreshCloudruToken(env).catch(() => {}), 15 * 60 * 1000); console.error('[cloudru-oauth] scheduler armed (15 min refresh)'); }
  const clients = new Map((env.AGENT_TOKENS || '').split(',').map(s=>s.trim())
    .filter(Boolean).map(token=>[`Bearer ${token}`, {start:0, count:0}]));
  if (!clients.size && [...clients.keys()].some(s=>s.length < 32))
    throw Error('Set AGENT_TOKENS: at least 32 characters per client token');
  if (!planFor(env,'agent-fast').length) throw Error('Configure at least one provider');
  const rpm = Number(env.RPM || 12);
  if (!Number.isSafeInteger(rpm) || rpm < 1) throw Error('Invalid RPM');
  let active = 0;
  return createServer({requestTimeout:15000}, async (req,res) => {
    try {
      const url = new URL(req.url,'http://x');
      if (req.method === 'GET' && req.url === '/health') return json(res,200,{ok:true});
      if (url.pathname === '/config.json') {
        if (!tokenOk(req,clients)) return fail(res,401,'Wrong Agent7XP token.');
        return json(res,200,snapshotOf(env));
      }
      if (url.pathname === '/config') {
        if (!tokenOk(req,clients)) return fail(res,401,'Wrong Agent7XP token.');
        if (req.method === 'GET') { try{ let html = readUiHtml() || fallbackHtml(); const sn = snapshotOf(env); html = html.replace('__Q__', '').replace('__PROV__', JSON.stringify(sn.providers)).replace('__CHAIN__', JSON.stringify(sn.chain)).replace('__FLAGS__', JSON.stringify(sn.flags)).replace('__PROF__', JSON.stringify({names: sn.profiles, active: sn.activeProfile})).replace('__ORDER__', JSON.stringify(sn.order)); res.writeHead(200,{'content-type':'text/html; charset=utf-8','cache-control':'no-store'}); return res.end(html); }catch(e){ console.error('[ui]', e.message); res.writeHead(500,{'content-type':'text/plain'}); return res.end('ui load error'); } }
        if (req.method === 'POST') {
          let body = '';
          for await (const c of req){ body += c.toString(); if (body.length>8192) break; }
          let j = null;
          try { j = JSON.parse(body); } catch { j = {}; }
          if (j && typeof j === 'object'){
            if ('profile' in j){
              const name = sanitizeProfileName(String(j.profile));
              if (!name) return fail(res,400,'Check mode and messages.');
              profiles[name] = {order:currentOrder().slice(), set:Object.assign({},appliedSet)};
              activeProfile = name; saveOrderFile(); saveProfilesFile();
              res.writeHead(200,{'content-type':'application/json; charset=utf-8','cache-control':'no-store'});
              return res.end(JSON.stringify({ok:true,saved:name,order:currentOrder().slice()}));
            }
            if ('use' in j){
              const name = sanitizeProfileName(String(j.use));
              if (!name) return fail(res,404,'Profile not found: '+String(j.use));
              let entry = null;
              try { const pf = JSON.parse(readFileSync(profilesFile(),'utf8')); if (pf && pf.profiles && pf.profiles[name]) entry = pf.profiles[name]; } catch {}
              if (!entry && profiles[name]) entry = profiles[name];
              if (!entry) return fail(res,404,'Profile not found: '+name);
              const out2 = [], seen2 = new Set();
              if (Array.isArray(entry.order)) for (const raw of entry.order){ const id=String(raw).trim(); if(id && PROVIDER_IDS.includes(id) && !seen2.has(id)){ seen2.add(id); out2.push(id); } }
              for (const id of baseOrder){ if (!seen2.has(id)){ seen2.add(id); out2.push(id); } }
              if (out2.length) { writeOrderFile(out2); }
              // re-read in-memory order from disk so currentOrder()/snapshot use the same truth
              try { const mf = JSON.parse(readFileSync(orderFile(),'utf8')); if (Array.isArray(mf.order)&&mf.order.length){ baseOrder.length=0; baseOrder.push(...mf.order); } } catch {}
              if (entry.set && typeof entry.set === 'object') for (const [id,v] of Object.entries(entry.set)) applySlotValue(env, String(id), v);
              activeProfile = name;
              saveProfilesFile();
              if (activeProfile && profiles[activeProfile]) { profiles[activeProfile] = {order: out2.slice(), set: Object.assign({}, appliedSet)}; }
              res.writeHead(200,{'content-type':'application/json; charset=utf-8','cache-control':'no-store'});
              return res.end(JSON.stringify({ok:true,use:name,order:currentOrder().slice()}));
            }
          }
          let ord = null, set = null;
          if (j && typeof j === 'object'){ ord = j.order; set = j.set; } else { const u = new URLSearchParams(body); ord = u.get('order'); }
          const nov = []; const nseen = new Set(); if (ord != null) for (const raw of String(ord).split(/[,\s]+/)) { const id=String(raw).trim(); if(id && PROVIDER_IDS.includes(id) && !nseen.has(id)){ nseen.add(id); nov.push(id); } } for (const id of baseOrder){ if(!nseen.has(id)){ nseen.add(id); nov.push(id); } } if (nov.length) { writeOrderFile(nov); if (activeProfile && profiles[activeProfile]) { profiles[activeProfile] = {order: nov.slice(), set: Object.assign({}, appliedSet)}; saveProfilesFile(); } }
          if (set && typeof set === 'object') for (const [id,v] of Object.entries(set)) applySlotValue(env, String(id), v);
          if (activeProfile && profiles[activeProfile]){ profiles[activeProfile] = {order:currentOrder().slice(), set:Object.assign({},appliedSet)}; saveProfilesFile(); }
          saveOrderFile();
          res.writeHead(200,{'content-type':'application/json; charset=utf-8','cache-control':'no-store'});
          return res.end(JSON.stringify({ok:true,order:currentOrder().slice(),chain:snapshotOf(env).chain,persisted:saveOrderFile(),activeProfile:activeProfile,note:'order is single for all tiers; set.{id}=key|url[|model] or \'-/!\' to clear; profile: name saves, use: name loads.'}));
        }
        return fail(res,405,'Method not supported.');
      }
      let client = clients.get(req.headers.authorization);
      const openMode = clients.size === 0;
      if (!client && openMode) client = { start: Date.now(), count: 0 };
      if (!client) return fail(res,401,'Wrong Agent7XP token.');
      if (req.method === 'GET' && req.url === '/v1/models')
        return json(res,200,{object:'list',data:['agent-fast','agent-normal','agent-deep'].map(id=>({id,object:'model'}))});
      if (req.method !== 'POST' || req.url !== '/v1/chat/completions')
        return fail(res,404,'Unknown address.');
      if (Date.now()-client.start >= 60000) Object.assign(client,{start:Date.now(),count:0});
      if (++client.count > rpm || active >= 12) return fail(res,429,'Rate limit - retry in a minute.');
      active++;
      const abort = new AbortController();
      res.on('close',()=>abort.abort());
      try {
        const chunks = [];
        let size = 0;
        for await (const chunk of req) {
          size += chunk.length;
          if (size > 256*1024) return fail(res,413,'Context too large - start a new chat.');
          chunks.push(chunk);
        }
        const body = JSON.parse(Buffer.concat(chunks).toString());
        const plan = planFor(env, body.model);
        if (!plan || !Array.isArray(body.messages) || !body.messages.length ||
            body.messages.length > 128 || !body.messages.every(m=>m &&
              ['system','user','assistant'].includes(m.role) && typeof m.content === 'string'))
          return fail(res,400,'Check mode and messages.');
        const stream = body.stream === true;
        const messages = body.messages.map(({role,content})=>({role,content}));
        const max_tokens = Number.isInteger(body.max_tokens) && body.max_tokens > 0
          ? Math.min(body.max_tokens,2048) : 2048;
        const deadline = Date.now()+145000;
        for (const [index,target] of plan.entries()) {
          if (abort.signal.aborted) return;
          const headers = {'content-type':'application/json'};
          if (target.key) headers.authorization = `Bearer ${target.key}`;
          if (target.hdr) Object.assign(headers, target.hdr);
          const remaining = deadline-Date.now();
          if (remaining <= 0) break;
          const timeout = Math.min(35000,Math.floor(remaining/(plan.length-index)));
          const signal = AbortSignal.any([abort.signal,AbortSignal.timeout(timeout)]);
          try {
            const upstream = await request(target.url, {
              method:'POST', headers, redirect:'error', signal,
              body:JSON.stringify({model:target.model,messages,stream,max_tokens,temperature:0.2})
            });
            if (!upstream.ok) {
              await upstream.body?.cancel();
              console.warn(target.name,upstream.status);
              continue;
            }
            let text = '';
            for await (const piece of content(upstream)) {
              text += piece;
              if (text.length > 256*1024) throw Error('oversize answer');
              if (!stream || !text.trim()) continue;
              if (!res.headersSent) res.writeHead(200, {
                'content-type':'text/event-stream','cache-control':'no-store',
                'x-accel-buffering':'no','x-agent-provider':target.name
              });
              const event = {model:body.model,choices:[{index:0,delta:{content:piece}}]};
              if (!res.write(`data: ${JSON.stringify(event)}\n\n`)) await once(res,'drain',{signal});
            }
            if (!text.trim()) continue;
            if (stream) return res.end('data: [DONE]\n\n');
            res.setHeader('x-agent-provider',target.name);
            return json(res,200,{model:body.model,choices:[{index:0,
              message:{role:'assistant',content:text},finish_reason:'stop'}]});
          } catch {
            if (res.headersSent) return res.destroy();
            console.warn(target.name,'connection or response failed');
          }
        }
        return fail(res,502,'No provider answered.');
      } catch {
        if (!res.headersSent) fail(res,400,'Check mode and messages.');
        else res.destroy();
      } finally { active--; }
    } catch (err) {
      try { console.error('GWERR', err && err.stack || err); } catch {}
      if (!res.headersSent) fail(res,500,'Internal error.');
      else res.destroy();
    }
  });
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const server = createGateway(process.env);
  server.listen(Number(process.env.PORT || 8080),process.env.HOST || '0.0.0.0',()=>{
    console.log('Agent7XP gateway listening',server.address().port);
  });
  process.on('SIGTERM',()=>server.close());
}