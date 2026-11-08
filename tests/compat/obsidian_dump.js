// Open a vault in a real Obsidian and write its metadata cache as JSON.
//
//   node obsidian_dump.js OBSIDIAN_EXE VAULT_DIR PROFILE_DIR OUT.json
//
// PROFILE_DIR is a throwaway Electron profile: the vault list and settings of
// the person's own Obsidian are not read or changed.  Only the process started
// here is stopped at the end.  Needs a Node with a global WebSocket (22+).
const { spawn, execFileSync } = require('child_process');
const fs = require('fs');
const path = require('path');

const [exe, vault, profile, out] = process.argv.slice(2);
const STABLE_POLLS = 6;
const PORT = 9347;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

const EXPR = `(() => {
  if (typeof app === 'undefined' || !app.metadataCache) return null;
  return JSON.stringify({
    name: app.vault.getName(),
    files: app.vault.getFiles().length,
    pending: app.vault.getMarkdownFiles().filter((f) => !app.metadataCache.getFileCache(f)).length,
    resolved: app.metadataCache.resolvedLinks,
    unresolved: app.metadataCache.unresolvedLinks,
    tags: app.metadataCache.getTags(),
  });
})()`;

function evaluate(wsUrl) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(wsUrl);
    const t = setTimeout(() => reject(new Error('timeout')), 5000);
    ws.onopen = () => ws.send(JSON.stringify({ id: 1, method: 'Runtime.evaluate', params: { expression: EXPR, returnByValue: true } }));
    ws.onmessage = (m) => {
      const d = JSON.parse(m.data);
      if (d.id === 1) {
        clearTimeout(t);
        ws.close();
        resolve(d.result && d.result.result ? d.result.result.value : null);
      }
    };
    ws.onerror = () => reject(new Error('websocket'));
  });
}

(async () => {
  fs.mkdirSync(profile, { recursive: true });
  fs.writeFileSync(path.join(profile, 'obsidian.json'),
    JSON.stringify({ vaults: { a1b2c3d4e5f60718: { path: vault, ts: Date.now(), open: true } } }));
  const child = spawn(exe, [`--user-data-dir=${profile}`, `--remote-debugging-port=${PORT}`], { detached: false, stdio: 'ignore' });
  let result = null, last = null, stable = 0;
  try {
    for (let i = 0; i < 180 && !result; i++) {
      await sleep(1000);
      let targets;
      try {
        targets = await (await fetch(`http://127.0.0.1:${PORT}/json`)).json();
      } catch (e) { continue; }
      const page = targets.find((t) => t.type === 'page' && !t.url.startsWith('devtools'));
      if (!page) continue;
      let v = null;
      try { v = await evaluate(page.webSocketDebuggerUrl); } catch (e) { continue; }
      if (!v) continue;
      const d = JSON.parse(v);
      // the cache is done when it has stopped changing for a few seconds
      if (v === last && d.files > 0 && d.pending === 0) stable++; else stable = 0;
      last = v;
      if (stable >= STABLE_POLLS) result = v;
      if (i % 10 === 0) console.log(`waiting: ${d.name}, ${d.files} files, ${Object.keys(d.resolved).length} notes in the cache`);
    }
  } finally {
    try { execFileSync('taskkill', ['/PID', String(child.pid), '/T', '/F'], { stdio: 'ignore' }); } catch (e) {}
  }
  if (!result) { console.error('Obsidian did not produce a stable cache'); process.exit(1); }
  fs.writeFileSync(out, result);
  console.log('wrote', out);
})();
