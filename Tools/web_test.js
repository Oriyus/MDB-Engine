// Runs a Lua test in the web build, in headless Edge:
//   node Tools/web_test.js <web game folder> <scene> <Scripts/test.lua> [timeout s] [extra query, e.g. "&MDB_SAVE_DIR=/persist/t"]
// Needs Node (emsdk has one: <emsdk>/node/<version>/node.exe) and puppeteer-core next to it or on NODE_PATH
// (npm install puppeteer-core), and a web game packed with the tests (Examples excludes *_test.lua: package a copy of
// the project without that "exclude", Tools/package_web.ps1). Screenshots go to the current folder as <test>_web.png.
// Serves the folder, opens it in headless Edge (GPU), runs the test script in the web Game (?MDB_TEST_SCRIPT), waits
// for "<name>: N passed, M failed" / "<name>: done", prints FAIL lines, script errors, WebGL errors and the summary.
// MDB_WEB_SECOND=Scripts/x.lua: a second browser runs that script first (the other end of a two-browser test, e.g.
// rtc_test with Scripts/Test/rtc_host.lua); its log lines show with "[2]" (errors always, all with MDB_WEB_VERBOSE).
const http = require('http'), fs = require('fs'), path = require('path');
const puppeteer = require('puppeteer-core');
const [dir, scene, script, timeoutS, extra] = process.argv.slice(2);
const name = path.basename(script, '.lua');
const types = { '.html': 'text/html', '.js': 'text/javascript', '.wasm': 'application/wasm' };
const server = http.createServer((req, res) => {
  const u = decodeURIComponent(req.url.split('?')[0]);
  const p = path.join(dir, u === '/' ? 'index.html' : u);
  fs.readFile(p, (err, data) => {
    if (err) { res.writeHead(404); res.end(); return; }
    res.writeHead(200, { 'Content-Type': types[path.extname(p)] || 'application/octet-stream' });
    res.end(data);
  });
}).listen(0, '127.0.0.1', async () => {
  const port = server.address().port;
  const launch = () => puppeteer.launch({
    executablePath: 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', headless: 'new',
    args: ['--use-angle=d3d11', '--enable-gpu', '--ignore-gpu-blocklist', '--window-size=1280,720', '--autoplay-policy=no-user-gesture-required',
      '--disable-features=WebRtcHideLocalIpsWithMdns']   // WebRTC between two local browsers: plain host candidates
      // MDB_WEB_INSECURE=1: take self-signed certificates (wss:// to a test host: net_wss_test)
      .concat(process.env.MDB_WEB_INSECURE === '1' ? ['--ignore-certificate-errors'] : []),
  });
  // a second browser (not a tab: a background tab's frames are throttled) for the other end of a test
  const second = process.env.MDB_WEB_SECOND;
  const lines2 = [];
  let browser2 = null;
  if (second) {
    browser2 = await launch();
    const p2 = await browser2.newPage();
    p2.on('console', m => lines2.push(m.text()));
    p2.on('pageerror', e => lines2.push('PAGEERROR ' + e.message));
    await p2.goto(`http://127.0.0.1:${port}/index.html?scene=${scene}&MDB_TEST_SCRIPT=${second}`);
  }
  const browser = await launch();
  const page = await browser.newPage();
  await page.setViewport({ width: 1280, height: 720 });
  const lines = [];
  page.on('console', m => lines.push(m.text()));
  page.on('pageerror', e => lines.push('PAGEERROR ' + e.message));
  const t0 = Date.now();
  await page.goto(`http://127.0.0.1:${port}/index.html?scene=${scene}&MDB_TEST_SCRIPT=${script}${extra || ''}`);
  const end = new RegExp(name + ': ([0-9]+) passed, ([0-9]+) failed|' + name + ': done');
  let result = null;
  while (!result && Date.now() - t0 < (Number(timeoutS) || 150) * 1000) {
    await new Promise(r => setTimeout(r, 250));
    for (const l of lines) { const m = l.match(end); if (m) { result = m; break; } }
  }
  const shot = path.join(process.cwd(), name + '_web.png');
  await page.screenshot({ path: shot });
  for (const l of lines)
    if (process.env.MDB_WEB_VERBOSE === '1' || (/FAIL|\[script\]|rror|WebGL:|GL_INVALID|PAGEERROR|abort/i.test(l) && !/PASS/.test(l))) console.log('  ' + l.slice(0, 260));   // MDB_WEB_VERBOSE=1: every line
  for (const l of lines2)
    if (process.env.MDB_WEB_VERBOSE === '1' || /\[script\]|PAGEERROR|abort|rtc_host/i.test(l)) console.log('  [2] ' + l.slice(0, 260));
  if (browser2) await browser2.close();
  if (!result) console.log(`${name}: TIMEOUT after ${((Date.now() - t0) / 1000).toFixed(0)} s`);
  else console.log(`${name}: ${result[0].includes('done') ? 'done' : (result[2] === '0' ? 'PASS' : 'FAIL')} ${result[0]}  (${((Date.now() - t0) / 1000).toFixed(1)} s)`);
  await browser.close();
  server.close();
});
