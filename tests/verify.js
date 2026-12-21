// Compares the C engine's recorded requests with what the real Node libraries send.
const NM = '/home/claude/plugapp/node_modules/';
const B = require('path').join(__dirname, '..', 'build') + '/';   // this checkout's own test output
const fs = require('fs'), https = require('https'), crypto = require('crypto');
const querystring = require('querystring');
const cookieTools = require(NM + 'cookie');
const AR = require(NM + 'alexa-remote2');
const reqs = JSON.parse(fs.readFileSync(B + 'requests.json', 'utf8')).filter(r => r.path);
let fails = 0;
const ok = (c, msg) => { if (!c) { fails++; console.log('FAIL:', msg); } else console.log('ok  :', msg); };
const eq = (a, b, msg) => { if (a !== b) { fails++; console.log('FAIL:', msg, '\n  got     :', a, '\n  expected:', b); } else console.log('ok  :', msg); };

// --- alexa-cookie2 addCookies() copied from the library source ---
function addCookies(Cookie, headers) {
  if (!headers || !headers['set-cookie']) return Cookie;
  const cookies = cookieTools.parse(Cookie || '');
  for (let cookie of headers['set-cookie']) {
    cookie = cookie.match(/^([^=]+)=([^;]+);.*/);
    if (cookie && cookie.length === 3) { if (cookie[1] === 'ap-fid' && cookie[2] === '""') continue; cookies[cookie[1]] = cookie[2]; }
  }
  Cookie = ''; for (const name of Object.keys(cookies)) Cookie += `${name}=${cookies[name]}; `;
  return Cookie.replace(/[; ]*$/, '');
}

// 1. cookie exchange request body + headers (alexa-cookie2 getLocalCookies)
const ex = reqs.find(r => r.path === '/ap/exchangetoken/cookies');
const exchangeParams = { 'di.os.name': 'iOS', 'app_version': '2.2.651540.0', 'domain': '.amazon.com', 'source_token': 'Atnr|old+refresh/token==',
  'requested_token_type': 'auth_cookies', 'source_token_type': 'refresh_token', 'di.hw.version': 'iPhone', 'di.sdk.version': '6.12.4',
  'app_name': 'ioBroker Alexa2', 'di.os.version': '16.6' };
eq(ex.body, querystring.stringify(exchangeParams, null, null, { encodeURIComponent }), 'exchange body identical to alexa-cookie2');
eq(ex.host, 'www.amazon.com', 'exchange host');
const exH = { 'User-Agent': 'AmazonWebView/Amazon Alexa/2.2.651540.0/iOS/18.3.1/iPhone', 'Accept-Language': 'en-US', 'Accept-Charset': 'utf-8',
  'Content-Type': 'application/x-www-form-urlencoded', 'Accept': '*/*', 'x-amzn-identity-auth-domain': 'api.amazon.com' };
eq(JSON.stringify(ex.headers), JSON.stringify(exH), 'exchange headers (minus empty Cookie and Connection)');

// 2. resulting cookie, computed the library's way
let Cookie = addCookies('', { 'set-cookie': ['session-id-time=2082787201l; Domain=.amazon.com; Expires=Tue, 01-Jan-2036 08:00:01 GMT; Path=/'] });
const cookies = cookieTools.parse(Cookie);
[{ Name: 'session-id', Value: 'NEWSID' }, { Name: 'at-main', Value: 'Atza|NEWAT' }, { Name: 'ubid-main', Value: 'UB%2FX' }].forEach(c => cookies[c.Name] = c.Value);
let local = ''; for (const n of Object.keys(cookies)) local += `${n}=${cookies[n]}; `; local = local.replace(/[; ]*$/, '');
const afterCsrf = addCookies(local, { 'set-cookie': ['csrf=777; Domain=.amazon.com; Path=/'] });
const cs = reqs.find(r => r.path === '/api/customer-status' && r.headers.csrf === '777');
eq(cs.headers.Cookie, afterCsrf, 'cookie after refresh identical to alexa-cookie2 result');
const csrfReq = reqs.find(r => r.path === '/api/language');
eq(JSON.stringify(csrfReq.headers), JSON.stringify({ DNT: '1', 'User-Agent': 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/103.0.0.0 Safari/537.36',
  Referer: 'https://alexa.amazon.com/spa/index.html', Accept: '*/*', Origin: 'https://alexa.amazon.com', Cookie: local }), 'csrf request headers (library also sends Connection: keep-alive)');

// 3. API requests: capture the real library's request options through https.request
const captured = [];
https.request = (opts) => { captured.push(opts); const fake = { on() { return fake; }, write() {}, end() {}, setTimeout() {}, destroy() {} }; return fake; };
const a = new AR();
a._options = { amazonPage: 'amazon.com', acceptLanguage: 'en-US', apiUserAgentPostfix: 'AlexaRemote/9.0.0' };
a.baseUrl = 'na-api-alexa.amazon.com'; a.cookie = cs.headers.Cookie; a.csrf = '777'; a.lastAuthCheck = Date.now();
const dev = { serialNumber: 'G0AETROPHY', deviceType: 'A4ZXE0RM7LQ7A', deviceOwnerCustomerId: 'A23Y60CW3B5VIM', accountName: 'AE Trophy Alexa', deviceFamily: 'ECHO', online: true };
a.serialNumbers = { G0AETROPHY: dev }; a.names = {}; a.friendlyNames = {};
const libBodies = [];
const origCall = a.httpsGetCall.bind(a);
a.httpsGetCall = (path, cb, flags) => { libBodies.push(flags && flags.data); return origCall(path, cb, flags); };
a.sendSequenceCommand('G0AETROPHY', 'textCommand', 'turn on Fan', () => {});
a.httpsGetCall('/api/customer-status', () => {});
const libPrev = captured[0], libStatus = captured[1];
const ours = reqs.filter(r => r.path === '/api/behaviors/preview')[0];
eq(ours.body, libBodies[0], 'voice command body identical to alexa-remote2 (turn on Fan via AE Trophy Alexa)');
eq(ours.host, libPrev.host, 'voice command host'); eq(ours.method, libPrev.method, 'voice command method');
const strip = h => { const o = Object.assign({}, h); delete o['Accept-Encoding']; return o; };
eq(JSON.stringify(ours.headers), JSON.stringify(strip(libPrev.headers)), 'voice command headers (gzip is added by Windows itself)');
const ourStatus = reqs.filter(r => r.path === '/api/customer-status').pop();
const libS = strip(libStatus.headers); libS.Cookie = ourStatus.headers.Cookie; libS.csrf = ourStatus.headers.csrf;
eq(JSON.stringify(ourStatus.headers), JSON.stringify(libS), 'GET headers (no Content-Type, like the library)');

// 4. device list query only asks for fields the library's query asks for
const libQ = JSON.parse(captured.length ? (a.getSmarthomeDevicesV2(() => {}), JSON.parse(JSON.stringify(libBodies[libBodies.length - 1])) || '{}') : '{}');
const lq = JSON.parse(libBodies[libBodies.length - 1]).query;
const oq = JSON.parse(reqs.find(r => r.body && r.body.includes('query Endpoints')).body).query;
const words = s => s.replace(/[{}]/g, ' ').split(/\s+/).filter(Boolean);
const missing = words(oq).filter(w => !words(lq).includes(w));
ok(missing.length === 0, 'device list query uses only fields from alexa-remote2\'s own query' + (missing.length ? ' (extra: ' + missing + ')' : ''));

// 5. status query is exactly the Node version's (server.js) that worked: "gql states Power power=4"
const st = JSON.parse(reqs.find(r => r.body && r.body.includes('PlugStates')).body).query;
const ids = ['amzn1.alexa.endpoint.bulb', 'amzn1.alexa.endpoint.exhaust', 'amzn1.alexa.endpoint.fan', 'amzn1.alexa.endpoint.press'];
const exp = 'query PlugStates { ' + ids.map((id, k) => 'e' + k + ': endpoint(id: ' + JSON.stringify(id) +
  ') { features { name properties { name __typename ... on Power { powerStateValue } ... on Reachability { reachabilityStatusValue } } } }').join(' ') + ' }';
eq(st, exp, 'status query identical to the working Node version');

// 6. sign-in URL and registration
const url = fs.readFileSync(B + 'login_url.txt', 'utf8');
const reg = reqs.find(r => r.path === '/auth/register');
const rb = JSON.parse(reg.body);
const deviceId = rb.auth_data.client_id, verifier = rb.auth_data.code_verifier;
const b64u = b => b.toString('base64').replace(/\+/g, '-').replace(/\//g, '_').replace(/=/g, '');
const challenge = b64u(crypto.createHash('sha256').update(verifier).digest());
const _o = { baseAmazonPage: 'amazon.com', baseAmazonPageHandle: '', amazonPageProxyLanguage: 'en_US' };
const expUrl = `https://www.${_o.baseAmazonPage}/ap/signin?openid.return_to=https%3A%2F%2Fwww.${_o.baseAmazonPage}%2Fap%2Fmaplanding&openid.assoc_handle=amzn_dp_project_dee_ios${_o.baseAmazonPageHandle}&openid.identity=http%3A%2F%2Fspecs.openid.net%2Fauth%2F2.0%2Fidentifier_select&pageId=amzn_dp_project_dee_ios${_o.baseAmazonPageHandle}&accountStatusPolicy=P1&openid.claimed_id=http%3A%2F%2Fspecs.openid.net%2Fauth%2F2.0%2Fidentifier_select&openid.mode=checkid_setup&openid.ns.oa2=http%3A%2F%2Fwww.${_o.baseAmazonPage}%2Fap%2Fext%2Foauth%2F2&openid.oa2.client_id=device%3A${deviceId}&openid.ns.pape=http%3A%2F%2Fspecs.openid.net%2Fextensions%2Fpape%2F1.0&openid.oa2.response_type=code&openid.ns=http%3A%2F%2Fspecs.openid.net%2Fauth%2F2.0&openid.pape.max_auth_age=0&openid.oa2.scope=device_auth_access&openid.oa2.code_challenge_method=S256&openid.oa2.code_challenge=${challenge}&language=${_o.amazonPageProxyLanguage}`;
eq(url, expUrl, 'sign-in address identical to alexa-cookie2 buildInitialUrl (incl. SHA-256 code challenge)');
ok(/^([0-9a-f]{2}){32}23413249564c5635564d32573831$/.test(deviceId) && /^[0-9A-F]{32}$/.test(Buffer.from(deviceId.slice(0, 64), 'hex').toString()), 'device id has the library\'s format');
ok(/^[A-Za-z0-9_-]{43}$/.test(verifier), 'code verifier is 32 random bytes, base64url');
const serial = rb.registration_data.device_serial;
const registerData = {
  'requested_extensions': ['device_info', 'customer_info'], 'cookies': { 'website_cookies': [], 'domain': '.amazon.com' },
  'registration_data': { 'domain': 'Device', 'app_version': '2.2.651540.0', 'device_type': 'A2IVLV5VM2W81', 'device_name': '%FIRST_NAME%\u0027s%DUPE_STRATEGY_1ST%' + 'Plug Control',
    'os_version': '18.3.1', 'device_serial': serial, 'device_model': 'iPhone', 'app_name': 'Plug Control', 'software_version': '1' },
  'auth_data': { 'client_id': deviceId, 'authorization_code': 'ANabcDEF123', 'code_verifier': verifier, 'code_algorithm': 'SHA-256', 'client_domain': 'DeviceLegacy' },
  'user_context_map': { 'frc': undefined }, 'requested_token_type': ['bearer', 'mac_dms', 'website_cookies'] };
eq(reg.body, JSON.stringify(registerData), 'registration body identical to alexa-cookie2 (no browser cookies)');
eq(JSON.stringify(reg.headers), JSON.stringify({ 'User-Agent': 'AmazonWebView/Amazon Alexa/2.2.651540.0/iOS/18.3.1/iPhone', 'Accept-Language': 'en-US', 'Accept-Charset': 'utf-8',
  'Content-Type': 'application/json', 'Accept': 'application/json', 'x-amzn-identity-auth-domain': 'api.amazon.com' }), 'registration headers');
let lc = addCookies('', { 'set-cookie': ['frc=REGFRC; Path=/'] });
lc = addCookies(lc, { 'set-cookie': ['session-id=REGSID;', 'x-main="Q@W";'] });
console.log('      library loginCookie would be:', lc);

// 7. cookie parsing edge cases: C vs npm cookie
const { execFileSync } = require('child_process');
const cases = ['a=1; b=2', ' a = "q" ; b=%41%42 ;c=%E0%A4%A', 'x=1;y', 'k=v;;=e; z=%zz', 'dup=1; dup=2', 'u=%C3%A9t%C3%A9', 'a="";b="x"'];
const sets = [['n=v;'], ['n=;'], ['ap-fid="";'], ['m=1'], ['q=a=b; Path=/'], ['dup=3; x'], ['=x;']];
for (let i = 0; i < cases.length; i++) {
  const expected = addCookies(cases[i], { 'set-cookie': sets[i] });
  const got = execFileSync(B + 'cookietest', [cases[i], ...sets[i]]).toString();
  eq(got, expected, 'cookie parsing: ' + JSON.stringify(cases[i]) + ' + ' + JSON.stringify(sets[i]));
}
// 8. volume command body identical to alexa-remote2 sendSequenceCommand(echo, 'volume', 55)
{
  libBodies.length = 0;
  a.sendSequenceCommand('G0AETROPHY', 'volume', 55, () => {});
  eq(fs.readFileSync(B + 'volume_body.txt', 'utf8'), libBodies[0], 'volume command body identical to alexa-remote2 (55 on AE Trophy Alexa)');
}
// 8b. linked sliders: one request for several Echos, identical to alexa-remote2 sendMultiSequenceCommand(..., 'ParallelNode')
{
  libBodies.length = 0;
  const f0 = a.find, one = a.find('G0AETROPHY');
  const two = Object.assign({}, one, { serialNumber: 'G090ROBERT', deviceType: 'A32DOYMUN6DTXA', deviceOwnerCustomerId: 'CUST' });
  a.find = s => (s === 'G090ROBERT' ? two : one);
  a.sendMultiSequenceCommand('G0AETROPHY', [{ command: 'volume', value: 40, device: 'G0AETROPHY' }, { command: 'volume', value: 70, device: 'G090ROBERT' }], 'ParallelNode', () => {});
  a.find = f0;
  const norm = t => { const o = JSON.parse(t), q = JSON.parse(o.sequenceJson); q.startNode.nodesToExecute.sort((x, y) => x.operationPayload.value - y.operationPayload.value); o.sequenceJson = JSON.stringify(q); return JSON.stringify(o); };
  eq(norm(fs.readFileSync(B + 'volume_multi.txt', 'utf8')), norm(libBodies[0]), 'joint volume request identical to alexa-remote2 sendMultiSequenceCommand(ParallelNode)');
}
// 9. player: now-playing request and play/pause/next commands identical to alexa-remote2
{
  const paths = [];
  a.httpsGetCall = (path, cb, flags) => { paths.push(path); libBodies.push(flags && flags.data); };
  a.serialNumbers.G0AETROPHY = dev; a.find = () => dev;
  a.getPlayerInfo('G0AETROPHY', () => {});
  const np = reqs.find(r => r.path.startsWith('/api/np/player?deviceSerialNumber=G0AETROPHY'));
  eq(np && np.path.replace(/&_=\d+$/, ''), paths[0].replace(/&_=[^&]*$/, ''), 'now-playing request path identical to alexa-remote2 getPlayerInfo()');
  eq(np && np.method, 'GET', 'now-playing request is a GET');
  libBodies.length = 0; paths.length = 0;
  a.sendCommand('G0AETROPHY', 'pause', null, () => {});
  const own = reqs.filter(r => r.path === paths[0]);
  const pause = own.find(r => r.body && r.body.includes('PauseCommand')), next = own.find(r => r.body && r.body.includes('NextCommand'));
  ok(!!pause, 'player command path identical to alexa-remote2 sendCommand()');
  eq(pause ? pause.body : '', libBodies[0], 'pause command body identical to alexa-remote2 sendCommand(pause)');
  libBodies.length = 0;
  a.sendCommand('G0AETROPHY', 'next', null, () => {});
  eq(next ? next.body : '', libBodies[0], 'next command body identical to alexa-remote2 sendCommand(next)');
}
console.log(fails ? `\n${fails} CHECK(S) FAILED` : '\nall comparisons with the Node libraries passed');
process.exit(fails ? 1 : 0);
