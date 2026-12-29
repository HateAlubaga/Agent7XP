import { createServer } from 'node:http';
import { pathToFileURL } from 'node:url';
import { once } from 'node:events';
import { randomBytes } from 'node:crypto';
import { readFileSync, writeFileSync } from 'node:fs';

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

function configHtml(env, applied){
  const snap = snapshotOf(env);
  const opts = snap.providers.map(p => `<option value="${htmlEscape(p.id)}">${htmlEscape(p.name)}</option>`).join('');
  const pal = snap.providers.map(p => {
    const st = p.active ? `<b style="color:#1a7f37">в—Џ ${htmlEscape(p.name)}</b>` : `<span style="color:#b00">в—‹ ${htmlEscape(p.name)}</span>`;
    return `<div class="slot ${p.active?'':'off'}" data-id="${htmlEscape(p.id)}">`+
      `<span class="nm">${st}</span><span class="md"><small>${htmlEscape(p.model)}</small></span>`+
      `<span class="env"><code>${htmlEscape(p.env)}</code></span>`+
      `<button type="button" data-add="${htmlEscape(p.id)}">РІ РѕС‡РµСЂРµРґСЊ</button></div>`;
  }).join('\n');
  const rlist = snap.chain.map(t => `<div class="li"><span class="idx">вЂў</span><span class="nm"><b>${htmlEscape(t.name)}</b> <small>${htmlEscape(t.model)}</small></span><span class="st">${t.hasKey?'СЃ РєР»СЋС‡РѕРј':'Р±РµР· РєР»СЋС‡Р° (Р°РЅРѕРЅРёРјРЅРѕ/РїСЂРѕРїСѓСЃРє)'}</span></div>`).join('\n');
  const cur = snap.order.join(', ');
  return `<!doctype html><html lang="ru"><head><meta charset="utf-8"><title>Agent7XP вЂ” РЅР°СЃС‚СЂРѕР№РєР° РїСЂРѕРІР°Р№РґРµСЂРѕРІ</title>
<style>
:root{--ink:#17212b;--paper:#f4f1e8;--card:#ffffff;--line:#e0d9cc;--line2:#d6cfc0;--muted:#5f6d7b;--active:#1f6b4a;--active-bg:#e6f3ea;--skip:#a3332a;--skip-bg:#f9e8e5;--accent:#c03716;--mono:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace}
*{box-sizing:border-box}
body{background:var(--paper);color:var(--ink);font-family:"Segoe UI","Helvetica Neue",Arial,sans-serif;font-size:clamp(14px,1.05vw,16px);line-height:1.55;margin:0;padding:clamp(14px,2.2vw,30px);-webkit-font-smoothing:antialiased}
.eyebrow{display:inline-block;font-size:11.5px;font-weight:700;letter-spacing:.16em;text-transform:uppercase;color:var(--accent);margin-bottom:8px}
h1{font-size:clamp(23px,3.1vw,36px);line-height:1.16;letter-spacing:-.025em;margin:0 0 10px;max-width:60ch;text-wrap:balance}
.lede{max-width:62ch;color:var(--muted);font-size:clamp(14px,1.15vw,15.5px);margin:0 0 20px}
.muted{color:var(--muted);font-size:13px}
.cols{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,1fr);gap:20px;align-items:start;margin-top:4px}
@media(max-width:860px){.cols{grid-template-columns:1fr}}
.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:clamp(14px,1.7vw,20px);box-shadow:0 1px 2px rgba(23,33,43,.05)}
.card>h2{font-size:clamp(15px,1.4vw,17px);margin:0 0 4px;letter-spacing:-.01em;text-wrap:balance}
.card>.sub,.card p.sub{color:var(--muted);font-size:13px;margin:0 0 14px;max-width:60ch}
.ruler{height:1px;background:var(--line);margin:14px 0}
.row{display:flex;align-items:center;gap:9px;flex-wrap:wrap;margin:11px 0}
.row.stack{align-items:stretch}
label.f{font-size:13px;color:var(--ink);display:inline-flex;align-items:center;gap:7px;cursor:pointer}
label.f input[type=checkbox]{accent-color:var(--accent);width:15px;height:15px;cursor:pointer}
select,input[type=text]{font:inherit;font-size:13.5px;color:var(--ink);background:#fff;border:1px solid var(--line2);border-radius:8px;padding:8px 10px;width:100%;box-sizing:border-box}
select:focus,input[type=text]:focus{outline:2px solid var(--accent);outline-offset:1px;border-color:transparent}
button{font:inherit;font-size:13px;font-weight:600;color:var(--ink);background:#fff;border:1px solid var(--line2);border-radius:8px;padding:8px 13px;cursor:pointer;letter-spacing:-.01em}
button:hover{background:#f2ede3}
button:active{transform:scale(.98);background:#ece6d9}
button:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
button.pri{background:var(--accent);color:#fff;border-color:var(--accent)}
button.pri:hover{background:#b63512}
button.pri:active{background:#a53110;transform:scale(.98)}
.slot,.li{display:flex;align-items:center;gap:10px;padding:9px 6px;border-bottom:1px solid var(--line);flex-wrap:wrap}
.slot:last-child,.li:last-child{border-bottom:none}
.slot.off{opacity:.62}
.slot .hint{flex-basis:100%;color:var(--muted);font-size:12px;line-height:1.45;letter-spacing:.01em;padding-left:26px;text-wrap:pretty}
.nm{flex:1 1 auto;min-width:118px}
.md{flex:1 1 auto;color:var(--muted);font-size:12.5px;min-width:92px}
.env{flex:0 1 auto;color:var(--muted);font-size:11.5px;letter-spacing:.01em}
code{font-family:var(--mono);font-size:11.5px;background:#f1ece2;padding:1px 5px;border-radius:5px}
.badge{font-size:11px;font-weight:700;padding:3px 9px;border-radius:999px;white-space:nowrap}
.badge.on{color:var(--active);background:var(--active-bg)}
.badge.off{color:var(--skip);background:var(--skip-bg)}
.chain{border:1px dashed var(--line2);border-radius:10px;padding:11px 11px;margin:12px 0;background:#fbf9f3}
.chain>h3{font-size:13px;margin:0 0 8px;color:var(--muted);letter-spacing:-.01em}
.li .idx{color:var(--muted);min-width:20px;font-variant-numeric:tabular-nums}
.li .nm{flex:2 1 168px}
.li .st{flex:1 1 130px;font-size:12px;color:var(--muted);font-variant-numeric:tabular-nums}
.ctl{display:flex;gap:3px;flex:0 0 auto}
.ctl button{font-size:11px;padding:4px 7px;border-radius:6px;background:#f1ece2}
.ctl button:hover{background:#e7ddd0}
.ctl button:active{transform:scale(.96)}
#cur{font-family:var(--mono);font-size:12.5px;padding:9px 10px;margin:10px 0;font-variant-numeric:tabular-nums}
#ok{color:var(--active);font-weight:600;font-size:13px;min-height:1em}
footer{margin-top:22px;color:var(--muted);font-size:12.5px}
footer a{color:var(--accent);text-decoration:underline;text-underline-offset:3px}
input::placeholder{color:#7c8793;opacity:1}
</style></head><body>
<h1>Agent7XP вЂ” РЅР°СЃС‚СЂРѕР№РєР° РїСЂРѕРІР°Р№РґРµСЂРѕРІ</h1>
<p class="lede">РћРґРЅР° РѕС‡РµСЂРµРґСЊ РЅР° РІСЃРµ СЂРµР¶РёРјС‹ (В«Р‘С‹СЃС‚СЂРѕ/РћР±С‹С‡РЅРѕ/РўС‰Р°С‚РµР»СЊРЅРѕВ»). РЎР»РµРІР° вЂ” РїРёС€РµС€СЊ РєР»СЋС‡ Рё Р°РґСЂРµСЃ РїСЂРѕРІР°Р№РґРµСЂР° РІРјРµСЃС‚Рµ Рё РІС‹Р±РёСЂР°РµС€СЊ РѕС‡РµСЂРµРґСЊ, СЃРїСЂР°РІР° вЂ” СЃРјРѕС‚СЂРёС€СЊ, С‡С‚Рѕ СЂРµР°Р»СЊРЅРѕ РїРѕР№РґС‘С‚ РІ С…РѕРґ. Р‘РµР· РєР»СЋС‡Р°/С„Р»Р°РіР° РјР°СЂС€СЂСѓС‚ РїСЂРѕРїСѓСЃРєР°РµС‚СЃСЏ Рё РЅРµ С‚СЂР°С‚РёС‚ РїРѕРїС‹С‚РєСѓ.</p>
<div class="cols">
 <div class="col"><h2>РћС‡РµСЂРµРґСЊ вЂ” РІС‹Р±СЂР°С‚СЊ</h2>
  <div class="row"><label>РџСЂРѕРІР°Р№РґРµСЂ</label><select id="pid">${opts}</select></div>
  <div class="row"><label>РљР»СЋС‡|Р°РґСЂРµСЃ [|РјРѕРґРµР»СЊ]</label><input id="kv" class="grow" placeholder="sk-xxx|https://api.example/v1/chat/completions"></div>
  <div class="row"><button type="button" class="pri" id="setkey">Р—Р°РґР°С‚СЊ РєР»СЋС‡ Рё Р°РґСЂРµСЃ</button><span class="muted" style="font-size:11px">РѕРґРЅРѕ РїРѕР»Рµ: СЃРЅР°С‡Р°Р»Р° РєР»СЋС‡, РїРѕС‚РѕРј | Рё Р°РґСЂРµСЃ, РїРѕС‚РѕРј | Рё РјРѕРґРµР»СЊ (РµСЃР»Рё РЅР°РґРѕ)</span></div>
  <div class="row"><button type="button" class="pri" id="preset">Р РµРєРѕРјРµРЅРґСѓРµРјС‹Р№ РїРѕСЂСЏРґРѕРє вЂ” Р Р¤</button><span class="muted" style="font-size:12px">РІРїРёС€РµС‚ РїРѕСЂСЏРґРѕРє; В«РџСЂРёРјРµРЅРёС‚СЊВ» СЃРѕС…СЂР°РЅРёС‚</span></div>
  <div class="row stack"><div style="flex:1 1 150px">РџСЂРѕС„РёР»СЊ РїСЂРѕРµРєС‚Р°</div><div style="flex:2 1 220px"><input id="pname" placeholder="РёРјСЏ РїСЂРѕРµРєС‚Р° (lat, -, _)"></div><div style="flex:0 0 auto"><button type="button" id="psave">РЎРѕС…СЂР°РЅРёС‚СЊ РїСЂРѕС„РёР»СЊ</button></div><div style="flex:1 1 180px"><select id="psel"></select></div><div style="flex:0 0 auto"><button type="button" id="puse">Р—Р°РіСЂСѓР·РёС‚СЊ</button></div></div>
  <div class="row"><span class="muted" style="font-size:11.5px" id="pstat">РџСЂРѕС„РёР»Рё С…СЂР°РЅСЏС‚ СЃРІРѕСЋ РѕС‡РµСЂРµРґСЊ Рё РєР»СЋС‡Рё РѕС‚РґРµР»СЊРЅРѕ РѕС‚ Р°РєС‚РёРІРЅРѕР№ РєРѕРЅС„РёРіСѓСЂР°С†РёРё.</span></div>
  <div class="row"><label style="font-size:12px"><input type="checkbox" id="flg-llm7" style="width:auto"> LLM7 (Р°РЅРѕРЅРёРјРЅС‹Р№ fallback)</label><label style="font-size:12px;margin-left:8px"><input type="checkbox" id="flg-kilo" style="width:auto"> Kilo (Р°РЅРѕРЅРёРјРЅС‹Р№ fallback)</label></div>
  <div id="pal"></div>
  <label style="margin-top:8px;font-size:12.5px">РџРѕР»Рµ РѕС‡РµСЂРµРґРё (id С‡РµСЂРµР· Р·Р°РїСЏС‚СѓСЋ):<br><input id="cur" value="${htmlEscape(cur)}"></label>
  <div class="row"><button type="button" class="pri" id="apply">РџСЂРёРјРµРЅРёС‚СЊ РѕС‡РµСЂРµРґСЊ</button><button type="button" id="reset">РЎР±СЂРѕСЃРёС‚СЊ РїРѕ СѓРјРѕР»С‡Р°РЅРёСЋ</button></div>
 </div>
 <div class="col"><h2>РЎРјРѕС‚СЂРµС‚СЊ вЂ” С‡С‚Рѕ СЂРµР°Р»СЊРЅРѕ РїРѕР№РґС‘С‚ РІ С…РѕРґ</h2>
  <p class="muted" style="font-size:11.5px">Р­С„С„РµРєС‚РёРІРЅР°СЏ РѕС‡РµСЂРµРґСЊ: РєР°Рє С€Р»СЋР· РїСЂРѕР±СѓРµС‚ СЃРµР№С‡Р°СЃ (РїРѕСЃР»Рµ РіРµР№С‚РёРЅРіР° РєР»СЋС‡Р°/С„Р»Р°РіР° Рё СЃ Р°РґСЂРµСЃР°РјРё РёР· env). РќР°СЃС‚СЂРѕР№РєР° вЂ” Р»РµРІР°СЏ РєРѕР»РѕРЅРєР°.</p>
  <div class="chain" id="chain">${rlist}</div>
  <h2 style="margin:12px 0 6px">РќР°СЃС‚СЂРѕРµРЅРЅР°СЏ РѕС‡РµСЂРµРґСЊ (РїРµСЂРµСЃС‚Р°РІРёС‚СЊ)</h2>
  <div id="list"></div>
 </div>
</div>
<p><a href="/config.json" target="_blank">config.json (РјР°С€РёРЅРѕС‡РёС‚Р°РµРјС‹Р№)</a> &middot; /health вЂ” 200.</p>
<p id="ok" class="muted"></p>
<script>
const tok = new URLSearchParams(location.search).get('token')||'';
const q = tok ? '?token='+encodeURIComponent(tok) : '';
const lnk = document.querySelector('a[href="/config.json"]'); if(lnk) lnk.href += q;
window.__providers = ${JSON.stringify(snap.providers)};
window.__chain = ${JSON.stringify(snap.chain)};
window.__flags = ${JSON.stringify(snap.flags)};
window.__profiles = ${JSON.stringify({names: snap.profiles, active: snap.activeProfile})};
const cur = document.getElementById('cur');
const list = document.getElementById('list');
const pal = document.getElementById('pal');
const RECOMMENDED = ['gemini','groq','zai','gigachat','anymodel','openrouter','surplus','deepseek','opencode','llm7','kilo'];
let order = ${JSON.stringify(snap.order)};
function esc(s){ return String(s).replace(/[&<>"]/g, c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c])); }
function renderProviders(){ pal.innerHTML = (window.__providers||[]).map(p=>{ const st = p.active?'<b style="color:#1a7f37">в—Џ '+esc(p.name)+'</b>':'<span style="color:#b00">в—‹ '+esc(p.name)+'</span>'; const h = p.hint?'<span class="hint">'+esc(p.hint)+'</span>':''; return '<div class="slot '+(p.active?'':'off')+'" data-id="'+esc(p.id)+'"><span class="nm">'+st+'</span>'+h+'<span class="md"><small>'+esc(p.model)+'</small></span><span class="env"><code>'+esc(p.env)+'</code></span><button type="button" data-add="'+esc(p.id)+'">РІ РѕС‡РµСЂРµРґСЊ</button></div>'; }).join(''); }
function setOrderFromPreset(){ cur.value = RECOMMENDED.join(', '); order = RECOMMENDED.slice(); renderList(); }
function renderList(){ renderProviders(); list.innerHTML = (order.length?order:[]).map((id,i)=>{ const p = window.__providers.find(x=>x.id===id); if(!p)return ''; const st = p.active?'Р°РєС‚РёРІРµРЅ':'РїСЂРѕРїСѓСЃРє (РЅРµС‚ РєР»СЋС‡Р°/С„Р»Р°РіР°)'; return '<div class="li" data-id="'+id+'"><span class="idx">'+(i+1)+'.</span><span class="nm"><b>'+p.name+'</b> <small>'+p.model+'</small></span><span class="st">'+st+'</span><span class="ctl"><button type="button" data-act="up" data-i="'+i+'">в–І</button><button type="button" data-act="down" data-i="'+i+'">в–ј</button><button type="button" data-act="del" data-i="'+i+'">вњ•</button></span></div>'; }).join(''); }
document.getElementById('pal').onclick = e => { const b=e.target.closest('button[data-add]'); if(!b)return; const id=b.dataset.add; if(!order.includes(id)){ order.push(id); cur.value = order.join(', '); renderList(); } };
document.getElementById('list').onclick = e => { const b=e.target.closest('button[data-act]'); if(!b)return; const i=+b.dataset.i; const act=b.dataset.act; if(act==='del'){ order.splice(i,1); } else if(act==='up'&&i>0){ const t=order[i-1]; order[i-1]=order[i]; order[i]=t; } else if(act==='down'&&i<order.length-1){ const t=order[i+1]; order[i+1]=order[i]; order[i]=t; } else return; cur.value = order.join(', '); renderList(); };
document.getElementById('setkey').onclick = async () => {
  const id = document.getElementById('pid').value;
  const v = document.getElementById('kv').value.trim();
  const ok = document.getElementById('ok');
  if(!v){ ok.textContent = 'РџСѓСЃС‚Рѕ вЂ” РІРІРµРґРё РєР»СЋС‡|Р°РґСЂРµСЃ.'; return; }
  const r = await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({set:{[id]:v}})});
  ok.textContent = r.ok ? ('Р—Р°РґР°РЅРѕ РґР»СЏ '+id+': '+v) : ('РћС€РёР±РєР° '+r.status);
  if(r.ok) await refresh();
};
document.getElementById('apply').onclick = async () => { await send(cur.value); };
document.getElementById('reset').onclick = () => { window.location.reload(); };
document.getElementById('preset').onclick = setOrderFromPreset;
function flagsToJSON(){ return {llm7:document.getElementById('flg-llm7').checked?'1':'0', kilo:document.getElementById('flg-kilo').checked?'1':'0'}; }
async function toggleFlag(id, on){ const r = await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({set:{[id]:on?'1':'0'}})}); if(r.ok) await refresh(); else document.getElementById('ok').textContent = 'РћС€РёР±РєР° '+r.status; }
document.getElementById('flg-llm7').onchange = e => toggleFlag('llm7', e.target.checked);
document.getElementById('flg-kilo').onchange = e => toggleFlag('kilo', e.target.checked);
function psync(){
  const p = window.__profiles||{names:[],active:null};
  const sel = document.getElementById('psel');
  if (sel){ sel.innerHTML = ['<option value="">вЂ” РїСЂРѕС„РёР»СЊ вЂ”</option>'].concat((p.names||[]).map(n=>'<option value="'+esc(n)+'">'+esc(n)+(n===p.active?' (Р°РєС‚РёРІРЅС‹Р№)':'')+'</option>')).join(''); sel.value = p.active||''; }
  document.getElementById('pstat').textContent = p.active ? ('РђРєС‚РёРІРЅС‹Р№ РїСЂРѕС„РёР»СЊ: '+p.active) : 'РќРё РѕРґРёРЅ РїСЂРѕС„РёР»СЊ РЅРµ Р·Р°РіСЂСѓР¶РµРЅ вЂ” РїСЂР°РІРєР° РёРґС‘С‚ РІ СЂР°Р±РѕС‡СѓСЋ РєРѕРЅС„РёРіСѓСЂР°С†РёСЋ.';
}
document.getElementById('psave').onclick = async ()=>{
  const n = document.getElementById('pname').value.trim();
  const ok = document.getElementById('ok');
  if(!n){ ok.textContent='Р”Р°Р№ РёРјСЏ РїСЂРѕС„РёР»СЋ.'; return; }
  const r = await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({profile:n})});
  ok.textContent = r.ok ? ('РџСЂРѕС„РёР»СЊ СЃРѕС…СЂР°РЅС‘РЅ: '+n) : ('РћС€РёР±РєР° '+r.status);
  if(r.ok){ document.getElementById('pname').value=''; window.__profiles = (await (await fetch('/config.json'+q)).json()).profiles||window.__profiles; psync(); }
};
document.getElementById('puse').onclick = async ()=>{
  const n = document.getElementById('psel').value;
  const ok = document.getElementById('ok');
  if(!n){ ok.textContent='Р’С‹Р±РµСЂРё РїСЂРѕС„РёР»СЊ.'; return; }
  const r = await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({use:n})});
  ok.textContent = r.ok ? ('Р—Р°РіСЂСѓР¶РµРЅ РїСЂРѕС„РёР»СЊ: '+n) : ('РћС€РёР±РєР° '+r.status);
  if(r.ok) await refresh();
};
function syncFlags(){ const f = window.__flags||{}; document.getElementById('flg-llm7').checked = f.llm7===true||f.llm7==='1'; document.getElementById('flg-kilo').checked = f.kilo===true||f.kilo==='1'; }
async function send(v){
  const ids = v.split(/[,\s]+/).filter(Boolean).join(',');
  const r = await fetch('/config'+q,{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify({order:ids})});
  const ok = document.getElementById('ok');
  ok.textContent = r.ok ? ('РџСЂРёРјРµРЅРµРЅРѕ: '+ids) : ('РћС€РёР±РєР° '+r.status);
  if(r.ok) await refresh();
}
async function refresh(){
  let j = {};
  try { j = await (await fetch('/config.json'+q)).json(); } catch {}
  if(Array.isArray(j.order)) order = j.order;
  cur.value = order.join(', ');
  if(j.providers) window.__providers = j.providers;
  if(j.chain){ const c = document.getElementById('chain'); if(c) c.innerHTML = (j.chain).map(t=>'<div class="li"><span class="idx">вЂў</span><span class="nm"><b>'+esc(t.name)+'</b> <small>'+(t.model||'')+'</small></span><span class="st">'+(t.hasKey?'СЃ РєР»СЋС‡РѕРј':'Р±РµР· РєР»СЋС‡Р° (Р°РЅРѕРЅРёРјРЅРѕ/РїСЂРѕРїСѓСЃРє)')+'</span></div>').join(''); }
  if(j.flags) window.__flags = j.flags;
  syncFlags();
  if (j.profiles) window.__profiles = j.profiles;
  psync();
  renderList();
}
document.addEventListener('DOMContentLoaded', () => { syncFlags(); psync(); renderList(); });
</script></body></html>`;
}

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
        if (req.method === 'GET') { try{ let html = readFileSync(import.meta.dirname + '/config.html','utf8'); const sn = snapshotOf(env); html = html.replace('__PROV__', JSON.stringify(sn.providers)).replace('__CHAIN__', JSON.stringify(sn.chain)).replace('__FLAGS__', JSON.stringify(sn.flags)).replace('__PROF__', JSON.stringify({names: sn.profiles, active: sn.activeProfile})).replace('__ORDER__', JSON.stringify(sn.order)); res.writeHead(200,{'content-type':'text/html; charset=utf-8','cache-control':'no-store'}); return res.end(html); }catch(e){ console.error('[ui]', e.message); res.writeHead(500,{'content-type':'text/plain'}); return res.end('ui load error'); } }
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
              if (!name) return fail(res,404,'РџСЂРѕС„РёР»СЊ РЅРµ РЅР°Р№РґРµРЅ: '+String(j.use));
              let entry = null;
              try { const pf = JSON.parse(readFileSync(profilesFile(),'utf8')); if (pf && pf.profiles && pf.profiles[name]) entry = pf.profiles[name]; } catch {}
              if (!entry && profiles[name]) entry = profiles[name];
              if (!entry) return fail(res,404,'РџСЂРѕС„РёР»СЊ РЅРµ РЅР°Р№РґРµРЅ: '+name);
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