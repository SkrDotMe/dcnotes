// Do renames in a real Obsidian, letting it update the links.
//
//   node obsidian_rename.js OBSIDIAN_EXE VAULT_DIR PROFILE_DIR FROM TO [FROM TO ...]
//
// PROFILE_DIR is a throwaway profile, as in obsidian_dump.js.
const { spawn, execFileSync } = require('child_process');
const fs = require('fs');
const path = require('path');

const [exe, vault, profile, ...pairs] = process.argv.slice(2);
const PORT = 9348;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function evaluate(wsUrl, expression) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(wsUrl);
    const t = setTimeout(() => reject(new Error('timeout')), 60000);
    ws.onopen = () => ws.send(JSON.stringify({ id: 1, method: 'Runtime.evaluate', params: { expression, returnByValue: true, awaitPromise: true } }));
    ws.onmessage = (m) => {
      const d = JSON.parse(m.data);
      if (d.id === 1) { clearTimeout(t); ws.close(); resolve(d.result && d.result.result ? d.result.result.value : null); }
    };
    ws.onerror = () => reject(new Error('websocket'));
  });
}

const READY = `(() => {
  if (typeof app === 'undefined' || !app.metadataCache || !app.vault.getFiles().length) return -1;
  return app.vault.getMarkdownFiles().filter((f) => !app.metadataCache.getFileCache(f)).length;
})()`;

(async () => {
  fs.mkdirSync(profile, { recursive: true });
  fs.writeFileSync(path.join(profile, 'obsidian.json'),
    JSON.stringify({ vaults: { a1b2c3d4e5f60719: { path: vault, ts: Date.now(), open: true } } }));
  // without this Obsidian stops to ask whether to update the links
  fs.mkdirSync(path.join(vault, '.obsidian'), { recursive: true });
  fs.writeFileSync(path.join(vault, '.obsidian', 'app.json'), JSON.stringify({ alwaysUpdateLinks: true }));
  const child = spawn(exe, [`--user-data-dir=${profile}`, `--remote-debugging-port=${PORT}`], { stdio: 'ignore' });
  let ok = false;
  try {
    let page = null, stable = 0;
    for (let i = 0; i < 180 && stable < 6; i++) {
      await sleep(1000);
      try {
        const targets = await (await fetch(`http://127.0.0.1:${PORT}/json`)).json();
        page = targets.find((t) => t.type === 'page' && !t.url.startsWith('devtools'));
        if (!page) continue;
        const v = await evaluate(page.webSocketDebuggerUrl, READY);
        stable = v === 0 ? stable + 1 : 0;
      } catch (e) { stable = 0; }
    }
    if (stable < 6) throw new Error('Obsidian did not become ready');
    for (let i = 0; i < pairs.length; i += 2) {
      const from = JSON.stringify(pairs[i]), to = JSON.stringify(pairs[i + 1]);
      const r = await evaluate(page.webSocketDebuggerUrl, `(async () => {
        const f = app.vault.getAbstractFileByPath(${from});
        if (!f) return 'missing ' + ${from};
        const dir = ${to}.split('/').slice(0, -1).join('/');
        if (dir && !app.vault.getAbstractFileByPath(dir)) await app.vault.createFolder(dir);
        await app.fileManager.renameFile(f, ${to});
        return 'ok';
      })()`);
      console.log(pairs[i], '->', pairs[i + 1], r);
      await sleep(3000);
    }
    await sleep(3000);
    ok = true;
  } finally {
    try { execFileSync('taskkill', ['/PID', String(child.pid), '/T', '/F'], { stdio: 'ignore' }); } catch (e) {}
  }
  process.exit(ok ? 0 : 1);
})();
