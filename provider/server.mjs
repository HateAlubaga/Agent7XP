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
const BUILTIN_AGENTS = {
  fast:   {order:['groq','gemini','cloudru','gigachat'], set:{}},
  ru_free:{order:['cloudru','gigachat','llm7','kilo'], set:{}},
  deep:   {order:['gemini','any','openrouter','surplus'], set:{}},
  paid:   {order:['gemini','any','openrouter','surplus','deepseek','zai'], set:{}},
  all:    {order:['groq','surplus','any','gemini','gigachat','cloudru','deepseek','openrouter','zai','opencode','llm7','kilo'], set:{}}
};
seedBuiltInAgents();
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
function seedBuiltInAgents(){ if(Object.keys(profiles).length===0){ for(const k of Object.keys(BUILTIN_AGENTS)){ profiles[k]={order:BUILTIN_AGENTS[k].order.slice(),set:{}}; } try{ saveProfilesFile(); }catch{} } }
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
const EMBEDDED_UI = `<!doctype html><html lang="en"><head><meta charset="utf-8"><title>Agent7XP - provider setup (3 panes)</title>
<style>
:root{--ink:#17212b;--paper:#f4f1e8;--card:#ffffff;--line:#e0d9cc;--line2:#d6cfc0;--muted:#5f6d7b;--active:#1f6b4a;--active-bg:#e6f3ea;--skip:#a3332a;--skip-bg:#f9e8e5;--accent:#c03716;--mono:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace}
*{box-sizing:border-box}
body{background:var(--paper);color:var(--ink);font-family:"Segoe UI","Helvetica Neue",Arial,sans-serif;font-size:clamp(14px,1.05vw,16px);line-height:1.5;margin:0;padding:clamp(12px,2vw,26px);-webkit-font-smoothing:antialiased}
.eyebrow{display:inline-block;font-size:11.5px;font-weight:700;letter-spacing:.16em;text-transform:uppercase;color:var(--accent);margin-bottom:8px}
h1{font-size:clamp(22px,2.9vw,34px);line-height:1.14;letter-spacing:-.025em;margin:0 0 8px;max-width:64ch;text-wrap:balance}
.lede{max-width:68ch;color:var(--muted);font-size:clamp(13.5px,1.1vw,15px);margin:0 0 18px}
.muted{color:var(--muted);font-size:12.5px}
.cols{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,1fr) minmax(0,1fr);gap:18px;align-items:start;margin-top:4px}
@media(max-width:1180px){.cols{grid-template-columns:1fr 1fr}}
@media(max-width:760px){.cols{grid-template-columns:1fr}}
.card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:clamp(12px,1.5vw,18px)}
.card h2{font-size:13px;letter-spacing:.05em;text-transform:uppercase;color:var(--muted);margin:0 0 10px}
.row{display:flex;gap:8px;flex-wrap:wrap;margin:8px 0}
.row.center{align-items:center}
.grid2{display:grid;grid-template-columns:1fr 1fr;gap:6px}
label{font-size:12px;color:var(--muted)}
select,input,button{font:inherit}
select,input{padding:7px 9px;border:1px solid var(--line);border-radius:8px;background:#fff;color:var(--ink);width:100%}
button{padding:7px 12px;border:0;border-radius:8px;background:var(--accent);color:#fff;cursor:pointer;transition:transform .06s ease;font-weight:600;white-space:nowrap}
button:active{transform:scale(.97)}
button.ghost{background:var(--line2);color:var(--ink)}
button.ink{background:var(--ink)}
.envs{font-size:11px;color:var(--muted);margin:3px 0 4px}
code{font-family:var(--mono);font-size:10.5px;background:var(--line2);padding:1px 5px;border-radius:5px}
.grp{margin:8px 0}
.chip{display:inline-flex;align-items:center;gap:6px;padding:5px 10px;border:1px solid var(--line);border-radius:999px;background:#fff;font-size:12px;cursor:pointer;margin:2px}
.chip b{font-size:11px;color:var(--accent)}
.agent{display:inline-flex;align-items:center;gap:6px;padding:6px 11px;border:1px solid var(--active);border-radius:999px;background:var(--active-bg);font-size:12px;cursor:pointer;margin:2px;color:var(--active);font-weight:600}
.agent b{font-size:11px}
#pal{display:grid;gap:6px;margin-top:8px}
.slot{display:flex;align-items:center;gap:7px;padding:7px 9px;border:1px solid var(--line);border-radius:8px;background:#fff;font-size:13px}
.slot .nm{flex:1 1 auto;min-width:0}
.slot .nm b{font-size:13px}
.slot .nm small{color:var(--muted);font-size:11px}
.slot .hint{flex:1 1 auto;min-width:140px;color:var(--muted);font-size:11px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.slot .env{flex:0 0 auto;min-width:96px}
.slot button{flex:0 0 auto;padding:3px 8px;font-size:11.5px;border-radius:7px}
.slot.off{opacity:.5}
#order{font-family:var(--mono);font-size:12.5px;letter-spacing:.02em;padding:8px 10px;width:100%;min-height:42px}
#chain{display:grid;gap:6px;margin-top:8px;border:1px dashed var(--line2);border-radius:10px;padding:10px}
.li{display:flex;align-items:center;gap:8px;padding:6px 8px;border-radius:8px;background:var(--card);font-size:13px}
.li .idx{flex:0 0 auto;color:var(--muted);font-family:var(--mono);font-variant-numeric:tabular-nums}
.li .nm{flex:1 1 auto}
.li .st{flex:0 0 auto;font-size:11.5px;color:var(--muted)}
.badge{display:inline-block;font-size:10.5px;font-weight:700;padding:2px 7px;border-radius:999px;margin-left:6px}
.badge.on{background:var(--active-bg);color:var(--active);border:1px solid var(--active)}
.badge.off{background:var(--skip-bg);color:var(--skip);border:1px solid var(--skip)}
#ok{margin-top:8px;font-size:12.5px;color:var(--muted)}
.hintrow{font-size:11.5px;color:var(--muted);margin:4px 0 2px}
#qlist{margin-top:10px}
</style></head><body>
<div class="eyebrow">Шлюз провайдеров — одна очередь, три окна</div>
<h1>Agent7XP: ключи, очередь, живая цепочка</h1>
<p class="lede">"Быстро/Обычно/Глубоко" — одна цепочка. <b>Агент</b> = сохранённый профиль: свои ключи и своя очередь; один клик — и это рабочая конфигурация. <b>Окно 1</b> — агенты и ключи. <b>Окно 2</b> — точный порядок перебора. <b>Окно 3</b> — что реально пойдёт после гейта ключ/флаг. Нет ключа/флага — маршрут пропускается, попытка не сгорает. Страница помнит настройку (localStorage), живая цепочка обновляется каждые 10 с.</p>
<div class="cols">
<div class="card">
<h2>1 — Агенты и ключи</h2>
<div class="grp">
<span class="muted" style="margin-right:auto">агенты в один клик:</span>
<button class="agent" data-agent="fast"><b>быстро</b> Groq+Gemini+Cloud.ru</button>
<button class="agent" data-agent="free"><b>ru-free</b> Cloud.ru+GigaChat+LLM7+Kilo (работает из РФ)</button>
<button class="agent" data-agent="deep"><b>глубоко</b> Gemini+AnyModel+OpenRouter первыми (качество)</button>
</div>
<div class="grp">
<div class="chip" data-preset="fast"><b>Быстро</b> groq+gemini+cloudru</div>
<div class="chip" data-preset="free"><b>RU-free</b> cloudru+gigachat+llm7+kilo</div>
<div class="chip" data-preset="paid"><b>Платно</b> gemini+anymodel+openrouter+surplus</div>
<div class="chip" data-preset="all"><b>Всё</b> рекомендуемый порядок</div>
</div>
<div class="row center"><span class="muted" style="margin-right:auto">профиль агента</span><span class="muted" id="pstat">нет загруженного агента — правки идут в рабочую конфигурацию.</span></div>
<div class="row"><input id="pname" placeholder="имя нового агента (agent-1)"><button id="psave">сохранить как агента</button><button id="puse" class="ghost">загрузить агента</button></div>
<div class="row"><select id="psel" style="max-width:240px"></select><span class="muted" id="pcount"></span></div>
<div class="grp">
<div class="row"><select id="pid"></select><input id="slot" placeholder="key|url[|model]  -  '-' clears the slot"></div>
<div class="row"><button id="addall">добавить всех активных providers</button><button id="clearq" class="ghost">очистить очередь</button></div>
</div>
<div class="grp">
<label><input type="checkbox" id="flg-llm7" style="width:auto"> enable LLM7 anonymous fallback</label>
<label style="margin-left:10px"><input type="checkbox" id="flg-kilo" style="width:auto"> enable Kilo anonymous fallback</label>
</div>
<p class="hintrow">Слот без ключа или флага просто пропускается — попытка не сгорает. Ключи хранятся по агентам (профиль); очередь — своя у каждого агента.</p>
<div id="pal"></div>
</div>
<div class="card">
<h2>2 — Очередь (в этом порядке)</h2>
<div class="row"><input id="order" placeholder="groq,cloudru,llm7 ..."></div>
<div class="row center">
<button id="apply">применить очередь</button>
<button id="preset" class="ink">заполнить рекомендуемое</button>
<button id="copylive" class="ghost">скопировать из live</button>
<span class="muted" id="applied" style="margin-left:auto"></span>
</div>
<div class="row grid2"><button id="topgemini" class="ghost">gemini первым</button><button id="topcloudru" class="ghost">cloud.ru первым</button><button id="topgroq" class="ghost">groq первым</button></div>
<div class="grp"><div class="hintrow">Пиши id через запятую или жми чипы/кнопки агентов. Неизвестные отбрасываются; недостающие базовые id дописываются при применении.</div></div>
<div id="qlist"></div>
</div>
<div class="card">
<h2>3 — Что реально пойдёт</h2>
<div class="row center" style="gap:14px"><span class="muted" id="pollstat">автообновление каждые 10 с</span><button id="toggpoll" class="ghost">pause</button></div>
<div class="hintrow">Что реально уйдёт на следующий запрос после гейта ключ/флаг. «has key» — маршрут идёт; «skip» — нет ключа/флага.</div>
<div id="chain"></div>
<div id="ok"></div>
</div>
</div>
<script>
const q = window.location.search || '?token=';
const esc = v => String(v ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c]);
let order = __ORDER__;
window.__providers = __PROV__;
window.__chain = __CHAIN__;
window.__flags = __FLAGS__;
window.__profiles = __PROF__;
let pollPaused = false;

const store = { load(){ try{ return JSON.parse(localStorage.getItem('agent7xp_ui')||'null')||{}; }catch{} return {}; }, save(o){ try{ localStorage.setItem('agent7xp_ui', JSON.stringify(o)); }catch{} } };

const PRESETS = { fast:{o:['groq','gemini','cloudru','gigachat'],d:'быстрые ответы — Groq первым, затем Gemini/Cloud.ru'}, free:{o:['cloudru','gigachat','llm7','kilo'],d:'работает из РФ без зарубежных ключей: Cloud.ru, GigaChat, LLM7, Kilo'}, deep:{o:['gemini','any','openrouter','surplus'],d:'качество сначала: Gemini, AnyModel, OpenRouter, Surplus'}, paid:{o:['gemini','any','openrouter','surplus','deepseek','zai'],d:'платные ключи с лимитом: Gemini/Any/OpenRouter/Surplus + DeepSeek/Z AI'}, all:{o:['gemini','groq','cloudru','gigachat','anymodel','openrouter','surplus','deepseek','opencode','llm7','kilo'],d:'рекомендуемый дефолт — весь базовый порядок'} };

function renderPal(){ const pal=document.getElementById('pal'); if(!pal||!window.__providers)return; pal.innerHTML=(window.__providers||[]).map(p=>{ const st=p.active?'<span class="badge on">has key</span>':'<span class="badge off">skip</span>'; const queued=order.includes(p.id)?' queued':''; return '<div class="slot'+queued+'" data-id="'+esc(p.id)+'"><span class="nm"><b>'+esc(p.name)+'</b> <small>'+esc(p.model||'?')+'</small> '+st+'</span><span class="hint" title="'+esc(p.hint||'')+'">'+esc(p.hint||'')+'</span><span class="env"><code>'+esc(p.env)+'</code></span><button type="button" data-add="'+esc(p.id)+'">queue</button></div>'; }).join(''); }
function renderQlist(){ const el=document.getElementById('qlist'); if(!el)return; if(!order.length){el.innerHTML='<div class="muted">очередь пуста — введи id или используй чип агента.</div>';return;} el.innerHTML=order.map((id,i)=>{const p=(window.__providers||[]).find(x=>x.id===id); const nm=p?p.name:id; const mk=p&&p.active?'<span class="badge on">has key</span>':'<span class="badge off">skip</span>'; return '<div class="li"><span class="idx">'+(i+1)+'.</span><span class="nm"><b>'+esc(nm)+'</b> '+mk+'</span><span class="st"><button data-mv="up:'+i+'" class="ghost">up</button><button data-mv="dn:'+i+'" class="ghost">down</button><button data-mv="rm:'+i+'" class="ghost">x</button></span></div>'; }).join(''); }
function pushOrder(id){ if(!order.includes(id))order.push(id); renderPal(); renderQlist(); }
function applyOrderStr(v){ if(!v||!v.trim())return; order=(v||'order').split(/[,\\s]+/).filter(Boolean); }

async function setAgent(name, ids){ order=ids.slice(); const c=document.getElementById('order'); if(c)c.value=order.join(', '); const ok=document.getElementById('ok'); const post=async body=>{ const r=await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify(body)}); return r.ok; }; const a=await post({profile:name}); const b=await post({use:name}); ok.textContent=(a&&b)?('Агент готов: '+name+' - keys restored, queue is this agent order'):'Ошибка создания/загрузки агента'; if(a&&b){ try{ const j=await(await fetch('/config.json'+q)).json(); window.__profiles=j.profiles||window.__profiles; psync(); store.save({order, flags:flagsToJSON()}); }catch{} } renderPal(); renderQlist(); }

document.addEventListener('click', e => {
  const add=e.target.closest('button[data-add]'); if(add){ pushOrder(add.dataset.add); const c=document.getElementById('order'); if(c)c.value=order.join(', '); }
  const ag=e.target.closest('button[data-agent]'); if(ag){ setAgent(ag.dataset.agent, (PRESETS[ag.dataset.agent]&&PRESETS[ag.dataset.agent].o)||[]); }
  const mv=e.target.closest('button[data-mv]'); if(mv){ const [act,i]=mv.dataset.mv.split(':'); const n=+i; if(act==='up'&&n>0){ const t=order[n]; order[n]=order[n-1]; order[n-1]=t; } else if(act==='dn'&&n<order.length-1){ const t=order[n]; order[n]=order[n+1]; order[n+1]=t; } else if(act==='rm'){ order.splice(n,1); } const c=document.getElementById('order'); if(c)c.value=order.join(', '); renderQlist(); }
});
document.getElementById('apply').onclick=async()=>{ const v=document.getElementById('order').value; if(!v||!v.trim())return; applyOrderStr(v); const r=await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({order:v})}); const ok=document.getElementById('ok'); ok.textContent=r.ok?('Применено: '+v):('Error '+r.status); if(r.ok){ store.save({order, flags:flagsToJSON()}); await refresh(); } renderQlist(); };
document.getElementById('preset').onclick=()=>{ order=PRESETS.all.slice(); const c=document.getElementById('order'); if(c)c.value=order.join(', '); renderPal(); renderQlist(); };
['topgemini','topgroq','topcloudru'].forEach(id=>{ const el=document.getElementById(id); if(el) el.onclick=()=>{ const top=id.replace('top',''); order=[top].concat(order.filter(x=>x!==top)); const c=document.getElementById('order'); if(c)c.value=order.join(', '); renderQlist(); }; });
document.getElementById('copylive').onclick=async()=>{ let j={}; try{j=await(await fetch('/config.json'+q)).json();}catch{} if(Array.isArray(j.chain)&&j.chain.length){ const ids=(j.chain||[]).map(t=>{ const p=(window.__providers||[]).find(x=>x.name===t.name); return (p&&t.hasKey)?p.id:''; }).filter(Boolean); order=ids; const c=document.getElementById('order'); if(c)c.value=order.join(', '); renderQlist(); } };
document.getElementById('addall').onclick=()=>{ (window.__providers||[]).forEach(p=>{ if(p.active&&!order.includes(p.id))order.push(p.id); }); const c=document.getElementById('order'); if(c)c.value=order.join(', '); renderPal(); renderQlist(); };
document.getElementById('clearq').onclick=()=>{ order=[]; const c=document.getElementById('order'); if(c)c.value=''; renderQlist(); };
document.getElementById('order').addEventListener('input',e=>{ applyOrderStr(e.target.value); renderQlist(); });
['fast','free','paid','all'].forEach(k=>{ const ids=(PRESETS[k]&&PRESETS[k].o)||[]; const el=document.querySelector('.chip[data-preset="'+k+'"]'); if(el) el.onclick=()=>{ const ok3=document.getElementById('ok'); if(ok3&&PRESETS[k]&&PRESETS[k].d)ok3.textContent='Агент «'+k+'»: '+PRESETS[k].d; order=ids.slice(); const c=document.getElementById('order'); if(c)c.value=order.join(', '); renderPal(); renderQlist(); }; });
async function flagsToJSON(){ return {llm7:document.getElementById('flg-llm7').checked?'1':'0', kilo:document.getElementById('flg-kilo').checked?'1':'0'}; }
async function toggleFlag(id,on){ const r=await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({set:{[id]:on?'1':'0'}})}); if(r.ok){ store.save({order, flags:flagsToJSON()}); await refresh(); } else document.getElementById('ok').textContent='Error '+r.status; }
document.getElementById('flg-llm7').onchange=e=>toggleFlag('llm7',e.target.checked);
document.getElementById('flg-kilo').onchange=e=>toggleFlag('kilo',e.target.checked);
function syncFlags(){ const f=window.__flags||{}; document.getElementById('flg-llm7').checked=f.llm7===true||f.llm7==='1'; document.getElementById('flg-kilo').checked=f.kilo===true||f.kilo==='1'; }
function psync(){ const p=window.__profiles||{names:[],active:null}; const sel=document.getElementById('psel'); if(sel){ sel.innerHTML=['<option value="">— агент —</option>'].concat((p.names||[]).map(n=>'<option value="'+esc(n)+'">'+esc(n)+(n===p.active?' (active)':'')+'</option>')).join(''); sel.value=p.active||''; } document.getElementById('pcount').textContent=(p.names||[]).length? ((p.names||[]).length+' saved') : ''; const pdesc=(PRESETS[p.active]&&PRESETS[p.active].d)||''; document.getElementById('pstat').textContent=p.active?('активный агент: '+p.active+(pdesc?' — '+pdesc:'')):'нет загруженного агента — правки идут в рабочую конфигурацию.'; }
document.getElementById('psave').onclick=async()=>{ const n=document.getElementById('pname').value.trim(); const ok=document.getElementById('ok'); if(!n){ok.textContent='Дай агенту имя.';return;} const r=await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({profile:n})}); ok.textContent=r.ok?('Агент сохранён: '+n):('Error '+r.status); if(r.ok){ document.getElementById('pname').value=''; try{ const j=await(await fetch('/config.json'+q)).json(); window.__profiles=j.profiles||window.__profiles; }catch{} psync(); store.save({order, flags:flagsToJSON()}); } };
document.getElementById('puse').onclick=async()=>{ const n=document.getElementById('psel').value; const ok=document.getElementById('ok'); if(!n){ok.textContent='Сначала выбери агента.';return;} const r=await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({use:n})}); ok.textContent=r.ok?('Загружен агент: '+n):('Error '+r.status); if(r.ok)await refresh(); };
async function refresh(){ let j={}; try{j=await(await fetch('/config.json'+q)).json();}catch{} if(Array.isArray(j.order))order=j.order; const c=document.getElementById('order'); if(c&&c!==document.activeElement)c.value=order.join(', '); if(j.providers)window.__providers=j.providers; if(j.chain){ const cc=document.getElementById('chain'); if(cc)cc.innerHTML=(j.chain).map(t=>'<div class="li"><span class="idx">'+(j.chain.indexOf(t)+1)+'.</span><span class="nm"><b>'+esc(t.name)+'</b> <small>'+(t.model||'')+'</small></span><span class="st">'+(t.hasKey?'<span class="badge on">has key</span>':'<span class="badge off">skip</span>')+'</span></div>').join(''); }
 if(j.flags)window.__flags=j.flags; syncFlags(); if(j.profiles)window.__profiles=j.profiles; psync(); renderPal(); renderQlist(); }
document.getElementById('toggpoll').onclick=()=>{ pollPaused=!pollPaused; document.getElementById('pollstat').textContent=pollPaused?'пауза — клик, чтобы продолжить':'автообновление каждые 10 с'; document.getElementById('toggpoll').textContent=pollPaused?'resume':'pause'; };
setInterval(()=>{ if(!pollPaused)refresh(); }, 10000);
document.addEventListener('DOMContentLoaded',()=>{ const m=store.load(); if(m&&m.order&&m.order.length)order=m.order; if(m&&m.flags){ document.getElementById('flg-llm7').checked=m.flags.llm7==='1'||m.flags.llm7===true; document.getElementById('flg-kilo').checked=m.flags.kilo==='1'||m.flags.kilo===true; } syncFlags(); psync(); renderPal(); renderQlist(); const c=document.getElementById('order'); if(c)c.value=order.join(', '); });
</script></body></html>`;
function fallbackHtml(){ return EMBEDDED_UI; }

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
              if (!entry && BUILTIN_AGENTS[name]) entry = {order:BUILTIN_AGENTS[name].order.slice(), set:{}};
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