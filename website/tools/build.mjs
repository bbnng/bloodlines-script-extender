// Builds the BLSE website from the BLSE repository's README and docs. The site lives in the
// repository's website/ folder and reads ../README.md and ../docs; it writes only inside website/.
// Output: index.html, docs/**.html, 404.html and the generated assets (see .gitignore).
//
//   node tools/build.mjs [path to the BLSE repository]   (default: the folder above website/)
//
// Env: BLSE_SRC (repository path), BLSE_SOURCE_URL (where links to source files point),
//      BLSE_SITE_URL (where the site is published: share tags, canonical links, sitemap).
import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { Marked } from 'marked';
import { buildEmblem } from './emblem.mjs';

const SITE = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
// The repository this website/ folder belongs to (built on Cloudflare Pages from the public repo).
const SRC = path.resolve(process.argv[2] || process.env.BLSE_SRC || path.join(SITE, '..'));
// Links in the docs to files outside docs/ (LICENSE, include/blse_api.h, examples/) point here.
const SOURCE_URL = (process.env.BLSE_SOURCE_URL || 'https://gitlab.com/bigbannng/bloodlines-script-extender/-/blob/main').replace(/\/$/, '');
// Share previews (Discord, X, Reddit) only accept absolute image URLs.
const SITE_URL = (process.env.BLSE_SITE_URL || 'https://blse-docs.pages.dev').replace(/\/$/, '');
const SITE_NAME = 'Bloodlines Script Extender';
// Self-hosted fonts (SIL OFL), copied from the @fontsource-variable packages: no third-party request,
// and the pages keep their type when opened offline. Latin subset; site.css holds the @font-face rules.
const FONTS = [
  { pkg: '@fontsource-variable/onest', src: 'onest-latin-wght-normal.woff2', file: 'onest-latin-wght.woff2', licence: 'OFL-Onest.txt' },
  { pkg: '@fontsource-variable/jetbrains-mono', src: 'jetbrains-mono-latin-wght-normal.woff2', file: 'jetbrains-mono-latin-wght.woff2', licence: 'OFL-JetBrains-Mono.txt' },
];

// The build deletes and rewrites files in SITE: it must be a folder of its own, never the repository root.
if (path.relative(SRC, SITE) === '' || path.basename(SITE) !== 'website') {
  throw new Error(`The site folder must be the repository's website/ folder (got ${SITE}).`);
}
if (!fs.existsSync(path.join(SRC, 'README.md'))) throw new Error(`No README.md in ${SRC}`);

const read = (p) => fs.readFileSync(path.join(SRC, p), 'utf8').replace(/\r\n/g, '\n');
const version = (read('src/host_info.h').match(/runtime_version\s*=\s*"([^"]+)"/) || [])[1] || '';

// ---------------------------------------------------------------- navigation
// Labels follow the tables in docs/README.md (the public docs only).
const NAV = [
  { group: 'Overview', items: [
    ['README.md', 'Introduction'],
    ['docs/README.md', 'Documentation'],
    ['docs/features.md', 'Features'],
    ['docs/installing.md', 'Installing and troubleshooting'],
    ['docs/mod-structure.md', 'Where mod files go'],
    ['docs/start-here.md', 'Start here: your first mod'],
  ] },
  { group: 'Python mods', items: [
    ['docs/python/getting-started.md', 'Getting started'],
    ['docs/python/events.md', 'Events'],
    ['docs/python/dialogue.md', 'Dialogue'],
    ['docs/python/items.md', 'Items and inventories'],
    ['docs/python/combat.md', 'Combat, stats and Disciplines'],
    ['docs/python/world.md', 'The world'],
    ['docs/python/npc-ai.md', 'NPC AI'],
    ['docs/python/appearance.md', 'Models and appearance'],
    ['docs/python/animation.md', 'Animation'],
    ['docs/python/companions.md', 'Companions'],
    ['docs/python/data.md', 'Saved data and settings'],
    ['docs/python/interface.md', 'Text and the HUD overlay'],
    ['docs/python/screens.md', 'Screens and windows'],
    ['docs/python/input.md', 'Keys and the mouse'],
    ['docs/python/mod-folders.md', 'Mod folders'],
  ] },
  { group: 'Native plugins', items: [
    ['docs/plugins/getting-started.md', 'Getting started'],
    ['docs/plugins/events-and-filters.md', 'Events, filters and rules'],
    ['docs/plugins/world-and-data.md', 'The world and saved data'],
    ['docs/plugins/interface.md', 'Interface'],
    ['docs/plugins/drawing.md', 'Drawing with Direct3D 9'],
    ['docs/plugins/hooks-and-crashes.md', 'Hooks and crash reports'],
    ['docs/plugins/python-bridge.md', "The game's Python"],
    ['docs/plugins/conversations.md', 'Conversations'],
  ] },
];

function walk(dir) {
  return fs.readdirSync(path.join(SRC, dir), { withFileTypes: true }).flatMap((e) => {
    const p = `${dir}/${e.name}`;
    return e.isDirectory() ? walk(p) : e.name.endsWith('.md') ? [p] : [];
  });
}
const listed = new Set(NAV.flatMap((g) => g.items.map(([p]) => p)));
const firstH1 = (md) => (md.match(/^# (.+)$/m) || [])[1] || '';
const shortTitle = (t) => t.replace(/\s*[(:—-]\s*(research|working notes|implementation|design).*$/i, '').replace(/^C\d+[.:]?\s*/, '').trim();
// Pages added later land in their folder's group (titled from their first heading) until they get a label.
const extra = walk('docs').filter((p) => !listed.has(p)).sort();
for (const p of extra) {
  const name = p.startsWith('docs/python/') ? 'Python mods' : p.startsWith('docs/plugins/') ? 'Native plugins' : 'More';
  let g = NAV.find((x) => x.group === name);
  if (!g) NAV.push((g = { group: name, items: [] }));
  g.items.push([p, shortTitle(firstH1(read(p))) || path.basename(p, '.md')]);
  console.log(`unlabelled page: ${p} (in "${name}"; add it to NAV)`);
}
for (const g of NAV) for (const it of g.items) if (!fs.existsSync(path.join(SRC, it[0]))) throw new Error(`Missing ${it[0]}`);

const PAGES = NAV.flatMap((g) => g.items.map(([src, label]) => ({ src, label, group: g.group, out: outPath(src) })));

function outPath(src) {
  if (src === 'README.md') return 'index.html';
  if (src === 'docs/README.md') return 'docs/index.html';
  return src.replace(/\.md$/, '.html');
}
const rel = (from, to) => {
  const r = path.posix.relative(path.posix.dirname(from), to);
  return r === '' ? path.posix.basename(to) : r;
};

// ---------------------------------------------------------------- markdown
const esc = (s) => String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
const slugify = (s) => s.toLowerCase().replace(/<[^>]+>/g, '').replace(/&[a-z]+;|&#\d+;/g, '').replace(/[^\p{L}\p{N}\s_-]/gu, '').trim().replace(/\s/g, '-');

// A small highlighter for the languages the docs use: comments, strings and keywords only.
const KW = {
  python: 'and|as|assert|break|class|continue|def|del|elif|else|except|exec|finally|for|from|global|if|import|in|is|lambda|not|or|pass|print|raise|return|try|while|yield|None|True|False',
  c: 'auto|bool|break|case|char|const|constexpr|continue|default|do|double|else|enum|extern|float|for|goto|if|inline|int|long|nullptr|return|short|signed|sizeof|static|struct|switch|typedef|union|unsigned|void|volatile|while|true|false|NULL|class|namespace|public|private|template|typename|using|auto|uint32_t|int32_t|uint8_t|uint16_t|size_t',
};
KW.cpp = KW.c;
function highlight(text, lang) {
  const kw = KW[lang];
  if (!kw) return esc(text);
  const com = lang === 'python' ? '#[^\\n]*' : '\\/\\/[^\\n]*|\\/\\*[\\s\\S]*?\\*\\/|^\\s*#\\s*\\w+';
  const re = new RegExp(`(${com})|("(?:\\\\.|[^"\\\\\\n])*"|'(?:\\\\.|[^'\\\\\\n])*')|\\b(${kw})\\b`, 'gm');
  let out = '', last = 0, m;
  while ((m = re.exec(text))) {
    out += esc(text.slice(last, m.index));
    const cls = m[1] ? 'tok-c' : m[2] ? 'tok-s' : 'tok-k';
    out += `<span class="${cls}">${esc(m[0])}</span>`;
    last = re.lastIndex;
  }
  return out + esc(text.slice(last));
}

// ```tree blocks: folder structures, written as indented plain text so they read on GitHub too.
// One entry a line: 4 spaces per level, a name (folders end in "/"), then after two or more spaces
// an optional description ("! " in front marks a warning). "```tree Right" / "```tree Wrong"
// give a titled block; two of them in a row are shown side by side.
const ICON = {
  dir: '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M1.5 3.25c0-.41.34-.75.75-.75h3.6l1.5 1.5h6.4c.41 0 .75.34.75.75v7.75c0 .41-.34.75-.75.75H2.25a.75.75 0 0 1-.75-.75z"/></svg>',
  file: '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M3.75 1.5h5.5l3 3v9.25c0 .41-.34.75-.75.75h-7.75a.75.75 0 0 1-.75-.75V2.25c0-.41.34-.75.75-.75z"/><path class="fold" d="M9.25 1.5v3h3"/></svg>',
  chev: '<svg class="ft-chev" viewBox="0 0 16 16" aria-hidden="true"><path d="M6 4l4 4-4 4"/></svg>',
};
const KIND = { py: 'code', dll: 'code', vtm: 'code', ini: 'text', txt: 'text', dlg: 'text', vmt: 'text', log: 'text', json: 'text', zip: 'pack' };
function parseTree(text) {
  const root = { children: [] };
  const stack = [{ indent: -1, node: root }];
  for (const raw of text.split('\n')) {
    if (!raw.trim()) continue;
    const indent = raw.match(/^ */)[0].length;
    const [name, ...rest] = raw.trim().split(/\s{2,}/);
    let desc = rest.join(' '), warn = false;
    if (desc.startsWith('! ')) { warn = true; desc = desc.slice(2); }
    const node = { name, desc, warn, children: [] };
    while (stack.length > 1 && stack[stack.length - 1].indent >= indent) stack.pop();
    stack[stack.length - 1].node.children.push(node);
    stack.push({ indent, node });
  }
  return root.children;
}
function treeNode(n) {
  const dir = n.name.endsWith('/') || n.children.length > 0;
  if (n.name === '...') return '<li class="ft-more"><div class="ft-row"><span class="ft-gap"></span><span class="ft-name">…</span></div></li>';
  const ext = (n.name.match(/\.([a-z0-9]+)$/i) || [])[1];
  const kind = dir ? 'dir' : KIND[(ext || '').toLowerCase()] || 'asset';
  const label = `${n.children.length ? ICON.chev : '<span class="ft-gap"></span>'}<span class="ft-icon ft-${kind}">${dir ? ICON.dir : ICON.file}</span><span class="ft-name">${esc(n.name.replace(/\/$/, ''))}</span>${n.desc ? `<span class="ft-desc">${n.warn ? '<b class="ft-warn-mark">!</b>' : ''}${esc(n.desc)}</span>` : ''}`;
  const cls = `ft-row${n.warn ? ' ft-warn' : ''}`;
  if (!n.children.length) return `<li><div class="${cls}">${label}</div></li>`;
  return `<li><details open><summary class="${cls}">${label}</summary><ul>${n.children.map(treeNode).join('')}</ul></details></li>`;
}
const countNodes = (nodes) => nodes.reduce((n, x) => n + 1 + countNodes(x.children), 0);
const depthOf = (nodes) => nodes.reduce((d, x) => Math.max(d, 1 + depthOf(x.children)), 0);
function renderTree(text, title) {
  const t = (title || '').trim();
  const variant = /^right\b/i.test(t) ? ' ftree-right' : /^wrong\b/i.test(t) ? ' ftree-wrong' : '';
  const mark = variant === ' ftree-right' ? '<span class="ftree-mark">✓</span>' : variant ? '<span class="ftree-mark">✕</span>' : '';
  const nodes = parseTree(text);
  // Bigger untitled trees open as a folder browser (site.js): one folder at a time, like a file
  // manager. The nested list stays in the page as the "Tree" view and for readers without scripts.
  // Right/Wrong pairs stay trees: they are compared at a glance.
  const explore = !variant && countNodes(nodes) >= 8 && depthOf(nodes) >= 3;
  const tools = variant ? '' : `<span class="ftree-tools">${explore ? '<button type="button" class="ftree-view" aria-pressed="false">Show as tree</button>' : ''}<button type="button" class="ftree-toggle"${explore ? ' hidden' : ''}>Collapse all</button></span>`;
  return `<figure class="ftree${variant}"${explore ? ' data-explore' : ''}><figcaption class="ftree-bar"><span>${mark}${esc(t || 'Folders')}</span>${tools}</figcaption><ul class="ft">${nodes.map(treeNode).join('')}</ul></figure><!--/ftree-->\n`;
}

function render(src, md) {
  const out = outPath(src);
  const ids = new Map();
  const toc = [];
  const marked = new Marked({ gfm: true });
  marked.use({
    walkTokens(tok) {
      if (tok.type !== 'link' || !tok.href) return;
      const href = tok.href;
      if (/^[a-z][a-z0-9+.-]*:/i.test(href) || href.startsWith('#') || href.startsWith('//')) return;
      const [file, hash] = href.split('#');
      const target = path.posix.normalize(path.posix.join(path.posix.dirname(src), decodeURIComponent(file)));
      const page = PAGES.find((p) => p.src === target);
      if (page) tok.href = rel(out, page.out) + (hash ? `#${hash}` : '');
      else if (!target.startsWith('..')) tok.href = `${SOURCE_URL}/${target.split('/').map(encodeURIComponent).join('/')}` + (hash ? `#${hash}` : '');
    },
    renderer: {
      heading({ tokens, depth }) {
        const html = this.parser.parseInline(tokens);
        const base = slugify(html) || 'section';
        const n = ids.get(base) || 0;
        ids.set(base, n + 1);
        const id = n ? `${base}-${n}` : base;
        if (depth === 2 || depth === 3) toc.push({ depth, id, html });
        // a link to the section, shown on hover: copying it gives the section's address
        const anchor = depth >= 2 ? `<a class="anchor" href="#${id}" aria-label="Link to this section">#</a>` : '';
        return `<h${depth} id="${id}">${html}${anchor}</h${depth}>\n`;
      },
      // the docs write placeholders like <name>: never let raw HTML through
      html({ text }) { return esc(text); },
      code({ text, lang }) {
        const l = (lang || '').split(/\s/)[0];
        if (l === 'tree') return renderTree(text, (lang || '').slice(4));
        const label = { bat: 'batch', cpp: 'C++', c: 'C', python: 'Python', ini: 'ini', powershell: 'PowerShell' }[l] || l || 'text';
        return `<div class="code"><div class="code-bar"><span>${esc(label)}</span><button type="button" class="copy" aria-label="Copy code">Copy</button></div><pre><code${l ? ` class="lang-${esc(l)}"` : ''}>${highlight(text, l)}</code></pre></div>\n`;
      },
      link({ href, title, tokens }) {
        const text = this.parser.parseInline(tokens);
        const ext = /^https?:/i.test(href);
        return `<a href="${esc(href)}"${title ? ` title="${esc(title)}"` : ''}${ext ? ' rel="noopener"' : ''}>${text}</a>`;
      },
    },
  });
  let html = marked.parse(md);
  html = html.replace(/<table>/g, '<div class="table-wrap"><table>').replace(/<\/table>/g, '</table></div>');
  // a Right block followed by a Wrong one (or the other way round): side by side
  html = html.replace(/(<figure class="ftree ftree-(?:right|wrong)">[\s\S]*?<!--\/ftree-->)\s*(<figure class="ftree ftree-(?:right|wrong)">[\s\S]*?<!--\/ftree-->)/g, '<div class="ftree-pair">$1$2</div>');
  html = html.replace(/<!--\/ftree-->/g, '');
  return { html, toc };
}

// ---------------------------------------------------------------- page shell
// the BLSE emblem: hero field, sidebar mark and favicon, all made from tools/src/blse-logo.png
const EMBLEM = buildEmblem();
const MARK = (r) => `<img class="mark-icon" src="${r('assets/mark.png')}" alt="" width="${Math.round(EMBLEM.markW)}" height="${EMBLEM.markH}">`;

function sidebar(page) {
  const r = (p) => rel(page.out, p);
  const groups = NAV.map((g) => {
    const links = g.items.map(([src, label]) => {
      const p = PAGES.find((x) => x.src === src);
      const cur = p.out === page.out;
      return `<li><a href="${r(p.out)}"${cur ? ' aria-current="page"' : ''}>${esc(label)}</a></li>`;
    }).join('');
    const open = !g.collapsed || g.items.some(([src]) => src === page.src);
    return `<details class="nav-group"${open ? ' open' : ''}><summary>${esc(g.group)}</summary><ul>${links}</ul></details>`;
  }).join('\n');
  return `<aside class="sidebar" id="sidebar" aria-label="Documentation">
  <div class="side-head"><a class="brand" href="${r('index.html')}">${MARK(r)}<span class="brand-name">BLSE</span><span class="brand-ver">${esc(version)}</span></a><button type="button" class="side-toggle side-close" aria-controls="sidebar" aria-label="Hide the sidebar" title="Hide the sidebar"></button></div>
  <label class="filter"><span class="sr-only">Search pages and sections</span><input type="search" id="nav-filter" placeholder="Search pages and sections" autocomplete="off" spellcheck="false" data-root="${r('')}"><kbd class="filter-key" aria-hidden="true">/</kbd></label>
  <nav class="nav">${groups}</nav>
  <div class="nav-sections" hidden><p class="nav-sections-title">Sections</p><ul></ul></div>
  <p class="nav-empty" hidden>Nothing matches.</p>
</aside>`;
}

// share image size from the PNG header, so previews can lay out before they load it
const SHARE = (() => {
  const b = fs.readFileSync(path.join(SITE, 'assets', 'share.png'));
  return { w: b.readUInt32BE(16), h: b.readUInt32BE(20) };
})();
const pageUrl = (out) => `${SITE_URL}/${out.replace(/(^|\/)index\.html$/, '$1')}`;

function shell(page, { title, description, masthead, body, toc, pager }) {
  const r = (p) => rel(page.out, p);
  const url = pageUrl(page.out);
  const tocItems = toc.map((t) => `<li class="d${t.depth}"><a href="#${t.id}">${t.html.replace(/<a [^>]*>|<\/a>/g, '')}</a></li>`).join('');
  const tocHtml = toc.length > 2 ? `<nav class="toc" aria-label="On this page"><p class="toc-title">On this page</p><ul>${tocItems}</ul></nav>` : '';
  // narrower screens have no room for the side list: the same list, folded, above the text
  const tocInline = toc.length > 2 ? `<details class="toc-inline"><summary>On this page <span>${toc.length} sections</span></summary><ul>${tocItems}</ul></details>\n` : '';
  return `<!doctype html>
<html lang="en" data-type="software">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>${esc(title)}</title>
<meta name="description" content="${esc(description)}">
<meta name="page-type" content="software">
<meta name="site-kind" content="gaming">
<meta name="theme-color" content="#0a0a0a">
<link rel="canonical" href="${url}">
<meta property="og:type" content="website">
<meta property="og:site_name" content="${SITE_NAME}">
<meta property="og:url" content="${url}">
<meta property="og:title" content="${esc(title)}">
<meta property="og:description" content="${esc(description)}">
<meta property="og:image" content="${SITE_URL}/assets/share.png">
<meta property="og:image:width" content="${SHARE.w}">
<meta property="og:image:height" content="${SHARE.h}">
<meta property="og:image:alt" content="${SITE_NAME}: crimson dither over black">
<meta name="twitter:card" content="summary_large_image">
<link rel="icon" href="${r('assets/favicon.png')}" type="image/png">
<link rel="preload" href="${r(`assets/fonts/${FONTS[0].file}`)}" as="font" type="font/woff2" crossorigin>
<link rel="stylesheet" href="${r('assets/site.css')}">
<script>document.documentElement.classList.add('js');try{if(localStorage.getItem('blse-sidebar')==='closed')document.documentElement.classList.add('side-closed')}catch(e){}</script>
</head>
<body class="${page.out === 'index.html' ? 'is-home' : 'is-doc'}">
<!-- palette black-crimson (tasteskill deal, gaming), type Onest + JetBrains Mono, radius sharp; effect: ordered-dither streaks in the masthead -->
<a class="skip" href="#content">Skip to content</a>
<header class="topbar">
  <a class="brand" href="${r('index.html')}">${MARK(r)}<span class="brand-name">BLSE</span><span class="brand-ver">${esc(version)}</span></a>
  <button type="button" class="menu-btn" aria-controls="sidebar" aria-expanded="false"><span class="menu-lines" aria-hidden="true"></span><span class="menu-label">Menu</span></button>
</header>
${sidebar(page)}
<button type="button" class="side-toggle side-open" aria-controls="sidebar" aria-label="Show the sidebar" title="Show the sidebar"></button>
<div class="main">
${masthead}
<div class="page">
<main class="prose" id="content" tabindex="-1">
${tocInline}${body}
${pager}
</main>
${tocHtml}
</div>
<footer class="foot">
  <p>BLSE is a fan project and is not affiliated with Troika Games, Activision or Paradox Interactive. Released under the <a href="${SOURCE_URL}/LICENSE" rel="noopener">MIT License</a>.</p>
</footer>
</div>
${page.src === 'README.md' ? `<script src="${r('assets/emblem.js')}" defer></script>
` : ''}<script src="${r('assets/dither.js')}" defer></script>
<script src="${r('assets/site.js')}" defer></script>
</body>
</html>
`;
}

function pagerFor(page) {
  const docs = PAGES;
  const i = docs.findIndex((p) => p.out === page.out);
  const prev = docs[i - 1], next = docs[i + 1];
  const a = (p, dir) => p ? `<a class="pager-${dir}" href="${rel(page.out, p.out)}"><span>${dir === 'prev' ? 'Previous' : 'Next'}</span>${esc(p.label)}</a>` : '<span></span>';
  return `<nav class="pager" aria-label="Previous and next page">${a(prev, 'prev')}${a(next, 'next')}</nav>`;
}

const plain = (s) => s.replace(/`([^`]+)`/g, '$1').replace(/\*+([^*]+)\*+/g, '$1').replace(/\[([^\]]+)\]\([^)]+\)/g, '$1').replace(/\\([\\`*_{}[\]()#+\-.!<>])/g, '$1');

// cut at a sentence end when one is near the limit, else at a word, never mid-word
function clip(s, max) {
  if (s.length <= max) return s;
  const cut = s.slice(0, max + 1);
  const dot = cut.lastIndexOf('. ');
  if (dot > max * 0.55) return cut.slice(0, dot + 1);
  return cut.slice(0, cut.lastIndexOf(' ')).replace(/[\s,;:(–-]+$/, '') + '…';
}
// The page description: the intro paragraph above the first section (not a "Status:" line or a lead-in
// to a list). Reference pages open straight on a table, so they list their sections instead.
function describe(md, page) {
  const toks = new Marked().lexer(md);
  for (const t of toks) {
    if (t.type === 'space') continue;
    if (t.type !== 'paragraph') break; // the intro ends at the first heading, code block, list or table
    const s = plain(t.text).replace(/\s+/g, ' ').trim().replace(/^\(b\d[\d.]*\)\s*/, '');
    if (s.length >= 60 && !/:$/.test(s) && !/^(status|b\d)/i.test(s)) return clip(s, 160);
  }
  const kind = { Overview: 'guide', 'Python mods': 'Python API', 'Native plugins': 'native plugin API' }[page.group] || 'notes';
  const lower = (h) => (/^[A-Z][a-z]/.test(h) ? h[0].toLowerCase() + h.slice(1) : h);
  const heads = toks.filter((t) => t.type === 'heading' && t.depth === 2).map((t) => lower(plain(t.text)));
  const lead = `${page.label} in the BLSE ${kind}`;
  return clip(heads.length ? `${lead}: ${heads.join(', ')}.` : `${lead}.`, 160);
}

// ---------------------------------------------------------------- search
// Every section heading of every page, for the sidebar's filter (site.js loads it when the filter is
// first used). Paths are from the site root.
const SEARCH = [];
const textOf = (html) => html.replace(/<[^>]+>/g, '').replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&quot;/g, '"').replace(/&#39;/g, "'").replace(/&amp;/g, '&').trim();
function indexPage(page, toc) {
  for (const t of toc) SEARCH.push({ t: textOf(t.html), p: page.label, u: `${page.out}#${t.id}` });
}

// ---------------------------------------------------------------- write
const written = [];
function write(out, html) {
  const file = path.join(SITE, out);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, html);
  written.push(out);
}

// clear old generated docs so removed pages do not linger
fs.rmSync(path.join(SITE, 'docs'), { recursive: true, force: true });

for (const page of PAGES) {
  let md = read(page.src);
  const h1 = firstH1(md);
  md = md.replace(/^# .+\n+/m, '');
  const r = (p) => rel(page.out, p);

  if (page.src === 'README.md') {
    // Keep the first paragraph for page metadata; the rest of the README follows below the hero.
    const [lead, ...rest] = md.split(/\n\n/);
    // The README's pointer to this website means nothing on the website itself.
    md = rest.filter((p) => !/^\*\*Documentation website:\*\*/.test(p.trim())).join('\n\n');
    const { html, toc } = render(page.src, md);
    indexPage(page, toc);
    const masthead = `<div class="masthead hero" data-enter>
  <canvas class="dither" aria-hidden="true"></canvas>
  <div class="masthead-inner">
    <div class="hero-emblem" aria-hidden="true"></div>
    <p class="eyebrow"><span class="dot" aria-hidden="true"></span>Version ${esc(version)}</p>
    <h1>Bloodlines Script Extender <em>(BLSE)</em></h1>
    <div class="actions">
      <a class="btn btn-primary" href="${r('docs/installing.html')}">Install BLSE</a>
      <a class="btn btn-ghost" href="${r('docs/start-here.html')}">Write your first mod</a>
    </div>
  </div>
</div>`;
    write(page.out, shell(page, {
      title: `${SITE_NAME} (BLSE) · a script extender for Vampire: The Masquerade – Bloodlines`,
      description: clip(plain(lead).replace(/\s+/g, ' ').trim(), 170),
      masthead, body: html, toc, pager: pagerFor(page),
    }));
    continue;
  }

  const { html, toc } = render(page.src, md);
  indexPage(page, toc);
  const masthead = `<div class="masthead" data-enter>
  <canvas class="dither" aria-hidden="true"></canvas>
  <div class="masthead-inner">
    <p class="eyebrow">${esc(page.group)}</p>
    <h1>${new Marked().parseInline(h1 || page.label)}</h1>
  </div>
</div>`;
  write(page.out, shell(page, {
    title: `${plain(h1 || page.label)} · BLSE`,
    description: describe(md, page),
    masthead, body: html, toc, pager: pagerFor(page),
  }));
}

// 404 page (GitHub Pages serves it for any missing path, so its links are absolute to the site root
// through a <base> set at runtime: keep it simple and link to the home page only)
write('404.html', `<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><title>Page not found · BLSE</title><meta name="description" content="This page does not exist."><meta name="theme-color" content="#0a0a0a"><meta name="robots" content="noindex"><style>html{background:#0a0a0a;color:#efefef;font-family:Onest,system-ui,sans-serif}body{min-height:100vh;margin:0;display:grid;place-items:center;text-align:center;padding:24px}h1{font-weight:400;letter-spacing:-.03em;font-size:clamp(32px,6vw,56px);margin:0 0 12px}p{color:#8c8c8c;margin:0 0 28px}a{color:#fff;background:#b11226;padding:12px 20px;text-decoration:none;display:inline-block}a:hover{background:#c8162c}</style></head><body><main><h1>This page does not exist</h1><p>It may have moved when the documentation was updated.</p><a id="home" href="/">Back to the introduction</a></main><script>var s=location.pathname.split('/'),b=location.hostname.endsWith('github.io')&&s[1]?'/'+s[1]+'/':'/';document.getElementById('home').href=b;if(window.FontFace)new FontFace('Onest','url('+b+'assets/fonts/${FONTS[0].file})',{weight:'100 900'}).load().then(function(f){document.fonts.add(f)},function(){})</script></body></html>
`);

fs.writeFileSync(path.join(SITE, 'assets', 'search.json'), JSON.stringify(SEARCH));
fs.mkdirSync(path.join(SITE, 'assets', 'fonts'), { recursive: true });
fs.rmSync(path.join(SITE, 'assets', 'favicon.svg'), { force: true });
fs.writeFileSync(path.join(SITE, '.nojekyll'), '');
const require = createRequire(import.meta.url);
for (const f of FONTS) {
  const dir = path.dirname(require.resolve(`${f.pkg}/package.json`));
  fs.copyFileSync(path.join(dir, 'files', f.src), path.join(SITE, 'assets', 'fonts', f.file));
  fs.copyFileSync(path.join(dir, 'LICENSE'), path.join(SITE, 'assets', 'fonts', f.licence));
}
// for search engines once the site is public
fs.writeFileSync(path.join(SITE, 'sitemap.xml'), `<?xml version="1.0" encoding="UTF-8"?>
<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">
${PAGES.map((p) => `  <url><loc>${esc(pageUrl(p.out))}</loc></url>`).join('\n')}
</urlset>
`);
fs.writeFileSync(path.join(SITE, 'robots.txt'), `User-agent: *\nAllow: /\n\nSitemap: ${SITE_URL}/sitemap.xml\n`);

console.log(`BLSE ${version}: built ${written.length} pages from ${SRC}`);
