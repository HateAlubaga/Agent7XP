const fs = require('node:fs');
const f = 'provider/server.mjs';
let s = fs.readFileSync(f, 'utf8');

// 1) insert cloudru oauth helper right after 'const appliedSet = {};' block area — anchor on 'const appliedSet = {};'
const anchor = 'const appliedSet = {};';
const helper = `const appliedSet = {};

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
`;
if (!s.includes(anchor)) { console.error('ANCHOR appliedSet missing'); process.exit(1); }
s = s.split(anchor).join(helper);

// 2) schedule refresh near gateway start: anchor 'export function createGateway(env, request = fetch) {'
const cg = 'export function createGateway(env, request = fetch) {';
const cgAdd = `export function createGateway(env, request = fetch) {
  if (!cloudruTokCache.started) { cloudruTokCache.started = true; refreshCloudruToken(env).catch(() => {}); setInterval(() => refreshCloudruToken(env).catch(() => {}), 15 * 60 * 1000); console.error('[cloudru-oauth] scheduler armed (15 min refresh)'); }`;
if (!s.includes(cg)) { console.error('ANCHOR createGateway missing'); process.exit(2); }
s = s.split(cg).join(cgAdd);

// 3) on startup echo cache state: anchor 'loadOrderFile(process.env);'
const ld = 'loadOrderFile(process.env);';
const ldAdd = `console.error('[cloudru-oauth] startup key present: ' + (!!process.env.CLOUDRU_KEY) + ' dot-split: ' + ((process.env.CLOUDRU_KEY || '').split('.').length === 2));
loadOrderFile(process.env);`;
if (!s.includes(ld)) { console.error('ANCHOR loadOrderFile missing'); process.exit(3); }
s = s.split(ld).join(ldAdd);

fs.writeFileSync(f, s, 'utf8');
console.log('patched cloudru-oauth OK');