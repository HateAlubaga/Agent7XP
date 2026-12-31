import { createServer } from 'node:http';
import { pathToFileURL } from 'node:url';
import { once } from 'node:events';
import { randomBytes } from 'node:crypto';
import { readFileSync, writeFileSync, existsSync, readdirSync } from 'node:fs';

const opencodeSession = 'ses_' + randomBytes(16).toString('hex');

export const PROVIDER_IDS = ['groq','surplus','any','gemini','gigachat','cloudru','deepseek','openrouter','zai','opencode','llm7','kilo','custom1','custom2','custom3'];

const baseOrder = ['groq','surplus','any','gemini','gigachat','cloudru','deepseek','openrouter','zai','opencode','llm7','kilo','custom1','custom2','custom3'];

const appliedSet = {};
const modelOverrides = {};

const ROUTE_IDS = ['geo','agent7xp','tfg'];
const DEFAULT_ROUTE_PROVIDERS = {geo:'cloudru', agent7xp:'groq', tfg:'llm7'};
let routeSettings = [];
let providerSettings = {};

function defaultRouteSettings(){
  return ROUTE_IDS.map(id => ({id, provider:DEFAULT_ROUTE_PROVIDERS[id]}));
}
function normalizeRouteSettings(raw){
  const selected = new Map(), order = [];
  if (Array.isArray(raw)) for (const r of raw) {
    if (!r || !ROUTE_IDS.includes(r.id) || selected.has(r.id)) continue;
    if (!PROVIDER_IDS.includes(r.provider)) continue;
    selected.set(r.id, {id:r.id, provider:r.provider});
    order.push(r.id);
  }
  for (const id of ROUTE_IDS) if (!selected.has(id)) order.push(id);
  return order.map(id => selected.get(id) || {id, provider:DEFAULT_ROUTE_PROVIDERS[id]});
}
function routeConfig(){
  return routeSettings.length ? normalizeRouteSettings(routeSettings) : defaultRouteSettings();
}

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
function writeOrderFile(list){ try{ const p=orderFile(); writeFileSync(p, JSON.stringify({order:list.slice(), set:appliedSet, models:modelOverrides, routes:routeSettings, providers:providerSettings},null,2),'utf8'); console.error('[dbg-write] WROTE '+p+' order len='+list.length); return true; }catch(e){ console.error('[dbg-write] FAIL '+e.message); return false; } }
function currentOrder(){
  let saved = baseOrder.slice();
  try {
    const j = JSON.parse(readFileSync(orderFile(),'utf8'));
    if (Array.isArray(j.order) && j.order.length) {
      const valid = [...new Set(j.order.filter(id => PROVIDER_IDS.includes(id)))];
      if (valid.length) saved = valid;
    }
  } catch {}
  const preferred = routeSettings.length ? routeConfig().map(r => r.provider) : [];
  const seen = new Set();
  const out = [];
  for (const id of [...preferred, ...saved, ...baseOrder]) {
    if (!PROVIDER_IDS.includes(id) || seen.has(id)) continue;
    seen.add(id); out.push(id);
  }
  return out;
}
function ensureOrderFileHasCloudru(){ try{ const p=orderFile(); const raw=readFileSync(p,'utf8'); if(!raw || !raw.trim()){ writeOrderFile(baseOrder); return; } const j=JSON.parse(raw); if(Array.isArray(j.order)&&!j.order.includes('cloudru')){ const known=new Set(j.order.filter(id=>PROVIDER_IDS.includes(id))); const out=[...j.order.slice(), ...baseOrder.filter(id=>!known.has(id))]; writeOrderFile(out); } }catch(e){ try{ writeOrderFile(baseOrder); }catch{} } }


function loadOrderFile(env){
  try {
    const raw = readFileSync(orderFile(),'utf8');
    if (!raw || !raw.trim()){ ensureOrderFileHasCloudru(); return false; }
    const j = JSON.parse(raw);
    routeSettings = Array.isArray(j.routes) && j.routes.length ? normalizeRouteSettings(j.routes) : defaultRouteSettings();
    if (j.set && typeof j.set === 'object') for (const [id,v] of Object.entries(j.set)) { if (v !== '') applySlotValue(env, String(id), v); }
    if (j.models && typeof j.models === 'object') for (const [id,model] of Object.entries(j.models)) {
      if (typeof model === 'string' && model) { const me = modelEnv(id); if (me) { env[me] = model; modelOverrides[id] = model; } }
    }
    providerSettings = j.providers && typeof j.providers === 'object' && !Array.isArray(j.providers) ? j.providers : {};
    for (const [id, p] of Object.entries(providerSettings)) applyStoredProvider(env, id, p);
    return true;
  } catch { return false; }
}
function saveOrderFile(){ try { writeFileSync(orderFile(), JSON.stringify({order:currentOrder().slice(), set:appliedSet, models:modelOverrides, routes:routeSettings, providers:providerSettings},null,2),'utf8'); return true; } catch { return false; } }
console.error('[cloudru-oauth] startup key present: ' + (!!process.env.CLOUDRU_KEY) + ' dot-split: ' + ((process.env.CLOUDRU_KEY || '').split('.').length === 2));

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
function seedBuiltInAgents(){ if(Object.keys(profiles).length===0){ for(const k of Object.keys(BUILTIN_AGENTS)){ profiles[k]={order:BUILTIN_AGENTS[k].order.slice(),set:{}}; } } }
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
  opencode:'OPENCODE_KEY', zai:'ZAI_KEY', llm7:'ENABLE_LLM7=1', kilo:'ENABLE_KILO=1',
  custom1:'CUSTOM1_KEY', custom2:'CUSTOM2_KEY', custom3:'CUSTOM3_KEY'
})[id] || '';
const keyOneEnv = id => ({ groq:'GROQ_KEY_1', surplus:'SURPLUS_KEY', any:'ANYMODEL_KEY', gemini:'GEMINI_KEY',
  gigachat:'GIGACHAT_KEY', cloudru:'CLOUDRU_KEY', deepseek:'DEEPSEEK_KEY', openrouter:'OPENROUTER_KEY',
  opencode:'OPENCODE_KEY', zai:'ZAI_KEY', llm7:'LLM7_KEY', kilo:'KILO_KEY',
  custom1:'CUSTOM1_KEY', custom2:'CUSTOM2_KEY', custom3:'CUSTOM3_KEY' })[id] || '';
const urlEnv = id => ({ groq:'GROQ_URL', surplus:'SURPLUS_URL', any:'ANYMODEL_URL', gemini:'GEMINI_URL',
  gigachat:'GIGACHAT_URL', cloudru:'CLOUDRU_URL', deepseek:'DEEPSEEK_URL', openrouter:'OPENROUTER_URL',
  opencode:'OPENCODE_URL', zai:'ZAI_URL', llm7:'LLM7_URL', kilo:'KILO_URL',
  custom1:'CUSTOM1_URL', custom2:'CUSTOM2_URL', custom3:'CUSTOM3_URL' })[id] || '';
const modelEnv = id => ({ groq:'GROQ_MODEL', surplus:'SURPLUS_MODEL', any:'ANYMODEL_MODEL', gemini:'GEMINI_MODEL',
  gigachat:'GIGACHAT_MODEL', cloudru:'CLOUDRU_MODEL', deepseek:'DEEPSEEK_MODEL', openrouter:'OPENROUTER_MODEL',
  opencode:'OPENCODE_MODEL', zai:'ZAI_MODEL', llm7:'LLM7_MODEL', kilo:'KILO_MODEL',
  custom1:'CUSTOM1_MODEL', custom2:'CUSTOM2_MODEL', custom3:'CUSTOM3_MODEL' })[id] || '';
const enableEnv = id => ({ llm7:'ENABLE_LLM7', kilo:'ENABLE_KILO' })[id] || '';
const providerHint = id => ({ groq:'key; free-tier 10 rpm (gpt-oss-120b)', surplus:'key', any:'key; free models + router', gemini:'key; generous free-tier', gigachat:'key; works from RF (Sber Studio, freemium)', cloudru:'key; free GigaChat 700B tier, works from RF (cloud.ru)', deepseek:'key; prepaid, no free tier - low priority', openrouter:'key; :free variants, no credits needed', zai:'key / often no card; works from RF, GLM-Flash', opencode:'key (anon header bypass is dead - 400)', llm7:'no key (keyless free-tier)', kilo:'no key / flag, free-tier', custom1:'base URL + key + model', custom2:'base URL + key + model', custom3:'base URL + key + model' })[id] || '';

const isCustom = id => /^custom[123]$/.test(id);
function validModel(model){ return typeof model === 'string' && model.length > 0 && model.length <= 200 && !/[\r\n|]/.test(model); }
function applyStoredProvider(env, id, p){
  if (!PROVIDER_IDS.includes(id) || !p || typeof p !== 'object') return;
  const ke = keyOneEnv(id), ue = urlEnv(id), me = modelEnv(id), ef = enableEnv(id);
  if (ke && typeof p.key === 'string' && p.key) { env[ke] = p.key; if (ef) env[ef] = '1'; }
  if (ue && typeof p.url === 'string' && p.url) env[ue] = p.url;
  if (me && validModel(p.model)) { env[me] = p.model; modelOverrides[id] = p.model; }
  if (ef && p.enabled) env[ef] = '1';
}
function clearProvider(env, id){
  if (!PROVIDER_IDS.includes(id)) return false;
  for (const name of [keyOneEnv(id), urlEnv(id), modelEnv(id), enableEnv(id)]) if (name) delete env[name];
  delete modelOverrides[id];
  appliedSet[id] = '-';
  delete providerSettings[id];
  return true;
}
function patchProvider(env, id, patch){
  if (!PROVIDER_IDS.includes(id) || !patch || typeof patch !== 'object') return false;
  if (patch.clear === true) return clearProvider(env, id);
  const p = providerSettings[id] && typeof providerSettings[id] === 'object' ? {...providerSettings[id]} : {};
  const ke = keyOneEnv(id), ue = urlEnv(id), me = modelEnv(id), ef = enableEnv(id);
  if ('name' in patch) {
    const name = String(patch.name || '').trim();
    if (name.length > 80 || /[\r\n]/.test(name)) return false;
    if (name) p.name = name; else delete p.name;
  }
  if ('key' in patch) {
    const key = String(patch.key || '').trim();
    if (key.length > 4096 || /[\r\n]/.test(key)) return false;
    if (key) {
      if (ke) env[ke] = key;
      p.key = key;
      delete appliedSet[id];
      if (ef) env[ef] = '1';
    }
  }
  if ('url' in patch) {
    const raw = String(patch.url || '').trim();
    if (raw.length > 1000 || /[\r\n]/.test(raw)) return false;
    const normalized = raw ? chatUrl(raw) : '';
    if (raw && !normalized) return false;
    if (ue) { if (normalized) env[ue] = normalized; else delete env[ue]; }
    if (raw) p.url = raw; else delete p.url;
  }
  if ('model' in patch) {
    const model = String(patch.model || '').trim();
    if (model && !validModel(model)) return false;
    if (me) { if (model) env[me] = model; else delete env[me]; }
    if (model) { modelOverrides[id] = model; p.model = model; }
    else { delete modelOverrides[id]; delete p.model; }
  }
  if (patch.enable === true && ef) { env[ef] = '1'; p.enabled = true; }
  if (patch.disable === true && ef) { delete env[ef]; delete p.enabled; }
  providerSettings[id] = p;
  return true;
}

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
  if (me && (md || clear)) { if (md) { env[me] = md; modelOverrides[id] = md; } else { delete env[me]; delete modelOverrides[id]; } }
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

function chatUrl(raw){
  let u = String(raw || '').trim();
  if (!u) return '';
  if (!/^https?:\/\//i.test(u)) u = 'https://' + u;
  try {
    const url = new URL(u);
    if (/\/chat\/completions\/?$/i.test(url.pathname)) return url.href;
    url.pathname = url.pathname.replace(/\/+$/, '') + (url.pathname.includes('/v1') ? '' : '/v1') + '/chat/completions';
    return url.href;
  } catch { return ''; }
}
function modelsUrl(raw){
  const chat = chatUrl(raw);
  if (!chat) return '';
  return chat.replace(/\/chat\/completions\/?$/i, '/models');
}

function slotsOf(env){
  const u = (id, def) => env[urlEnv(id)] || def;
  return {
    custom1:  { n:'Свой OpenAI-совместимый 1', u:chatUrl(u('custom1','')), keys:k1(env.CUSTOM1_KEY), ann:!!chatUrl(u('custom1','')) },
    custom2:  { n:'Свой OpenAI-совместимый 2', u:chatUrl(u('custom2','')), keys:k1(env.CUSTOM2_KEY), ann:!!chatUrl(u('custom2','')) },
    custom3:  { n:'Свой OpenAI-совместимый 3', u:chatUrl(u('custom3','')), keys:k1(env.CUSTOM3_KEY), ann:!!chatUrl(u('custom3','')) },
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
    cloudru:  { n:'Cloud.ru',  u:chatUrl(u('cloudru','https://foundation-models.api.cloud.ru/v1')),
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
  if (id==='custom1') return env.CUSTOM1_MODEL || 'default';
  if (id==='custom2') return env.CUSTOM2_MODEL || 'default';
  if (id==='custom3') return env.CUSTOM3_MODEL || 'default';
  return 'default';
}

function chainOf(env){
  const ones = slotsOf(env);
  return currentOrder().flatMap(id => {
    const s = ones[id];
    if (!s || !s.u) return [];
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
      const stored = providerSettings[id] && typeof providerSettings[id] === 'object' ? providerSettings[id] : {};
      const customUrl = isCustom(id) && typeof stored.url === 'string' ? stored.url : '';
      const customName = isCustom(id) && typeof stored.name === 'string' && stored.name.trim() ? stored.name.trim() : '';
      return {
        id, name:customName || s.n, env:keyEnv(id), url:customUrl || s.u,
        custom: isCustom(id),
        model: modelOf(env,id),
        hasKey:s.keys.length>0, anonymous:s.ann,
        active: isCustom(id) ? !!s.u : (s.keys.length>0 || s.ann),
        hint: providerHint(id)
      };
    }),
    routes: routeConfig(),
    chain: chainOf(env).map(t => ({ name:t.name, model:t.model, hasKey:!!t.key })),
    order: currentOrder().slice(),
    flags: { llm7: (env.ENABLE_LLM7==='1'), kilo: (env.ENABLE_KILO==='1') },
    profiles: Object.keys(profiles),
    activeProfile: activeProfile || null,
    persistedOrderFile: orderFile()
  };
}

async function fetchModels(env, id, request){
  const s = slotsOf(env)[id];
  if (!s) return {models:[], error:'Неизвестный провайдер.'};
  const url = modelsUrl(s.u);
  if (!url) return {models:[], error:'Сначала укажи адрес и сохрани.'};
  const headers = {accept:'application/json'};
  const key = Array.isArray(s.keys) && s.keys.length ? s.keys[0] : '';
  if (key) headers.authorization = 'Bearer ' + key;
  if (s.hdr) Object.assign(headers, s.hdr);
  let response;
  try {
    response = await request(url, {headers, redirect:'error', signal:AbortSignal.timeout(20000)});
  } catch {
    return {models:[], error:'Провайдер не ответил. Введи модель вручную.'};
  }
  if (!response || !response.ok) return {models:[], error:'Провайдер не отдал модели (HTTP ' + (response ? response.status : 'error') + '). Введи модель вручную.'};
  let data;
  try {
    const text = await response.text();
    if (text.length > 4 * 1024 * 1024) return {models:[], error:'Слишком длинный список. Введи модель вручную.'};
    data = JSON.parse(text);
  } catch {
    return {models:[], error:'Не удалось прочитать список. Введи модель вручную.'};
  }
  const raw = Array.isArray(data) ? data : (Array.isArray(data.data) ? data.data : (Array.isArray(data.models) ? data.models : []));
  const seen = new Set(), models = [];
  for (const item of raw) {
    let id = typeof item === 'string' ? item : (item && (item.id || item.name || item.model));
    if (typeof id !== 'string') continue;
    id = id.trim().replace(/^models\//, '');
    if (!id || id.length > 200 || /[\r\n]/.test(id) || seen.has(id)) continue;
    seen.add(id); models.push(id);
    if (models.length >= 1000) break;
  }
  if (!models.length) return {models:[], error:'Список пуст. Введи модель вручную.'};
  return {models};
}

function htmlEscape(s){ return String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c]); }
function scriptJson(value){ return JSON.stringify(value).replace(/</g, '\\u003c').replace(/\u2028/g, '\\u2028').replace(/\u2029/g, '\\u2029'); }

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
const EMBEDDED_UI = `<!doctype html>
<html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Agent7XP — три окна</title>
<style>
:root{--ink:#17212b;--paper:#f4f1e8;--line:#ddd6c8;--muted:#66717c;--accent:#b83918;--green:#1f6b4a}
*{box-sizing:border-box}body{margin:0;padding:24px;background:var(--paper);color:var(--ink);font:15px/1.45 "Segoe UI",Arial,sans-serif}
main{max-width:1080px;margin:auto}h1{font-size:25px;margin:0 0 6px}.sub{color:var(--muted);margin:0 0 16px;font-size:13px}
#now{margin-bottom:16px;font-size:14px}.cols{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:14px}
.card{background:#fff;border:1px solid var(--line);border-radius:14px;padding:16px}.card h2{font-size:16px;margin:0 0 4px}
.status{font-size:12px;color:var(--muted);min-height:18px;margin-bottom:8px}.status.ok{color:var(--green)}
label{display:block;font-size:12px;color:var(--muted);margin:10px 0 4px}select,input{width:100%;padding:9px;border:1px solid var(--line);border-radius:8px;background:#fff;color:var(--ink);font:inherit;font-size:14px}
.modelrow{display:flex;gap:6px}.modelrow input{min-width:0}.modelrow button{flex:0 0 auto;padding:8px 10px}
.actions{display:flex;gap:7px;margin-top:14px;flex-wrap:wrap}button{border:0;border-radius:8px;padding:9px 11px;background:var(--accent);color:#fff;font:600 13px inherit;cursor:pointer}button.ghost{background:#e8e2d7;color:var(--ink)}
#msg{min-height:20px;margin-top:14px;font-size:13px;color:var(--muted)}
.add{margin-top:16px;padding:12px 14px;background:#fff;border:1px solid var(--line);border-radius:12px;display:none;gap:8px;align-items:end;flex-wrap:wrap}.add label{margin:0}.add>div{min-width:150px;flex:1}
@media(max-width:850px){.cols{grid-template-columns:1fr}body{padding:14px}}
</style></head><body><main>
<h1>Три окна</h1>
<p class="sub">В каждом окне выбери своего провайдера. Порядок сверху — порядок переключения.</p>
<div id="now"></div>
<div class="cols" id="cards"></div>
<div class="add" id="add"><div><label>Провайдер</label><select id="addProvider"></select></div><div><label>Ключ</label><input id="addKey" type="password" autocomplete="off" placeholder="вставь ключ"></div><div class="actions" style="margin-top:0"><button id="addSave">Добавить ключ</button><button class="ghost" id="addCancel">Отмена</button></div></div>
<div class="actions"><button class="ghost" id="addOpen">Добавить ключ</button></div>
<div id="msg"></div>
</main>
<script>
const PROVIDERS = __PROV__;
let ROUTES = __ROUTES__;
const NAMES = {geo:'По странам', agent7xp:'Agent7XP', tfg:'Tokens for Good'};
const CONNECTABLE = ['groq','surplus','any','gemini','cloudru','llm7','kilo'];
const byId = id => PROVIDERS.find(p => p.id === id) || {id,name:id,url:'',model:'',active:false,custom:false};
const esc = s => String(s ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const token = new URLSearchParams(location.search).get('token') || '';
const api = path => path + (token ? (path.includes('?') ? '&' : '?') + 'token=' + encodeURIComponent(token) : '');
const modelsByProvider = {};

function note(text, bad){ const m=document.getElementById('msg'); m.textContent=text; m.style.color=bad?'#a3332a':''; }
function visibleProviders(){ return PROVIDERS.filter(p => p.custom || p.active || ROUTES.some(r => r.provider === p.id)); }
function providerOptions(selected){
  const list = visibleProviders();
  if (!list.some(p => p.id === selected)) list.unshift(byId(selected));
  return list.map(p => '<option value="'+esc(p.id)+'"'+(p.id===selected?' selected':'')+'>'+esc(p.name)+(p.active?'':' — не подключён')+'</option>').join('');
}
function routeLabel(r,i){ return (i+1)+'. '+esc(NAMES[r.id] || r.id)+' — '+esc(byId(r.provider).name); }
function render(){
  document.getElementById('now').innerHTML = '<b>Порядок:</b> ' + ROUTES.map(routeLabel).join(' → ');
  document.getElementById('cards').innerHTML = ROUTES.map((r,i) => {
    const p = byId(r.provider);
    const status = p.active ? (p.hasKey ? 'ключ сохранён' : 'подключён без ключа') : 'не подключён';
    const custom = p.custom;
    return '<section class="card"><h2>'+esc(NAMES[r.id] || r.id)+'</h2><div class="status '+(p.active?'ok':'')+'">'+esc(status)+'</div>'+
      '<label>Провайдер</label><select data-provider="'+i+'">'+providerOptions(r.provider)+'</select>'+
      (custom ? '<label>Название</label><input data-name="'+i+'" value="'+esc(p.name)+'" placeholder="Мой провайдер">'+
        '<label>Base URL</label><input data-url="'+i+'" value="'+esc(p.url||'')+'" placeholder="https://host/v1">' : '')+
      '<label>Ключ</label><input data-key="'+i+'" type="password" autocomplete="off" placeholder="'+(p.hasKey?'оставь пустым, чтобы не менять':'вставь ключ')+'">'+
      '<label>Модель</label><div class="modelrow"><input data-model="'+i+'" list="models-'+i+'" value="'+esc(p.model||'')+'" placeholder="выбери или введи"><button class="ghost" data-models="'+i+'" title="Обновить список">↻</button></div>'+
      '<datalist id="models-'+i+'"></datalist>'+
      '<div class="actions"><button data-save="'+i+'">Сохранить</button><button class="ghost" data-first="'+i+'"'+(i===0?' disabled':'')+'>Первым</button></div></section>';
  }).join('');
  const rest = PROVIDERS.filter(p => !p.custom && !p.active && CONNECTABLE.includes(p.id));
  document.getElementById('addProvider').innerHTML = rest.map(p => '<option value="'+esc(p.id)+'">'+esc(p.name)+'</option>').join('');
  document.getElementById('addOpen').style.display = rest.length ? '' : 'none';
  for (let i=0;i<ROUTES.length;i++) renderModelOptions(i);
}
function renderModelOptions(i){
  const p = byId(ROUTES[i].provider);
  const list = modelsByProvider[p.id] || [];
  const dl = document.getElementById('models-'+i);
  if (dl) dl.innerHTML = list.map(m => '<option value="'+esc(m)+'"></option>').join('');
}
async function post(body){ const r = await fetch(api('/config'),{method:'POST',headers:{'content-type':'application/json'},body:JSON.stringify(body)}); const j = await r.json().catch(()=>({})); if(!r.ok) throw new Error(j.error?.message || ('HTTP '+r.status)); return j; }
async function refresh(){
  try {
    const j = await (await fetch(api('/config.json'))).json();
    if (Array.isArray(j.providers)) for (const p of j.providers) { const old = byId(p.id); Object.assign(old,p); }
    if (Array.isArray(j.routes) && j.routes.length) ROUTES = j.routes;
  } catch {}
  render();
  for (let i=0;i<ROUTES.length;i++) loadModels(i, true);
}
async function loadModels(i, quiet){
  const id = ROUTES[i].provider;
  const p = byId(id);
  if (!p.active) return;
  try {
    const r = await fetch(api('/config/models?provider='+encodeURIComponent(id)));
    const j = await r.json();
    if (j.models && j.models.length) { modelsByProvider[id] = j.models; renderModelOptions(i); }
    else if (!quiet) note(j.error || 'Список моделей пуст, введи модель вручную.', true);
  } catch { if (!quiet) note('Не удалось загрузить модели. Введи модель вручную.', true); }
}
function readCard(i){
  const p = byId(ROUTES[i].provider);
  const provider = document.querySelector('[data-provider="'+i+'"]').value;
  const key = document.querySelector('[data-key="'+i+'"]').value.trim();
  const model = document.querySelector('[data-model="'+i+'"]').value.trim();
  const patch = {};
  if (key) patch.key = key;
  if (model) patch.model = model;
  if (p.custom) {
    const name = document.querySelector('[data-name="'+i+'"]')?.value.trim();
    const url = document.querySelector('[data-url="'+i+'"]')?.value.trim();
    if (provider === ROUTES[i].provider) {
      if (name) patch.name = name;
      if (url) patch.url = url;
    }
  }
  return {provider, patch, model};
}
document.addEventListener('change', async e => {
  const sel = e.target.closest('[data-provider]');
  if (!sel) return;
  const i = +sel.dataset.provider;
  ROUTES[i].provider = sel.value;
  render();
  await post({routes:ROUTES.map(r => ({id:r.id, provider:r.provider}))});
  await refresh();
  loadModels(i, true);
});
document.addEventListener('click', async e => {
  const b = e.target.closest('button'); if(!b) return;
  try {
    if (b.dataset.models !== undefined) { await loadModels(+b.dataset.models, false); return; }
    if (b.dataset.first !== undefined) {
      const i = +b.dataset.first;
      ROUTES = [ROUTES[i], ...ROUTES.filter((_,j)=>j!==i)];
      await post({routes:ROUTES.map(r => ({id:r.id,provider:r.provider}))});
      note(NAMES[ROUTES[0].id]+' теперь первый.');
      await refresh(); return;
    }
    if (b.dataset.save !== undefined) {
      const i = +b.dataset.save;
      const c = readCard(i);
      await post({provider:{id:c.provider,patch:c.patch},routes:ROUTES.map((r,j) => ({id:r.id,provider:j===i?c.provider:r.provider}))});
      ROUTES[i].provider = c.provider;
      note('Сохранено.');
      await refresh(); return;
    }
  } catch(err){ note('Не сохранилось: '+err.message, true); }
});
document.getElementById('addOpen').addEventListener('click', () => { document.getElementById('add').style.display='flex'; });
document.getElementById('addCancel').addEventListener('click', () => { document.getElementById('add').style.display='none'; });
document.getElementById('addSave').addEventListener('click', async () => {
  const id = document.getElementById('addProvider').value;
  const key = document.getElementById('addKey').value.trim();
  if (!id || !key) { note('Выбери провайдера и вставь ключ.', true); return; }
  try {
    await post({provider:{id,patch:{key}}});
    document.getElementById('addKey').value='';
    document.getElementById('add').style.display='none';
    note('Ключ сохранён.');
    await refresh();
  } catch(err){ note('Не сохранилось: '+err.message, true); }
});
render();
for (let i=0;i<ROUTES.length;i++) loadModels(i, true);
</script></body></html>
`;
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
  const clients = new Map((env.AGENT_TOKENS || '').split(',').map(s=>s.trim())
    .filter(Boolean).map(token=>[`Bearer ${token}`, {start:0, count:0}]));
  if (env === process.env) { loadOrderFile(env); ensureOrderFileHasCloudru(); }
  else { routeSettings = []; providerSettings = {}; }
  if (!planFor(env,'agent-fast').length) throw Error('Configure at least one provider');
  const rpm = Number(env.RPM || 12);
  if (!Number.isSafeInteger(rpm) || rpm < 1) throw Error('Invalid RPM');
  if (!cloudruTokCache.started) {
    cloudruTokCache.started = true;
    refreshCloudruToken(env).catch(() => {});
    const timer = setInterval(() => refreshCloudruToken(env).catch(() => {}), 15 * 60 * 1000);
    if (timer.unref) timer.unref();
    console.error('[cloudru-oauth] scheduler armed (15 min refresh)');
  }
  let active = 0;
  return createServer({requestTimeout:15000}, async (req,res) => {
    try {
      const url = new URL(req.url,'http://x');
      if (req.method === 'GET' && req.url === '/health') return json(res,200,{ok:true});
      if (url.pathname === '/config.json') {
        if (!tokenOk(req,clients)) return fail(res,401,'Wrong Agent7XP token.');
        return json(res,200,snapshotOf(env));
      }
      if (url.pathname === '/config/models') {
        if (!tokenOk(req,clients)) return fail(res,401,'Wrong Agent7XP token.');
        if (req.method !== 'GET') return fail(res,405,'Method not supported.');
        const id = String(url.searchParams.get('provider') || '');
        if (!PROVIDER_IDS.includes(id)) return json(res,200,{models:[],error:'Неизвестный провайдер.'});
        return json(res,200,await fetchModels(env,id,request));
      }
      if (url.pathname === '/config') {
        if (!tokenOk(req,clients)) return fail(res,401,'Wrong Agent7XP token.');
        if (req.method === 'GET') {
          try {
            let html = readUiHtml() || fallbackHtml();
            const sn = snapshotOf(env);
            html = html
              .replace('__PROV__', () => scriptJson(sn.providers))
              .replace('__ROUTES__', () => scriptJson(sn.routes))
              .replace('__ORDER__', () => scriptJson(sn.order));
            res.writeHead(200,{'content-type':'text/html; charset=utf-8','cache-control':'no-store'});
            return res.end(html);
          } catch(e) {
            console.error('[ui]', e.message);
            res.writeHead(500,{'content-type':'text/plain'});
            return res.end('ui load error');
          }
        }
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
           let ord = null, set = null, models = null;
           if (j && typeof j === 'object'){ ord = j.order; set = j.set; models = j.model; } else { const u = new URLSearchParams(body); ord = u.get('order'); }
           if (j && typeof j === 'object') {
             if (j.provider !== undefined) {
               const request = j.provider;
               if (!request || typeof request !== 'object' || Array.isArray(request) || !PROVIDER_IDS.includes(request.id)) return fail(res,400,'Unknown provider.');
               if (!request.patch || typeof request.patch !== 'object' || Array.isArray(request.patch)) return fail(res,400,'Check provider settings.');
               if (!patchProvider(env, request.id, request.patch)) return fail(res,400,'Check provider settings.');
             }
             if (j.routes !== undefined) {
               if (!Array.isArray(j.routes) || j.routes.length > ROUTE_IDS.length) return fail(res,400,'Check routes.');
               const seenRoutes = new Set();
               for (const r of j.routes) {
                 if (!r || !ROUTE_IDS.includes(r.id) || !PROVIDER_IDS.includes(r.provider) || seenRoutes.has(r.id)) return fail(res,400,'Check routes.');
                 seenRoutes.add(r.id);
               }
               routeSettings = normalizeRouteSettings(j.routes);
             }
           }
           if (models && typeof models === 'object') for (const [id, rawModel] of Object.entries(models)) {
             if (!PROVIDER_IDS.includes(id)) continue;
             const model = String(rawModel).trim();
             if (model && !validModel(model)) continue;
             patchProvider(env, id, {model});
           }
           if (ord != null) {
             const nov = []; const nseen = new Set();
             for (const raw of String(ord).split(/[,\s]+/)) { const id=String(raw).trim(); if(id && PROVIDER_IDS.includes(id) && !nseen.has(id)){ nseen.add(id); nov.push(id); } }
             for (const id of baseOrder){ if(!nseen.has(id)){ nseen.add(id); nov.push(id); } }
             if (nov.length) writeOrderFile(nov);
           }
           if (set && typeof set === 'object') for (const [id,v] of Object.entries(set)) {
             if (!PROVIDER_IDS.includes(id)) continue;
             applySlotValue(env, String(id), v);
             delete providerSettings[id];
           }
           if (activeProfile && profiles[activeProfile]){ profiles[activeProfile] = {order:currentOrder().slice(), set:Object.assign({},appliedSet)}; saveProfilesFile(); }
           const persisted = saveOrderFile();
           const snap = snapshotOf(env);
           return json(res,200,{ok:true,order:snap.order,routes:snap.routes,providers:snap.providers,chain:snap.chain,persisted,activeProfile});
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
