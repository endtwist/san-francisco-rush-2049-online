// web/test/pack_store.mjs -- a pack in a test page's own store, as the page's "Choose folder…" keeps it (web/shell/shell.js): the
// IndexedDB database rush2049-texture-pack, version 2, store "files", one entry per file by its path in the pack.
//
//   const files = packFiles(dir);           // every file of DIR/textures/ and DIR/models/ and the .json / .txt files at DIR's top
//   await storePack(page, url, files);      // on the page's origin, before the run's own page load
import fs from 'node:fs';
import path from 'node:path';

export function packFiles(dir) {
  const walk = (folder, prefix) => {
    const out = [];
    for (const e of fs.readdirSync(folder, { withFileTypes: true })) {
      const rel = prefix ? prefix + '/' + e.name : e.name;
      if (e.isDirectory()) { if (prefix || e.name === 'textures' || e.name === 'models') out.push(...walk(path.join(folder, e.name), rel)); }
      else if (prefix || /\.(json|txt)$/i.test(e.name)) out.push(rel);
    }
    return out;
  };
  return walk(dir, '').map((f) => [f, fs.readFileSync(path.join(dir, f)).toString('base64')]);
}

export async function storePack(page, url, files) {
  await page.goto(url + (url.includes('?') ? '&' : '?') + 'RUSH_PACK=0');
  // in batches of about 8 MB of base64 (one evaluate with a whole pack, ~120 MB with models/trees, takes the page down)
  const batches = [[]];
  let size = 0;
  for (const entry of files) {
    if (size > 8e6) { batches.push([]); size = 0; }
    batches[batches.length - 1].push(entry);
    size += entry[1].length;
  }
  for (const [index, entries] of batches.entries()) {
    await page.evaluate(({ entries, clear }) => new Promise((resolve, reject) => {
      const req = indexedDB.open('rush2049-texture-pack', 2);
      req.onupgradeneeded = () => { if (!req.result.objectStoreNames.contains('files')) req.result.createObjectStore('files'); };
      req.onsuccess = () => {
        const tx = req.result.transaction('files', 'readwrite');
        const store = tx.objectStore('files');
        if (clear) store.clear();
        for (const [name, b64] of entries) store.put(Uint8Array.from(atob(b64), (c) => c.charCodeAt(0)).buffer, name);
        tx.oncomplete = () => { req.result.close(); resolve(); };
        tx.onerror = () => reject(tx.error);
      };
      req.onerror = () => reject(req.error);
    }), { entries, clear: index === 0 });
  }
}
