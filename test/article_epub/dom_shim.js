// Minimal DOMParser for Node, so the test runs FilesPage.html's browser sanitizer path.
// Covers only what sanitizeHtmlToXhtml touches: tag tree, href, text, querySelectorAll by tag, remove().
const VOID = new Set(['br', 'hr', 'img', 'input', 'meta', 'link', 'wbr', 'source']);
const ENTITIES = { nbsp: ' ', amp: '&', lt: '<', gt: '>', quot: '"', '#39': "'", '#039': "'" };

function el(tag, attrs, parent) {
  return {
    nodeType: 1, tagName: tag.toUpperCase(), attrs, parent, childNodes: [],
    getAttribute(name) { return this.attrs[name] ?? null; },
    remove() { const s = this.parent.childNodes; s.splice(s.indexOf(this), 1); },
    get textContent() { return this.childNodes.map(c => c.nodeType === 3 ? c.nodeValue : c.textContent).join(''); }
  };
}

globalThis.DOMParser = class {
  parseFromString(raw) {
    const body = el('body', {}, null);
    let cur = body;
    const tokenRe = /<!--[\s\S]*?-->|<(\/?)([a-zA-Z][a-zA-Z0-9]*)([^>]*)>|([^<]+)/g;
    let m;
    while ((m = tokenRe.exec(raw)) !== null) {
      if (m[4] !== undefined) {
        const text = m[4].replace(/&(nbsp|amp|lt|gt|quot|#0?39);/gi, (_, e) => ENTITIES[e.toLowerCase()]);
        cur.childNodes.push({ nodeType: 3, nodeValue: text });
      } else if (m[2] === undefined) {
        continue;  // comment
      } else if (m[1] === '/') {
        const tag = m[2].toUpperCase();
        for (let n = cur; n !== body; n = n.parent) {
          if (n.tagName === tag) { cur = n.parent; break; }
        }
      } else {
        const attrs = {};
        for (const a of m[3].matchAll(/([a-zA-Z-]+)\s*=\s*(?:"([^"]*)"|'([^']*)')/g)) attrs[a[1].toLowerCase()] = a[2] ?? a[3];
        const node = el(m[2].toLowerCase(), attrs, cur);
        cur.childNodes.push(node);
        if (!VOID.has(m[2].toLowerCase())) cur = node;
      }
    }
    return {
      body,
      querySelectorAll(selector) {
        const tags = new Set(selector.split(',').map(t => t.trim().toUpperCase()));
        const found = [];
        (function walk(n) { for (const c of n.childNodes) if (c.nodeType === 1) { if (tags.has(c.tagName)) found.push(c); walk(c); } })(body);
        return found;
      }
    };
  }
};
