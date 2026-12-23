// Renders the knobs and keys to art/out: node render.js. finish.py turns them into plugin/Resources/panel.
const {chromium} = require('playwright'), fs = require('fs'), http = require('http'), path = require('path');
const types = {'.js': 'text/javascript', '.html': 'text/html'};
const server = http.createServer((q, s) => fs.readFile(path.join(__dirname, q.url), (e, d) => {
  s.writeHead(e ? 404 : 200, {'content-type': types[path.extname(q.url)] || 'text/plain'}); s.end(d);
})).listen(8124);
const PHASES = 8;  // pictures from one tooth of the grip to the next
(async () => {
  const browser = await chromium.launch({args: ['--use-gl=angle', '--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist']});
  const page = await browser.newPage();
  page.on('pageerror', e => console.log(e.message));
  await page.goto('http://localhost:8124/parts.html');
  await page.waitForFunction('window.ready');
  fs.mkdirSync(path.join(__dirname, 'out'), {recursive: true});
  const save = async (name, kind, options) => {
    const url = await page.evaluate(([k, o]) => pictures[k](o), [kind, options]);
    fs.writeFileSync(path.join(__dirname, 'out', name + '.png'), Buffer.from(url.split(',')[1], 'base64'));
  };
  const phases = process.argv[2] === 'draft' ? 1 : PHASES;
  for (let i = 0; i < phases; i++) {
    await save(`small-${i}`, 'knob', {teeth: 36, height: .72, turn: i / PHASES, size: 640});
    await save(`large-${i}`, 'knob', {teeth: 64, height: .50, turn: i / PHASES, size: 1280});
  }
  for (const state of ['up', 'down', 'lit']) await save('key-' + state, 'key', {state});
  await browser.close(); server.close();
})();
