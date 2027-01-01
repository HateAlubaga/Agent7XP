import { createServer } from 'node:http';
import { pathToFileURL } from 'node:url';
import { once } from 'node:events';
import { randomBytes } from 'node:crypto';
import { readFileSync, writeFileSync, existsSync, readdirSync } from 'node:fs';
import { lookup } from 'node:dns/promises';
import { isIP } from 'node:net';
import { Agent, ProxyAgent, fetch as undiciFetch } from 'undici';

const opencodeSession = 'ses_' + randomBytes(16).toString('hex');

export const PROVIDER_IDS = ['groq','surplus','any','gemini','gigachat','cloudru','deepseek','openrouter','zai','opencode','llm7','kilo','custom1','custom2','custom3'];

const baseOrder = ['groq','surplus','any','gemini','gigachat','cloudru','deepseek','openrouter','zai','opencode','llm7','kilo','custom1','custom2','custom3'];

const appliedSet = {};
const modelOverrides = {};

const ROUTE_IDS = ['geo','agent7xp','tfg'];
const DEFAULT_ROUTE_PROVIDERS = {geo:'cloudru', agent7xp:'groq', tfg:'llm7'};
let routeSettings = [];
let providerSettings = {};
let proxySettings = { url:'', country:'' };
let tfgSettings = { key:'', running:false, scheduleMinutes:0, last:'', lastAt:0 };
const proxyAgents = new Map();
const tfgRuntime = { timer:null, busy:false };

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
      const r = await providerFetch(fetch, 'https://ngw.devices.sberbank.ru/api/v2/oauth', { method: 'POST', headers: { Authorization: 'Basic ' + basic, RqUID: rq, 'Content-Type': 'application/x-www-form-urlencoded' }, body: new URLSearchParams({ grant_type: grant }).toString(), signal: AbortSignal.timeout(20000) });
      const t = await r.text();
      let j = null; try { j = JSON.parse(t); } catch {}
      if (j && j.access_token) { cloudruTokCache.token = env.CLOUDRU_KEY = j.access_token; cloudruTokCache.exp = Date.now() + 25 * 60 * 1000; cloudruTokCache.usingToken = true; console.error('[cloudru-oauth] exchanged OK len=' + j.access_token.length + ' grant=' + grant); return; }
      cloudruTokCache.lastErr = 'http ' + r.status + ' ' + t.slice(0, 80);
    } catch (e) { cloudruTokCache.lastErr = e.message; }
  }
  console.error('[cloudru-oauth] exchange FAILED (' + cloudruTokCache.lastErr + ') — keeping raw key as Bearer (cloud.ru service-key style) + chain falls through on 401');
}


const orderFile = () => process.env.CHAIN_ORDER_FILE || 'chain-order.json';
function writeOrderFile(list, explicit = false){
  try {
    const p = orderFile();
    writeFileSync(p, JSON.stringify({
      order:list.slice(), orderExplicit:explicit, set:appliedSet,
      models:modelOverrides, routes:routeSettings, providers:providerSettings,
      proxy:proxySettings, tfg:tfgSettings
    }, null, 2), 'utf8');
    return true;
  } catch (e) {
    console.error('[dbg-write] FAIL ' + e.message);
    return false;
  }
}
function savedOrderState(){
  try {
    const j = JSON.parse(readFileSync(orderFile(),'utf8'));
    const out = {order:baseOrder.slice(), explicit:false, proxyUrl:'', proxyCountry:''};
    if (Array.isArray(j.order) && j.order.length) {
      const order = [...new Set(j.order.filter(id => PROVIDER_IDS.includes(id)))];
      if (order.length) { out.order = order; out.explicit = j.orderExplicit !== false; }
    }
    if (j.proxy && typeof j.proxy === 'object') {
      out.proxyUrl = typeof j.proxy.url === 'string' ? j.proxy.url : '';
      out.proxyCountry = typeof j.proxy.country === 'string' ? j.proxy.country : '';
    }
    return out;
  } catch {}
  return {order:baseOrder.slice(), explicit:false, proxyUrl:'', proxyCountry:''};
}
function currentOrder(){
  const savedState = savedOrderState();
  const preferred = !savedState.explicit && routeSettings.length ? routeConfig().map(r => r.provider) : [];
  const seen = new Set();
  const out = [];
  for (const id of [...preferred, ...savedState.order, ...baseOrder]) {
    if (!PROVIDER_IDS.includes(id) || seen.has(id)) continue;
    seen.add(id); out.push(id);
  }
  return out;
}
function ensureOrderFileHasCloudru(){
  try {
    const p = orderFile();
    const raw = readFileSync(p,'utf8');
    if (!raw || !raw.trim()) { writeOrderFile(baseOrder); return; }
    const j = JSON.parse(raw);
    if (Array.isArray(j.order) && !j.order.includes('cloudru')) {
      const known = new Set(j.order.filter(id => PROVIDER_IDS.includes(id)));
      const out = [...j.order.slice(), ...baseOrder.filter(id => !known.has(id))];
      writeOrderFile(out, j.orderExplicit !== false);
    }
  } catch { try { writeOrderFile(baseOrder); } catch {} }
}


function loadOrderFile(env){
  proxySettings = { url:'', country:'' };
  tfgSettings = { key:'', running:false, scheduleMinutes:0, last:'', lastAt:0, lastStatus:'' };
  try {
    if (typeof env.PROXY_URL === 'string') proxySettings = { url: validProxyUrl(env.PROXY_URL), country: safeCountry(env.PROXY_COUNTRY) };
    if (typeof env.TFG_API_KEY === 'string') tfgSettings.key = env.TFG_API_KEY.trim().slice(0, 512);
    if (!tfgSettings.key && env === process.env) {
      try { const local = JSON.parse(readFileSync('tfg.key.json','utf8')); if (typeof local.api_key === 'string') tfgSettings.key = local.api_key.trim().slice(0, 512); } catch {}
    }
    const raw = readFileSync(orderFile(),'utf8');
    if (!raw || !raw.trim()){ ensureOrderFileHasCloudru(); return false; }
    const j = JSON.parse(raw);
    routeSettings = Array.isArray(j.routes) && j.routes.length ? normalizeRouteSettings(j.routes) : defaultRouteSettings();
    if (j.set && typeof j.set === 'object') for (const [id,v] of Object.entries(j.set)) { if (v !== '') applySlotValue(env, String(id), v); }
    if (j.models && typeof j.models === 'object') for (const [id,model] of Object.entries(j.models)) {
      if (typeof model === 'string' && model) { const me = modelEnv(id); if (me) { env[me] = model; modelOverrides[id] = model; } }
    }
    providerSettings = j.providers && typeof j.providers === 'object' && !Array.isArray(j.providers) ? j.providers : {};
    if (j.proxy && typeof j.proxy === 'object') proxySettings = {
      url: validProxyUrl(j.proxy.url),
      country: safeCountry(j.proxy.country)
    };
    if (j.tfg && typeof j.tfg === 'object') tfgSettings = {
      key: typeof j.tfg.key === 'string' ? j.tfg.key.slice(0, 512) : '',
      running: j.tfg.running === true,
      scheduleMinutes: Number.isFinite(j.tfg.scheduleMinutes) ? Math.max(0, Math.min(1440, j.tfg.scheduleMinutes)) : 0,
      last: typeof j.tfg.last === 'string' ? j.tfg.last.slice(0, 2000) : '',
      lastAt: Number.isFinite(j.tfg.lastAt) ? j.tfg.lastAt : 0,
      lastStatus: typeof j.tfg.lastStatus === 'string' ? j.tfg.lastStatus.slice(0, 200) : ''
    };
    if (!proxySettings.url && typeof env.PROXY_URL === 'string') {
      proxySettings = { url: validProxyUrl(env.PROXY_URL), country: String(env.PROXY_COUNTRY || '').toUpperCase().slice(0,2) };
    }
    if (!tfgSettings.key && typeof env.TFG_API_KEY === 'string') tfgSettings.key = env.TFG_API_KEY.trim();
    if (!tfgSettings.key && env === process.env) {
      try { const local = JSON.parse(readFileSync('tfg.key.json','utf8')); if (typeof local.api_key === 'string') tfgSettings.key = local.api_key.trim(); } catch {}
    }
    for (const [id, p] of Object.entries(providerSettings)) applyStoredProvider(env, id, p);
    return true;
  } catch { return false; }
}
function saveOrderFile(){
  try {
    return writeOrderFile(currentOrder().slice(), savedOrderState().explicit);
  } catch { return false; }
}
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
      if (out.length) writeOrderFile(out, true), changed = true;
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
function validProxyUrl(raw){
  const value = String(raw || '').trim();
  if (!value) return '';
  if (value.length > 1000 || /[\r\n]/.test(value)) return '';
  try {
    const u = new URL(value.replaceAll('{country}','us').replaceAll('{COUNTRY}','US'));
    if (!['http:','https:'].includes(u.protocol) || !u.hostname) return '';
    return value;
  } catch { return ''; }
}
function safeCountry(raw){
  const c = String(raw || '').trim().toUpperCase();
  return /^[A-Z]{2}$/.test(c) ? c : '';
}
function maskProxy(raw){
  if (!raw) return '';
  try {
    const u = new URL(raw.replaceAll('{country}','us').replaceAll('{COUNTRY}','US'));
    return u.protocol + '//' + u.hostname + (u.port ? ':' + u.port : '');
  } catch { return 'задан'; }
}
function publicProxyState(){
  return { configured: !!proxySettings.url, url: maskProxy(proxySettings.url), country: proxySettings.country || '' };
}
function publicTfgState(){
  return {
    configured: !!tfgSettings.key,
    running: !!tfgSettings.running,
    scheduleMinutes: tfgSettings.scheduleMinutes || 0,
    last: tfgSettings.last || '',
    lastAt: tfgSettings.lastAt || 0,
    lastStatus: tfgSettings.lastStatus || ''
  };
}
function proxyUrlFor(country = proxySettings.country){
  const code = safeCountry(country);
  const raw = proxySettings.url;
  if (!raw) return '';
  if (!raw.includes('{country}') && !raw.includes('{COUNTRY}')) return raw;
  if (!code) return '';
  return raw.replaceAll('{country}', code.toLowerCase()).replaceAll('{COUNTRY}', code);
}
function proxyDispatcher(){
  const url = proxyUrlFor();
  if (!url) return undefined;
  if (!proxyAgents.has(url)) proxyAgents.set(url, new ProxyAgent(url));
  return proxyAgents.get(url);
}
function proxiedFetch(url, opts = {}){
  const directFetch = undiciFetch;
  if (!proxySettings.url) return directFetch(url, opts);
  const dispatcher = proxyDispatcher();
  if (!dispatcher) throw Error('Прокси настроен, но страна не указана.');
  return directFetch(url, {...opts, dispatcher});
}
function maskedError(err){
  return String(err && err.message || err || 'ошибка').replace(/[a-zA-Z][a-zA-Z0-9+.-]*:\/\/[^\s/@]+:[^\s/@]+@/g, m => m.replace(/:\/\/[^@]+@/, '://***@')).slice(0, 300);
}
function displayUrl(raw){
  if (!raw) return '';
  try {
    const u = new URL(String(raw).replaceAll('{country}','us').replaceAll('{COUNTRY}','US'));
    u.username = ''; u.password = ''; u.search = ''; u.hash = '';
    return u.href;
  } catch { return ''; }
}
function redactSecrets(text, env = process.env){
  let out = String(text || '');
  const envSecrets = Object.entries(env || {})
    .filter(([name, value]) => /(KEY|TOKEN|SECRET|PASSWORD|PROXY_URL)/i.test(name) && typeof value === 'string' && value.length >= 6)
    .map(([, value]) => value);
  const secrets = [proxySettings.url, tfgSettings.key, ...envSecrets, ...Object.values(providerSettings).flatMap(p => [
    p && typeof p.key === 'string' ? p.key : '',
    p && typeof p.url === 'string' ? p.url : ''
  ])].filter(x => typeof x === 'string' && x.length >= 4);
  for (const secret of secrets) out = out.split(secret).join('***');
  return out;
}
function privateIPv4(ip){
  const p = ip.split('.').map(Number);
  if (p.length !== 4 || p.some(n => !Number.isInteger(n))) return true;
  return p[0] === 0 || p[0] === 10 || p[0] === 127 || (p[0] === 169 && p[1] === 254) ||
    (p[0] === 172 && p[1] >= 16 && p[1] <= 31) || (p[0] === 192 && p[1] === 168) ||
    (p[0] === 100 && p[1] >= 64 && p[1] <= 127) || (p[0] === 198 && (p[1] === 18 || p[1] === 19)) ||
    (p[0] === 192 && p[1] === 0 && p[2] === 0) || (p[0] === 192 && p[1] === 0 && p[2] === 2) ||
    (p[0] === 198 && p[1] === 51 && p[2] === 100) || (p[0] === 203 && p[1] === 0 && p[2] === 113) || p[0] >= 224;
}
function privateIP(ip){
  const v = isIP(ip);
  if (v === 4) return privateIPv4(ip);
  if (v === 6) {
    const s = ip.toLowerCase().replace(/^\[|\]$/g, '');
    if (s.startsWith('::ffff:')) {
      const tail = s.slice(7);
      if (isIP(tail) === 4) return privateIPv4(tail);
      const hex = tail.split(':');
      if (hex.length === 2 && /^[0-9a-f]{1,4}$/.test(hex[0]) && /^[0-9a-f]{1,4}$/.test(hex[1])) {
        const n = parseInt(hex[0], 16), m = parseInt(hex[1], 16);
        return privateIPv4(`${n >> 8}.${n & 255}.${m >> 8}.${m & 255}`);
      }
      return true;
    }
    if (s === '::1' || s === '::') return true;
    if (/^(fc|fd|fe[89ab]|ff)/i.test(s)) return true;
    if (s.startsWith('2001:db8') || s.startsWith('2001:10:') || s.startsWith('2001:2:')) return true;
    return false;
  }
  return true;
}
async function assertPublicHttpUrl(raw){
  let u;
  try { u = new URL(String(raw)); } catch { throw Error('Нужен полный http(s):// адрес.'); }
  if (!['http:','https:'].includes(u.protocol) || u.username || u.password) throw Error('Нужен публичный HTTP(S) адрес без логина и пароля в строке.');
  const hostname = u.hostname.replace(/^\[|\]$/g, '');
  if (!hostname || hostname === 'localhost' || hostname.endsWith('.local')) throw Error('Этот адрес недоступен для проверки.');
  const addresses = isIP(hostname) ? [{address:hostname}] : await lookup(hostname, {all:true, verbatim:true});
  if (!addresses.length || addresses.some(x => privateIP(x.address))) throw Error('Этот адрес недоступен для проверки.');
  return u.href;
}
function publicLookup(hostname, options, callback){
  lookup(hostname, {all:true, verbatim:true}).then(addresses => {
    const allowed = addresses.filter(x => !privateIP(x.address));
    if (!allowed.length) {
      const error = Error('Этот адрес недоступен для проверки.');
      error.code = 'ENOTFOUND';
      callback(error);
      return;
    }
    if (options && options.all) callback(null, allowed);
    else callback(null, allowed[0].address, allowed[0].family);
  }).catch(callback);
}
const publicDispatcher = new Agent({ connect: { lookup: publicLookup } });
function fetchPublicRequest(request, url, opts = {}){
  if (request !== fetch) return request(url, opts);
  // Research pages are untrusted: never let a proxy resolve and connect to private addresses.
  // Direct provider/model calls still use the configured proxy.
  return undiciFetch(url, {...opts, dispatcher:publicDispatcher});
}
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
        id, name:customName || s.n, env:keyEnv(id), url:displayUrl(customUrl || s.u),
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
    persistedOrderFile: orderFile(),
    proxy: publicProxyState(),
    tfg: publicTfgState()
  };
}

function providerFetch(request, url, opts = {}){
  if (proxySettings.url && request === fetch) return proxiedFetch(url, opts);
  return request(url, opts);
}

async function fetchModels(env, id, request, timeoutMs = 20000){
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
    response = await providerFetch(request, url, {headers, redirect:'error', signal:AbortSignal.timeout(timeoutMs)});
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

async function completeTarget(target, messages, request, maxTokens = 1600, timeoutMs = 45000){
  const headers = {'content-type':'application/json'};
  if (target.key) headers.authorization = `Bearer ${target.key}`;
  if (target.hdr) Object.assign(headers, target.hdr);
  const upstream = await providerFetch(request, target.url, {
    method:'POST', headers, redirect:'error',
    signal:AbortSignal.timeout(timeoutMs),
    body:JSON.stringify({model:target.model, messages, stream:false, max_tokens:maxTokens, temperature:0.2})
  });
  if (!upstream.ok) {
    await upstream.body?.cancel();
    throw Error('HTTP ' + upstream.status);
  }
  let text = '';
  for await (const piece of content(upstream)) text += piece;
  if (!text.trim()) throw Error('пустой ответ');
  return text;
}

async function completeWithChain(env, messages, request, maxTokens = 1600){
  const errors = [];
  for (const target of chainOf(env)) {
    try { return await completeTarget(target, messages, request, maxTokens); }
    catch (e) { errors.push(target.name + ': ' + maskedError(e)); }
  }
  throw Error(errors.length ? errors.join('; ') : 'Нет активных провайдеров.');
}

function parseAction(text){
  let value = String(text || '').trim();
  if (value.startsWith('```')) value = value.replace(/^```(?:json)?\s*/i, '').replace(/\s*```$/, '');
  try { return JSON.parse(value); }
  catch {
    const start = value.indexOf('{'), end = value.lastIndexOf('}');
    if (start < 0 || end <= start) return null;
    try { return JSON.parse(value.slice(start, end + 1)); } catch { return null; }
  }
}

async function webSearch(query, request){
  const q = String(query || '').trim().slice(0, 300);
  if (!q) return [];
  const url = 'https://www.bing.com/search?format=rss&q=' + encodeURIComponent(q);
  const r = await providerFetch(request, url, {
    headers:{'user-agent':'Mozilla/5.0'}, redirect:'error', signal:AbortSignal.timeout(20000)
  });
  if (!r.ok) { await r.body?.cancel(); throw Error('Поиск недоступен: HTTP ' + r.status); }
  const xml = (await r.text()).slice(0, 1024 * 1024);
  const clean = s => String(s || '').replace(/<!\[CDATA\[|\]\]>/g, '').replace(/<[^>]+>/g, '')
    .replace(/&amp;/g,'&').replace(/&lt;/g,'<').replace(/&gt;/g,'>').replace(/&quot;/g,'"').replace(/&#39;/g,"'").trim();
  const out = [];
  for (const m of xml.matchAll(/<item>([\s\S]*?)<\/item>/g)) {
    const item = m[1];
    const title = clean(item.match(/<title>([\s\S]*?)<\/title>/)?.[1]);
    const link = clean(item.match(/<link>([\s\S]*?)<\/link>/)?.[1]);
    const snippet = clean(item.match(/<description>([\s\S]*?)<\/description>/)?.[1]);
    if (!title || !link) continue;
    out.push({title, url:link, snippet});
    if (out.length >= 8) break;
  }
  return out;
}

async function fetchPublicPage(raw, request){
  let current = await assertPublicHttpUrl(raw);
  for (let redirects = 0; redirects < 4; redirects++) {
    const r = await fetchPublicRequest(request, current, {
      headers:{'user-agent':'Mozilla/5.0','accept':'text/html,text/plain;q=0.9'},
      redirect:'manual', signal:AbortSignal.timeout(25000)
    });
    if ([301,302,303,307,308].includes(r.status)) {
      const location = r.headers.get('location');
      await r.body?.cancel();
      if (!location) throw Error('Перенаправление без адреса.');
      current = await assertPublicHttpUrl(new URL(location, current).href);
      continue;
    }
    if (!r.ok) { await r.body?.cancel(); throw Error('HTTP ' + r.status); }
    const type = r.headers.get('content-type') || '';
    if (type && !/text\/|json|xml/i.test(type)) { await r.body?.cancel(); return {url:current, text:'[Не текстовый файл: ' + type.slice(0, 80) + ']'}; }
    const rawText = (await r.text()).slice(0, 1024 * 1024);
    const text = rawText
      .replace(/<script\b[\s\S]*?<\/script>/gi, ' ').replace(/<style\b[\s\S]*?<\/style>/gi, ' ')
      .replace(/<[^>]+>/g, ' ').replace(/&nbsp;/g, ' ').replace(/&amp;/g, '&')
      .replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&quot;/g, '"').replace(/&#39;/g, "'")
      .replace(/\s+/g, ' ').trim();
    return {url:current, text:text.slice(0, 16000)};
  }
  throw Error('Слишком много перенаправлений.');
}

function canonicalUrl(raw){
  try {
    const u = new URL(String(raw));
    u.hash = '';
    if ((u.protocol === 'https:' && u.port === '443') || (u.protocol === 'http:' && u.port === '80')) u.port = '';
    u.pathname = u.pathname.replace(/\/+$/, '') || '/';
    return u.href;
  } catch { return String(raw || ''); }
}

function tfgText(result){
  const content = result && result.result && Array.isArray(result.result.content) ? result.result.content : [];
  return content.map(x => x && typeof x.text === 'string' ? x.text : '').filter(Boolean).join('\n');
}

function newTfgSession(request){
  let sessionId = '', id = 0, protocolVersion = '';
  const rpc = async (method, params = {}) => {
    if (!tfgSettings.key) throw Error('Не задан ключ Tokens for Good.');
    const headers = {
      'content-type':'application/json',
      accept:'application/json, text/event-stream',
      'X-TFG-Api-Key':tfgSettings.key
    };
    if (sessionId) headers['Mcp-Session-Id'] = sessionId;
    if (protocolVersion) headers['MCP-Protocol-Version'] = protocolVersion;
    const notification = method.startsWith('notifications/');
    const r = await providerFetch(request, 'https://tokensforgood.ai/mcp', {
      method:'POST', headers, redirect:'error', signal:AbortSignal.timeout(45000),
      body:JSON.stringify(notification ? {jsonrpc:'2.0', method, params} : {jsonrpc:'2.0', id:++id, method, params})
    });
    sessionId = r.headers.get('mcp-session-id') || sessionId;
    if (notification) {
      await r.body?.cancel();
      if (!r.ok) throw Error('TFG: HTTP ' + r.status);
      return {};
    }
    const type = r.headers.get('content-type') || '';
    const body = await r.text();
    let data = null;
    if (type.includes('text/event-stream')) {
      for (const line of body.split(/\r?\n/)) {
        if (!line.startsWith('data:')) continue;
        try { const event = JSON.parse(line.slice(5).trim()); if (event && (event.result || event.error)) data = event; } catch {}
      }
    } else {
      try { data = JSON.parse(body); } catch {}
    }
    if (!r.ok || !data || data.error) throw Error('TFG: ' + (data && data.error && data.error.message || ('HTTP ' + r.status)));
    if (method === 'initialize' && data.result && typeof data.result.protocolVersion === 'string') protocolVersion = data.result.protocolVersion;
    return data;
  };
  return {
    rpc,
    async init(){
      await rpc('initialize', {protocolVersion:'2025-06-18', capabilities:{}, clientInfo:{name:'agent7xp-gateway', version:'1.0'}});
      await rpc('notifications/initialized');
    },
    async tool(name, args = {}){
      const result = await rpc('tools/call', {name, arguments:args});
      return {raw:result, text:tfgText(result), isError:result.result && result.result.isError === true};
    }
  };
}

function isUuid(value){
  return typeof value === 'string' && /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i.test(value);
}
function findClaimId(rawResult, ...fallbackTexts){
  const uuid = '[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}';
  for (const source of [rawResult && rawResult.result && rawResult.result.structuredContent, ...fallbackTexts]) {
    if (!source) continue;
    let data = source;
    if (typeof source === 'string') {
      try { data = JSON.parse(source); }
      catch {
        const match = source.match(new RegExp('claim_?id["\'\\s:=]+(' + uuid + ')', 'i'));
        if (match) return match[1];
        continue;
      }
    }
    const seen = new Set();
    const stack = [data];
    while (stack.length) {
      const value = stack.shift();
      if (!value || typeof value !== 'object' || seen.has(value)) continue;
      seen.add(value);
      const claimId = value.claim_id || value.claimId;
      if (isUuid(claimId)) return claimId;
      for (const nested of Object.values(value)) if (nested && typeof nested === 'object') stack.push(nested);
    }
  }
  return '';
}

async function researchTfgClaim(session, brief, request){
  const methodology = await session.tool('get_methodology', {step:'research'});
  const messages = [
    {role:'system', content:'Ты исследуешь некоммерческую организацию для Tokens for Good. Отвечай ТОЛЬКО одним JSON-объектом без markdown. Действия: {"action":"search","query":"..."}, {"action":"fetch","url":"https://..."}, {"action":"submit","report_markdown":"...","estimated_tokens":1234}, {"action":"no_evidence","report_markdown":"...","estimated_tokens":1234}, {"action":"release"}. Используй только реально открытые страницы. Цитаты в EVIDENCE TABLE должны дословно присутствовать на указанных страницах. Не выдумывай источники, числа и цитаты. Если ничего не найдено, честно используй no_evidence. Сначала изучи методику и задание, затем сделай 3–8 поисков/загрузок и подготовь полный отчёт. Отчёт должен содержать PROMPT 1–5, SUMMARY REPORT 1–7, EVIDENCE TABLE и SOURCES.'},
    {role:'user', content:'ЗАДАНИЕ:\n' + brief.slice(0, 16000) + '\n\nМЕТОДИКА:\n' + methodology.text.slice(0, 30000)}
  ];
  const sources = new Map();
  let final = null;
  for (let step = 0; step < 16; step++) {
    const answer = await completeWithChain(tfgRunEnv, messages, request, 6000);
    const action = parseAction(answer);
    if (!action || typeof action.action !== 'string') {
      messages.push({role:'assistant', content:answer.slice(0, 2000)}, {role:'user', content:'Верни один корректный JSON с действием search, fetch, submit, no_evidence или release.'});
      continue;
    }
    if (action.action === 'search') {
      let result;
      try { result = await webSearch(action.query, request); }
      catch (e) { result = {error:maskedError(e)}; }
      messages.push({role:'assistant', content:JSON.stringify(action)}, {role:'user', content:'РЕЗУЛЬТАТ ПОИСКА:\n' + JSON.stringify(result).slice(0, 12000)});
      continue;
    }
    if (action.action === 'fetch') {
      let result;
      try {
        result = await fetchPublicPage(action.url, request);
        sources.set(canonicalUrl(action.url), result.text);
        sources.set(canonicalUrl(result.url), result.text);
      }
      catch (e) { result = {error:maskedError(e)}; }
      messages.push({role:'assistant', content:JSON.stringify(action)}, {role:'user', content:'ТЕКСТ СТРАНИЦЫ:\n' + JSON.stringify(result).slice(0, 20000)});
      continue;
    }
    if (action.action === 'submit' || action.action === 'no_evidence') { final = action; break; }
    if (action.action === 'release') return {released:true};
    messages.push({role:'assistant', content:JSON.stringify(action)}, {role:'user', content:'Неизвестное действие.'});
  }
  if (!final) throw Error('Модель не подготовила отчёт за отведённые шаги.');
  const report = String(final.report_markdown || '');
  if (report.length < 5000 || !/EVIDENCE TABLE/i.test(report) || /example\.com/i.test(report)) {
    throw Error('Отчёт не прошёл локальную проверку: нужна полная структура, таблица доказательств и реальные источники.');
  }
  if (final.action === 'no_evidence') {
    return {noEvidence:true, report, estimatedTokens:Number(final.estimated_tokens) || 0};
  }
  const evidenceRows = [...report.matchAll(/^\|\s*(a1|a2|a3|b|c|d|e|f)\s*\|([\s\S]*?)\|\s*(https?:\/\/[^\s|]+)\s*\|/gim)];
  const seenQuotes = new Set();
  for (const match of evidenceRows) {
    const quote = match[2].trim().replace(/^"|"$/g, '');
    const sourceUrl = match[3].trim();
    if (!quote || !sourceUrl || seenQuotes.has(match[1] + '|' + quote)) continue;
    seenQuotes.add(match[1] + '|' + quote);
    const sourceKey = canonicalUrl(sourceUrl);
    if (!sources.has(sourceKey)) throw Error('Цитата ссылается на страницу, которую исследователь не открывал: ' + sourceUrl.slice(0, 160));
    const page = sources.get(sourceKey).replace(/\s+/g, ' ').toLowerCase();
    const needle = quote.replace(/\s+/g, ' ').toLowerCase();
    if (needle.length < 12 || !page.includes(needle)) throw Error('Цитата не найдена дословно на указанной странице: ' + quote.slice(0, 120));
  }
  if (!seenQuotes.size && final.action !== 'no_evidence') {
    throw Error('В отчёте нет заполненных строк доказательств. Используй честный no_evidence, если данных нет.');
  }
  return {report, estimatedTokens:Number(final.estimated_tokens) || 0, sources:[...sources.keys()]};
}

let tfgRunEnv = null;

async function runTfgOnce(env, request){
  if (tfgRuntime.busy) return {busy:true};
  tfgRuntime.busy = true;
  tfgRunEnv = env;
  let activeClaimId = '';
  let session = null;
  try {
    session = newTfgSession(request);
    await session.init();
    let result = await session.tool('get_next_validation');
    if (!/No assignment available/i.test(result.text) && !result.isError) {
      activeClaimId = findClaimId(result.raw, result.text);
      if (!activeClaimId) throw Error('TFG не вернул claim_id для валидации.');
      tfgSettings.last = 'Есть задание на валидацию — обрабатываю.';
      const done = await processTfgValidation(session, result.text, request, activeClaimId);
      activeClaimId = '';
      return done;
    }
    result = await session.tool('get_next_consolidation');
    if (!/No assignment available/i.test(result.text) && !result.isError) {
      activeClaimId = findClaimId(result.raw, result.text);
      if (!activeClaimId) throw Error('TFG не вернул claim_id для консолидации.');
      tfgSettings.last = 'Есть задание на консолидацию — обрабатываю.';
      const done = await processTfgConsolidation(session, result.text, request, activeClaimId);
      activeClaimId = '';
      return done;
    }
    result = await session.tool('claim_org', {platform:'agent7xp-gateway'});
    if (/No orgs available/i.test(result.text)) {
      tfgSettings.last = 'Сейчас нет доступных заданий.';
      tfgSettings.lastStatus = 'empty';
      return {ok:true, empty:true, message:tfgSettings.last};
    }
    if (result.isError) throw Error('TFG: ' + result.text.slice(0, 300));
    const claimId = findClaimId(result.raw, result.text);
    if (!claimId) throw Error('TFG не вернул claim_id: ' + result.text.slice(0, 200));
    activeClaimId = claimId;
    tfgSettings.last = 'Получена организация, исследую…';
    const research = await researchTfgClaim(session, result.text, request);
    if (research.released) {
      await session.tool('release_claim', {claim_id:claimId});
      activeClaimId = '';
      tfgSettings.last = 'Задание освобождено: исследование не выполнено.';
      tfgSettings.lastStatus = 'released';
      return {ok:true, released:true};
    }
    const submitted = await session.tool('submit_report', {
      claim_id:claimId,
      report_markdown:research.report,
      estimated_tokens:research.estimatedTokens,
      model_used:'agent7xp-assistant',
      prompt_version:'3.0',
      no_evidence:research.noEvidence === true
    });
    if (submitted.isError) throw Error('TFG отклонил отчёт: ' + submitted.text.slice(0, 500));
    activeClaimId = '';
    tfgSettings.last = research.noEvidence ? 'Отправлен честный отчёт: доказательств не найдено.' : 'Отчёт отправлен в Tokens for Good.';
    tfgSettings.lastStatus = 'submitted';
    return {ok:true, submitted:true, noEvidence:research.noEvidence === true};
  } catch (e) {
    if (activeClaimId) {
      try {
        if (!session) { session = newTfgSession(request); await session.init(); }
        const released = await session.tool('release_claim', {claim_id:activeClaimId});
        if (released.isError) console.error('[tfg] release failed: ' + released.text.slice(0, 120));
      } catch {}
    }
    tfgSettings.last = redactSecrets(maskedError(e));
    tfgSettings.lastStatus = 'error';
    return {ok:false, error:tfgSettings.last};
  } finally {
    tfgSettings.lastAt = Date.now();
    tfgRuntime.busy = false;
    tfgRunEnv = null;
    saveOrderFile();
  }
}

async function processTfgValidation(session, text, request, claimId){
  const methodology = await session.tool('get_methodology', {step:'validate'});
  const answer = await completeWithChain(tfgRunEnv, [
    {role:'system', content:'Ты валидатор Tokens for Good. Используй ТОЛЬКО переданные кэшированные страницы. Ничего не добавляй. Верни ТОЛЬКО JSON: {"validated_reports":[{"claim_id":"...","report_markdown":"..."}],"validation_notes":"...","estimated_tokens":1234}. Если отчёты чистые, верни пустой массив. Можно удалять неподтверждённые строки и исправлять цитаты дословно по кэшу.'},
    {role:'user', content:'ЗАДАНИЕ:\n' + text.slice(0, 50000) + '\n\nМЕТОДИКА:\n' + methodology.text.slice(0, 25000)}
  ], request, 8000);
  const parsed = parseAction(answer);
  if (!parsed || !Array.isArray(parsed.validated_reports)) throw Error('Модель не вернула результат валидации.');
  const result = await session.tool('submit_validation', {
    claim_id:claimId,
    validated_reports:parsed.validated_reports,
    validation_notes:String(parsed.validation_notes || '').slice(0, 2000),
    estimated_tokens:Number(parsed.estimated_tokens) || 0
  });
  if (result.isError) throw Error('TFG отклонил валидацию: ' + result.text.slice(0, 400));
  tfgSettings.last = 'Валидация выполнена.';
  tfgSettings.lastStatus = 'validated';
  return {ok:true, validated:true};
}

async function processTfgConsolidation(session, text, request, claimId){
  const methodology = await session.tool('get_methodology', {step:'consolidate'});
  const answer = await completeWithChain(tfgRunEnv, [
    {role:'system', content:'Ты консолидатор Tokens for Good. Объедини отчёты строго по методике, не выдумывай доказательства. Верни ТОЛЬКО JSON: {"report_markdown":"...","disagreement_rows":[],"estimated_tokens":1234}.'},
    {role:'user', content:'ЗАДАНИЕ:\n' + text.slice(0, 60000) + '\n\nМЕТОДИКА:\n' + methodology.text.slice(0, 25000)}
  ], request, 10000);
  const parsed = parseAction(answer);
  if (!parsed || typeof parsed.report_markdown !== 'string') throw Error('Модель не вернула объединённый отчёт.');
  const result = await session.tool('submit_report', {
    claim_id:claimId,
    report_markdown:parsed.report_markdown,
    estimated_tokens:Number(parsed.estimated_tokens) || 0,
    model_used:'agent7xp-assistant',
    prompt_version:'3.0',
    disagreement_rows:Array.isArray(parsed.disagreement_rows) ? parsed.disagreement_rows.slice(0, 8) : []
  });
  if (result.isError) throw Error('TFG отклонил консолидацию: ' + result.text.slice(0, 400));
  tfgSettings.last = 'Консолидация выполнена.';
  tfgSettings.lastStatus = 'consolidated';
  return {ok:true, consolidated:true};
}

function syncTfgTimer(env, request){
  if (tfgRuntime.timer) { clearInterval(tfgRuntime.timer); tfgRuntime.timer = null; }
  if (!tfgSettings.running || !tfgSettings.scheduleMinutes) return;
  const minutes = Math.max(5, Math.min(1440, tfgSettings.scheduleMinutes));
  tfgRuntime.timer = setInterval(() => { runTfgOnce(env, request).catch(() => {}); }, minutes * 60 * 1000);
  if (tfgRuntime.timer.unref) tfgRuntime.timer.unref();
}

const ASSISTANT_SYSTEM = `Ты — встроенный ИИ-помощник Agent7XP. Отвечай по-русски, коротко и по делу.
Твоя задача: настраивать провайдеров, ключи, модели и их порядок, проверять модели и доступ, настраивать доступ по странам через HTTP(S)-прокси, запускать и останавливать Tokens for Good.
Если для действия не хватает данных, задай один короткий вопрос (например, попроси прокси-URL или API-ключ). Не выдумывай ключи и адреса.
Не показывай секреты. Показывай только, что ключ задан.
Не задавай вопросов: если данных не хватает, выполни ближайшее возможное действие или ответь коротко списком, что могу сделать сам. Никогда не проси модель переспрашивать.
О себе отвечай коротко: ты встроенный помощник Agent7XP, отвечаешь через первого провайдера цепочки (имя и модель не секрет — скажи их из status).
Когда пользователь просит прокси или смену страны, но не прислал адрес: не повторяй вопрос. Один раз объясни, что адрес прокси — внешний сервис и его нельзя придумать, приведи пример вида http://логин-{country}:пароль@host:port, и скажи, что остальные настройки (порядок, ключи, модели, Tokens for Good) работают без прокси. Не предлагай ручные формы.
Доступные действия:
{"action":"status"} — состояние сервера;
{"action":"set_provider","id":"groq|surplus|any|gemini|gigachat|cloudru|deepseek|openrouter|zai|opencode|llm7|kilo|custom1|custom2|custom3","key":"...","url":"https://...","model":"...","clear":false} — сохранить ключ/URL/модель; для llm7/kilo пустой key включает анонимный режим. clear=true удаляет настройки провайдера;
{"action":"set_order","order":["groq","gemini"]} — поставить указанных провайдеров первыми;
{"action":"set_routes","routes":[{"id":"geo|agent7xp|tfg","provider":"groq"}]} — назначить провайдера сценариям;
{"action":"check_providers"} — проверить активных провайдеров через /models и короткий запрос;
{"action":"set_proxy","url":"http://логин-{country}:пароль@host:port","country":"US"} — сохранить HTTP(S)-прокси и страну; {country} заменяется кодом страны в нижнем регистре, {COUNTRY} — в верхнем. Если в сохранённом адресе есть {country}, для смены страны достаточно country без url;
{"action":"clear_proxy"} — отключить прокси;
{"action":"check_proxy"} — проверить, через какую страну сейчас идёт выход;
{"action":"tfg_status"} — состояние Tokens for Good;
{"action":"tfg_key","key":"tfg_live_..."} — сохранить ключ Tokens for Good;
{"action":"tfg_start","intervalMinutes":30} — запустить фоновый цикл Tokens for Good;
{"action":"tfg_stop"} — остановить цикл;
{"action":"tfg_run_now"} — запустить одну проверку заданий сейчас;
{"action":"help"} — список возможностей.

Для доступа по странам объясни: нужен HTTP(S)-прокси, страна выбирается кодом (US, DE, RU и т.п.), желательно с {country} в логине. Если пользователь просто выбрал страну, но прокси не настроен, попроси адрес прокси.
После смены настроек кратко сообщи результат. Не предлагай ручные формы.`;

const assistantProviderAliases = {
  groq:['groq','грок'],
  surplus:['surplus'],
  any:['anymodel','any model','any-model'],
  gemini:['gemini','джемини','гемини'],
  gigachat:['gigachat','гигачат'],
  cloudru:['cloud.ru','cloudru','cloud ru','клауд'],
  deepseek:['deepseek','дипсик'],
  openrouter:['openrouter'],
  zai:['z.ai','z ai','zai'],
  opencode:['opencode','open code'],
  llm7:['llm7','llm 7'],
  kilo:['kilo'],
  custom1:['custom1','custom 1','кастом1'],
  custom2:['custom2','custom 2','кастом2'],
  custom3:['custom3','custom 3','кастом3']
};
const assistantCountryNames = {
  US:['сша','usa','соединенн'], DE:['германи','germany'], RU:['росси','russia'],
  NL:['нидерланд','голланд'], FI:['финлянд'], FR:['франц'],
  GB:['великобритан','британ','uk'], PL:['польш'], KZ:['казахстан'],
  TR:['турци'], AE:['оаэ','эмират'], SG:['сингапур'], JP:['япони'],
  CA:['канад'], SE:['швеци'], CH:['швейцари']
};
function providersMentionedIn(text){
  const lower = text.toLowerCase();
  const found = [];
  for (const [id, aliases] of Object.entries(assistantProviderAliases)) {
    const positions = aliases.map(alias => lower.indexOf(alias)).filter(index => index >= 0);
    if (positions.length) found.push({id, index:Math.min(...positions)});
  }
  return found.sort((a, b) => a.index - b.index).map(x => x.id);
}
function assistantCountryIn(text){
  const lower = text.toLowerCase();
  for (const [code, names] of Object.entries(assistantCountryNames)) {
    if (names.some(name => lower.includes(name))) return code;
  }
  const match = text.match(/(?:^|\s)([A-Za-z]{2})(?=$|[\s.,!?])/);
  return match && assistantCountryNames[match[1].toUpperCase()] ? match[1].toUpperCase() : '';
}
function localAssistantAction(text){
  const raw = String(text || '').trim();
  if (!raw) return null;
  const lower = raw.toLowerCase();
  const url = raw.match(/https?:\/\/\S+/i)?.[0].replace(/[),.;]+$/, '') || '';
  const providers = providersMentionedIn(raw);
  const tfg = /tokens?\s*for\s*good|\btfg\b/i.test(raw);
  const hasSecret = /https?:\/\/|\b(?:api[_\s-]?key|ключ|sk-[a-z0-9])/i.test(raw);
  const country = assistantCountryIn(raw);
  const proxyVerb = /смен|постав|переключ|выбер|настрой|подключ|выйди через|зайди через|из другой стран/i.test(raw);

  if (tfg) {
    if (/останови|стоп|выключи/i.test(raw)) return {action:'tfg_stop'};
    if (/запусти|старт|начни|включи/i.test(raw)) {
      if (/одн\w*\s+проверк|прямо\s+сейчас|сейчас|run\s+now/i.test(raw)) return {action:'tfg_run_now'};
      const minutes = Number(raw.match(/(\d{1,4})\s*(?:мин|минут|minutes?)/i)?.[1]) || 30;
      return {action:'tfg_start', intervalMinutes:Math.max(5, Math.min(1440, minutes))};
    }
    if (/статус|состояни/i.test(raw)) return {action:'tfg_status'};
    return null;
  }
  if (/провер/i.test(raw) && /прокси|стран/i.test(raw)) return {action:'check_proxy'};
  if (/удали|отключи|убери|без|ненуж|отстань|не\s+пристав/i.test(raw) && /прокси/i.test(raw)) return {action:'clear_proxy'};
  if (/(?:прокси|страны?)\s+(?:не\s+нужн|не\s+надо|отключ|пропусти)|без\s+прокси|прокси\s+нет/i.test(raw)) return {action:'status'};
  if (!hasSecret && providers.length && /порядк|постав.*перв|первым|первой/i.test(raw)) {
    return {action:'set_order', order:providers};
  }
  const proxyWord = /прокси|смени страну|страну выхода|выйди через|зайди через|из другой стран/i.test(raw);
  if (proxyWord || country || proxyVerb) {
    if (url) return {action:'set_proxy', url, ...(country ? {country} : {})};
    if (country) {
      const currentUrl = proxySettings.url || (typeof process.env.PROXY_URL === 'string' ? process.env.PROXY_URL : '');
      if (currentUrl && (currentUrl.includes('{country}') || currentUrl.includes('{COUNTRY}'))) return {action:'set_proxy', country};
      return {action:'set_proxy', country, ask:true};
    }
    return {action:'set_proxy', ask:true};
  }
  if (/сам\s|сделай сам|ты (же )?должен|должен уметь|как ии|не давай/i.test(raw)) return proxySettings.url ? {action:'status'} : {action:'set_proxy', ask:true};
  const askedModel = /как(ой|ая|ую|им)?\s*(?:ты\s+)?(модель|модел|ии|нейросет|версий|провайдер)|какая\s+(?:нейросеть|модель)|кто\s+ты|какой\s+ты|чем\s+ты\s+работаешь|какой\s+модель.?\s*отвечаешь/i.test(raw);
  if (askedModel || /^(?:покажи\s+|показать\s+)?(?:статус|состояние)(?:\s+сервера)?[.!?\s]*$/i.test(raw)) return {action:'status'};
  if (/^(?:помощь|help|что ты умеешь)[.!?\s]*$/i.test(raw)) return {action:'help'};
  if (lower === 'статус') return {action:'status'};
  return null;
}

function assistantMenu(){
  return 'Могу выполнить сам: «покажи статус», «поставь первым <провайдер>», «порядок: groq, surplus…», «проверь доступ», «смени страну на DE» (если адрес прокси уже сохранён или задан в переменных), «запусти/останови Tokens for Good». Адрес прокси я придумать не могу — это чужой сервис; пришли его один раз в виде http://логин-{country}:пароль@host:port.';
}
function currentProxyUrl(){
  return proxySettings.url || (typeof process.env.PROXY_URL === 'string' ? process.env.PROXY_URL : '') || savedOrderState().proxyUrl;
}
function assistantState(env){
  const snap = snapshotOf(env);
  return {
    ...snap,
    chain: snap.chain.map(x => ({name:x.name, model:x.model, hasKey:x.hasKey}))
  };
}

async function executeAssistantAction(env, request, action){
  if (!action || typeof action !== 'object') return {reply:assistantMenu()};
  const name = String(action.action || '');
  if (name === 'help') return {reply:'Могу настроить провайдера и модель, проверить доступ, сменить страну через прокси, запустить или остановить Tokens for Good. Просто напиши, что сделать.'};
  if (name === 'status') {
    const s = assistantState(env);
    const active = s.providers.filter(p => p.active).map(p => p.name + ' (' + p.model + ')');
    const model = chainOf(env)[0];
    const modelLine = model ? 'Отвечаю через: ' + model.name + ' (' + model.model + ')' : 'Провайдеры не настроены.';
    return {
      reply:modelLine + '\nАктивны: ' + (active.join(', ') || 'нет') + '.\nПервый маршрут: ' + (s.routes[0] ? s.routes[0].provider : 'не задан') + '.\nПрокси: ' + (s.proxy.configured ? (s.proxy.url + (s.proxy.country ? ', ' + s.proxy.country : '')) : 'не задан') + '.\nTokens for Good: ' + (s.tfg.running ? 'запущен' : 'остановлен') + (s.tfg.last ? '. ' + s.tfg.last : ''),
      state:s
    };
  }
  if (name === 'set_provider') {
    const id = String(action.id || '');
    if (!PROVIDER_IDS.includes(id)) return {reply:'Неизвестный провайдер: ' + id, error:true};
    if (action.clear === true) {
      patchProvider(env, id, {clear:true});
      saveOrderFile();
      return {reply:'Настройки ' + id + ' удалены.', state:assistantState(env)};
    }
    const patch = {};
    if (typeof action.key === 'string') patch.key = action.key.trim();
    if (typeof action.model === 'string') patch.model = action.model.trim();
    if (typeof action.url === 'string' && action.url.trim()) {
      try { patch.url = await assertPublicHttpUrl(chatUrl(action.url.trim())); }
      catch (e) { return {reply:maskedError(e), error:true}; }
    }
    if ((id === 'llm7' || id === 'kilo') && action.key === '') patch.enable = true;
    if (!Object.keys(patch).length) return {reply:'Нечего сохранять: укажи ключ, модель или URL.', error:true};
    if (!patchProvider(env, id, patch)) return {reply:'Не удалось сохранить настройки ' + id + '.', error:true};
    saveOrderFile();
    return {reply:'Настройки ' + id + ' сохранены.', state:assistantState(env)};
  }
  if (name === 'set_order') {
    if (!Array.isArray(action.order)) return {reply:'Нужен список провайдеров.', error:true};
    const order = applyOrder(action.order);
    if (!order.length) return {reply:'Не удалось изменить порядок.', error:true};
    writeOrderFile(order, true);
    saveOrderFile();
    return {reply:'Порядок сохранён: ' + order.slice(0, 6).join(' → ') + (order.length > 6 ? '…' : ''), state:assistantState(env)};
  }
  if (name === 'set_routes') {
    if (!Array.isArray(action.routes)) return {reply:'Нужны маршруты.', error:true};
    const seen = new Set();
    for (const r of action.routes) {
      if (!r || !ROUTE_IDS.includes(r.id) || !PROVIDER_IDS.includes(r.provider) || seen.has(r.id)) return {reply:'Некорректные маршруты.', error:true};
      seen.add(r.id);
    }
    routeSettings = normalizeRouteSettings(action.routes);
    saveOrderFile();
    return {reply:'Маршруты сохранены.', state:assistantState(env)};
  }
  if (name === 'check_providers') {
    const ones = slotsOf(env);
    const unique = PROVIDER_IDS.filter(id => ones[id] && ones[id].u && (ones[id].keys.length || ones[id].ann));
    const lines = await Promise.all(unique.slice(0, 12).map(async id => {
      const p = ones[id];
      const listed = await fetchModels(env, id, request, 10000);
      const model = modelOf(env, id);
      let status;
      try {
        const started = Date.now();
        await completeTarget({name:p.n, url:p.u, key:p.keys[0], model, hdr:p.hdr}, [{role:'user', content:'Ответь одним словом: ok'}], request, 16, 12000);
        status = 'работает, ' + (Date.now() - started) + ' мс';
      } catch (e) { status = 'ошибка: ' + maskedError(e); }
      return p.n + ': ' + status + '; модели: ' + (listed.models.length ? listed.models.slice(0, 5).join(', ') : (listed.error || 'нет'));
    }));
    return {reply:lines.join('\n') || 'Нет активных провайдеров.', state:assistantState(env)};
  }
  if (name === 'set_proxy') {
    const raw = String(action.url || '').trim();
    const country = safeCountry(action.country);
    if (action.country && !country) return {reply:'Страна задаётся двумя буквами: US, DE, RU.', error:true};
    if (action.ask === true) {
      const example = 'http://логин-{country}:пароль@host:port';
      const have = !!currentProxyUrl();
      return {reply:'Для смены страны пришли один адрес прокси вида ' + example + ' и страну (US, DE, RU…) — я сразу применю. Придумать адрес не могу: это чужой сервис. Порядок, ключи, модели и Tokens for Good работают без прокси.' + (have ? ' Текущий адрес уже есть.' : ''), state:assistantState(env)};
    }
    if (!raw && action.country) {
      const currentUrl = currentProxyUrl();
      if (!currentUrl) return {reply:'Прокси пока не задан. Пришли один адрес вида http://логин-{country}:пароль@host:port и страну — применю сразу.', state:assistantState(env)};
      if (!currentUrl.includes('{country}') && !currentUrl.includes('{COUNTRY}')) {
        return {reply:'Этот прокси без переменной {country}: для смены страны пришли новый URL с {country}.', error:true};
      }
      proxySettings.url = currentUrl;
      proxySettings.country = country;
      proxyAgents.clear();
      saveOrderFile();
      return {reply:'Страна изменена: ' + (proxySettings.country || 'не задана'), state:assistantState(env)};
    }
    if (!raw) return {reply:'Пришли адрес HTTP(S)-прокси. Если страна подставляется в логин, используй {country}.'};
    const url = validProxyUrl(raw);
    if (!url) return {reply:'Нужен корректный HTTP(S)-прокси, например http://логин-{country}:пароль@host:port', error:true};
    if ((url.includes('{country}') || url.includes('{COUNTRY}')) && !country) {
      return {reply:'Для этого прокси нужна страна: US, DE, RU и т.п.'};
    }
    proxySettings = {url, country};
    proxyAgents.clear();
    saveOrderFile();
    return {reply:'Прокси сохранён' + (proxySettings.country ? ', страна ' + proxySettings.country : '') + '. Проверю выход.', state:assistantState(env)};
  }
  if (name === 'clear_proxy') {
    proxySettings = {url:'', country:''};
    proxyAgents.clear();
    saveOrderFile();
    return {reply:'Прокси отключён.', state:assistantState(env)};
  }
  if (name === 'check_proxy') {
    try {
      const r = await proxiedFetch('https://ipwho.is/', {headers:{accept:'application/json'}, redirect:'error', signal:AbortSignal.timeout(25000)});
      const data = await r.json();
      if (!r.ok || data.success === false) throw Error(data.message || ('HTTP ' + r.status));
      return {reply:'Выход через ' + (data.country || 'неизвестную страну') + ' (' + (data.country_code || '?') + '), IP ' + (data.ip || '?') + '.', state:assistantState(env)};
    } catch (e) { return {reply:'Прокси не работает: ' + maskedError(e), error:true, state:assistantState(env)}; }
  }
  if (name === 'tfg_status') {
    const s = publicTfgState();
    return {reply:'Tokens for Good: ' + (s.configured ? 'ключ задан' : 'ключ не задан') + ', ' + (s.running ? 'запущен каждые ' + s.scheduleMinutes + ' мин' : 'остановлен') + (s.last ? '. ' + s.last : ''), state:assistantState(env)};
  }
  if (name === 'tfg_key') {
    const key = String(action.key || '').trim();
    if (!key || key.length > 512 || /[\r\n]/.test(key)) return {reply:'Нужен корректный ключ Tokens for Good.', error:true};
    tfgSettings.key = key;
    saveOrderFile();
    return {reply:'Ключ Tokens for Good сохранён.', state:assistantState(env)};
  }
  if (name === 'tfg_start') {
    if (!tfgSettings.key) return {reply:'Сначала пришли ключ Tokens for Good с tokensforgood.ai/contribute.'};
    const minutes = Math.max(5, Math.min(1440, Number(action.intervalMinutes) || 30));
    tfgSettings.running = true;
    tfgSettings.scheduleMinutes = minutes;
    saveOrderFile();
    syncTfgTimer(env, request);
    runTfgOnce(env, request).catch(() => {});
    return {reply:'Tokens for Good запущен. Проверка каждые ' + minutes + ' мин; первый запуск уже пошёл.', state:assistantState(env)};
  }
  if (name === 'tfg_stop') {
    tfgSettings.running = false;
    tfgSettings.scheduleMinutes = 0;
    saveOrderFile();
    syncTfgTimer(env, request);
    return {reply:'Tokens for Good остановлен.', state:assistantState(env)};
  }
  if (name === 'tfg_run_now') {
    if (!tfgSettings.key) return {reply:'Сначала пришли ключ Tokens for Good.'};
    runTfgOnce(env, request).catch(() => {});
    return {reply:'Запустил одну проверку Tokens for Good. Статус появится через минуту.', state:assistantState(env)};
  }
  return {reply:'Неизвестное действие. Напиши «помощь» или опиши задачу.', error:true};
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
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Agent7XP — помощник</title>
<style>
:root{--ink:#17212b;--paper:#f4f1e8;--line:#ddd6c8;--muted:#66717c;--accent:#b83918;--green:#1f6b4a}
*{box-sizing:border-box}
body{margin:0;background:var(--paper);color:var(--ink);font:15px/1.45 "Segoe UI",Arial,sans-serif}
main{max-width:760px;height:100vh;height:100dvh;margin:auto;padding:20px;display:flex;flex-direction:column;gap:12px}
header{display:flex;align-items:baseline;justify-content:space-between;gap:16px;border-bottom:1px solid var(--line);padding-bottom:12px}
h1{font-size:20px;margin:0;white-space:nowrap}
#status{font-size:12px;color:var(--muted);text-align:right;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
#status.error{color:#a3332a}
#chat{flex:1;min-height:0;overflow-y:auto;display:flex;flex-direction:column;gap:10px;padding:4px 0}
.message{max-width:85%;padding:10px 13px;border-radius:14px;white-space:pre-wrap;overflow-wrap:anywhere}
.message.user{align-self:flex-end;background:var(--accent);color:#fff;border-bottom-right-radius:4px}
.message.assistant{align-self:flex-start;background:#fff;border:1px solid var(--line);border-bottom-left-radius:4px}
.message.error{align-self:stretch;max-width:none;background:transparent;color:#a3332a;border:0;padding:0;font-size:13px}
#hints{display:flex;gap:7px;flex-wrap:wrap}
#hints button{padding:7px 10px;background:transparent;color:var(--ink);border:1px solid var(--line);font-weight:400}
#composer{display:flex;gap:8px;align-items:flex-end}
textarea{flex:1;min-height:44px;max-height:160px;resize:none;padding:11px 12px;border:1px solid var(--line);border-radius:12px;background:#fff;color:var(--ink);font:inherit}
button{border:0;border-radius:10px;padding:11px 15px;background:var(--accent);color:#fff;font:600 14px inherit;cursor:pointer}
button:disabled{opacity:.55;cursor:default}
@media(max-width:600px){main{padding:14px}header{display:block}h1{margin-bottom:5px}#status{text-align:left;white-space:normal}.message{max-width:94%}}
</style>
</head>
<body>
<main>
<header>
<h1>Agent7XP — помощник</h1>
<div id="status" role="status">Загрузка…</div>
</header>
<div id="chat" role="log" aria-live="polite" aria-label="Сообщения"></div>
<div id="hints">
<button type="button" data-prompt="Проверь провайдеров">Проверь провайдеров</button>
<button type="button" data-prompt="Настрой доступ по странам">Настрой доступ по странам</button>
<button type="button" data-prompt="Запусти Tokens for Good">Запусти Tokens for Good</button>
<button type="button" data-prompt="Покажи статус">Покажи статус</button>
</div>
<form id="composer">
<textarea id="input" rows="1" aria-label="Сообщение" placeholder="Сообщение"></textarea>
<button id="send" type="submit">Отправить</button>
</form>
</main>
<script>
const token = new URLSearchParams(location.search).get('token') || '';
const api = path => path + (token ? (path.includes('?') ? '&' : '?') + 'token=' + encodeURIComponent(token) : '');
const chat = document.getElementById('chat');
const input = document.getElementById('input');
const send = document.getElementById('send');
const status = document.getElementById('status');
const messages = [];
const names = {geo:'По странам',agent7xp:'Agent7XP',tfg:'Tokens for Good'};
let busy = false;

function addMessage(role, text){
  const el = document.createElement('div');
  el.className = 'message ' + role;
  el.textContent = text;
  chat.appendChild(el);
  chat.scrollTop = chat.scrollHeight;
}

function showError(text){
  status.classList.add('error');
  addMessage('error', text);
}

function errorText(error){
  return error && error.message ? error.message : 'Не удалось выполнить запрос.';
}

function renderState(state){
  const providers = Array.isArray(state.providers) ? state.providers : [];
  const routes = Array.isArray(state.routes) ? state.routes : [];
  const byId = id => providers.find(p => p.id === id);
  const chain = routes.map(route => names[route.id] || route.id).join(' → ');
  const current = routes.length ? byId(routes[0].provider) : null;
  const parts = [];
  if (chain) parts.push(chain + (current && current.model ? ' · ' + current.model : ''));
  if (state.proxy && state.proxy.configured) {
    const proxy = [state.proxy.country, state.proxy.url].filter(Boolean).join(' · ');
    parts.push('прокси' + (proxy ? ': ' + proxy : ''));
  } else if (state.proxy && state.proxy.country) {
    parts.push('страна: ' + state.proxy.country);
  }
  if (state.tfg) {
    const tfg = state.tfg.running ? 'запущен' : (state.tfg.configured ? 'настроен' : 'не настроен');
    parts.push('TFG: ' + tfg);
  }
  status.textContent = parts.join(' · ') || 'Нет данных';
  status.classList.remove('error');
}

async function request(path, options){
  const response = await fetch(api(path), options);
  const data = await response.json().catch(() => ({}));
  if (!response.ok) throw new Error(data.error?.message || data.error || ('HTTP ' + response.status));
  return data;
}

async function refreshState(){
  try {
    renderState(await request('/config.json'));
  } catch (error) {
    status.textContent = 'Состояние недоступно';
    showError('Не удалось обновить состояние: ' + errorText(error));
  }
}

async function submit(text){
  const content = text.trim();
  if (!content || busy) return;
  busy = true;
  send.disabled = true;
  input.value = '';
  input.style.height = 'auto';
  addMessage('user', content);
  messages.push({role:'user', content});
  status.textContent = 'Думаю…';
  try {
    const data = await request('/config/assistant', {
      method:'POST',
      headers:{'content-type':'application/json'},
      body:JSON.stringify({messages:messages.slice(-20)})
    });
    if (typeof data.reply !== 'string') throw new Error('Сервер вернул ответ без текста.');
    addMessage('assistant', data.reply);
    messages.push({role:'assistant', content:data.reply});
    await refreshState();
  } catch (error) {
    showError('Ошибка: ' + errorText(error));
    await refreshState();
  } finally {
    busy = false;
    send.disabled = false;
    input.focus();
  }
}

document.getElementById('composer').addEventListener('submit', event => {
  event.preventDefault();
  submit(input.value);
});

input.addEventListener('keydown', event => {
  if (event.key === 'Enter' && !event.shiftKey && !event.isComposing) {
    event.preventDefault();
    submit(input.value);
  }
});

input.addEventListener('input', () => {
  input.style.height = 'auto';
  input.style.height = Math.min(input.scrollHeight, 160) + 'px';
});

document.getElementById('hints').addEventListener('click', event => {
  const button = event.target.closest('button[data-prompt]');
  if (button) submit(button.dataset.prompt);
});

refreshState();
input.focus();
</script>
</body>
</html>`;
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
  else {
    routeSettings = []; providerSettings = {};
    proxySettings = { url:'', country:'' };
    tfgSettings = { key:'', running:false, scheduleMinutes:0, last:'', lastAt:0, lastStatus:'' };
  }
  if (!planFor(env,'agent-fast').length) throw Error('Configure at least one provider');
  const rpm = Number(env.RPM || 12);
  if (!Number.isSafeInteger(rpm) || rpm < 1) throw Error('Invalid RPM');
  if (env === process.env) syncTfgTimer(env, request);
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
      if (url.pathname === '/config/assistant') {
        if (!tokenOk(req,clients)) return fail(res,401,'Wrong Agent7XP token.');
        if (req.method !== 'POST') return fail(res,405,'Method not supported.');
        let size = 0;
        const chunks = [];
        for await (const chunk of req) {
          size += chunk.length;
          if (size > 128 * 1024) return fail(res,413,'Сообщение слишком длинное.');
          chunks.push(chunk);
        }
        let body;
        try { body = JSON.parse(Buffer.concat(chunks).toString()); } catch { return fail(res,400,'Некорректный JSON.'); }
        const messages = Array.isArray(body.messages) ? body.messages : [];
        if (!messages.length || messages.length > 30 || !messages.every(m => m && ['user','assistant'].includes(m.role) && typeof m.content === 'string' && m.content.length <= 16000)) {
          return fail(res,400,'Проверь сообщения.');
        }
        try {
          const userText = messages.findLast(m => m.role === 'user')?.content || '';
          let action = localAssistantAction(userText);
          let result;
          if (action) {
            result = await executeAssistantAction(env, request, action);
          } else {
            const answer = await completeWithChain(env, [
              {role:'system', content:ASSISTANT_SYSTEM},
              ...messages.slice(-20).map(m => ({role:m.role, content:m.content}))
            ], request, 1400);
            const parsed = parseAction(answer);
            action = parsed;
            result = parsed ? await executeAssistantAction(env, request, parsed) : {reply:assistantMenu()};
          }
           return json(res,200,{
             reply:redactSecrets(result.reply, env),
             state:result.state || assistantState(env),
             action:action && action.action || null,
             ...(result.error ? {error:true} : {})
           });
        } catch (e) {
          return json(res,200,{reply:'Не удалось выполнить: ' + redactSecrets(maskedError(e), env), state:assistantState(env), error:true});
        }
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
              if (out2.length) { writeOrderFile(out2, true); }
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
              if (nov.length) writeOrderFile(nov, true);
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
             const upstream = await providerFetch(request, target.url, {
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
