(function () {
  'use strict';
  var root = document.documentElement;

  // ---- mobile menu
  var btn = document.querySelector('.menu-btn');
  var side = document.getElementById('sidebar');
  var main = document.querySelector('.main');
  function setMenu(open) {
    if (!btn) return;
    btn.setAttribute('aria-expanded', open ? 'true' : 'false');
    btn.querySelector('.menu-label').textContent = open ? 'Close' : 'Menu';
    root.classList.toggle('nav-open', open);
    // the page under the full-screen menu takes no focus or clicks while it is open
    if (main) main.inert = open;
    if (open) { var cur = side.querySelector('[aria-current="page"]') || side.querySelector('input'); if (cur) cur.focus({ preventScroll: false }); }
  }
  if (btn) {
    btn.addEventListener('click', function () { setMenu(btn.getAttribute('aria-expanded') !== 'true'); });
    document.addEventListener('keydown', function (e) {
      if (e.key === 'Escape' && root.classList.contains('nav-open')) { setMenu(false); btn.focus(); }
    });
    side.addEventListener('click', function (e) { if (e.target.closest('a')) setMenu(false); });
    window.matchMedia('(min-width: 960px)').addEventListener('change', function (m) { if (m.matches) setMenu(false); });
  }

  // ---- collapsible sidebar (wide screens); remembered per browser
  var closeBtn = document.querySelector('.side-close');
  var openBtn = document.querySelector('.side-open');
  function setSidebar(closed) {
    root.classList.toggle('side-closed', closed);
    try { localStorage.setItem('blse-sidebar', closed ? 'closed' : 'open'); } catch (e) {}
    var to = closed ? openBtn : closeBtn;
    if (to) to.focus({ preventScroll: true });
  }
  if (closeBtn) closeBtn.addEventListener('click', function () { setSidebar(true); });
  if (openBtn) openBtn.addEventListener('click', function () { setSidebar(false); });

  // keep the current page in view inside the sidebar
  var current = side && side.querySelector('[aria-current="page"]');
  if (current && window.innerWidth >= 960) {
    var r = current.getBoundingClientRect();
    if (r.bottom > window.innerHeight - 40) side.scrollTop += r.top - window.innerHeight / 2;
  }

  // ---- filter the page list, and search every page's section headings (assets/search.json)
  var filter = document.getElementById('nav-filter');
  if (filter) {
    var groups = side.querySelectorAll('.nav-group');
    var empty = side.querySelector('.nav-empty');
    var secBox = side.querySelector('.nav-sections');
    var secList = secBox && secBox.querySelector('ul');
    var siteRoot = filter.getAttribute('data-root') || '';
    if (siteRoot && siteRoot.slice(-1) !== '/') siteRoot += '/';
    var opened = Array.prototype.map.call(groups, function (g) { return g.open; });
    var index = null, loading = false;
    function loadIndex() {
      if (index || loading || !window.fetch) return;
      loading = true;
      fetch(siteRoot + 'assets/search.json').then(function (r) { return r.json(); })
        .then(function (data) { index = data; if (filter.value.trim()) run(); }, function () {});
    }
    function run() {
      var q = filter.value.trim().toLowerCase();
      var hits = 0;
      groups.forEach(function (g, gi) {
        var n = 0;
        g.querySelectorAll('li').forEach(function (li) {
          var match = !q || li.textContent.toLowerCase().indexOf(q) !== -1 || g.querySelector('summary').textContent.toLowerCase().indexOf(q) !== -1;
          li.classList.toggle('hide', !match);
          if (match) n++;
        });
        g.classList.toggle('hide', n === 0);
        g.open = q ? n > 0 : opened[gi];
        hits += n;
      });
      // sections: two letters or more; every word of the query must appear
      var found = [];
      if (secList) {
        secList.textContent = '';
        if (index && q.length >= 2) {
          var words = q.split(/\s+/);
          for (var i = 0; i < index.length && found.length < 30; i++) {
            var hay = (index[i].t + ' ' + index[i].p).toLowerCase();
            if (words.every(function (w) { return hay.indexOf(w) !== -1; })) found.push(index[i]);
          }
          found.forEach(function (s) {
            var li = document.createElement('li'), a = document.createElement('a');
            a.href = siteRoot + s.u;
            var t = document.createElement('span'); t.textContent = s.t;
            var p = document.createElement('small'); p.textContent = s.p;
            a.appendChild(t); a.appendChild(p); li.appendChild(a); secList.appendChild(li);
          });
        }
        secBox.hidden = found.length === 0;
      }
      empty.hidden = !q || hits > 0 || found.length > 0 || (!index && q.length >= 2);
    }
    filter.addEventListener('focus', loadIndex);
    filter.addEventListener('input', function () { loadIndex(); run(); });
    filter.addEventListener('keydown', function (e) {
      if (e.key === 'Enter') {
        var first = side.querySelector('.nav-group:not(.hide) li:not(.hide) a') || (secList && secList.querySelector('a'));
        if (first && filter.value.trim()) location.href = first.href;
      }
    });
  }
  document.addEventListener('keydown', function (e) {
    var el = document.activeElement;
    if (e.key === '/' && filter && !e.ctrlKey && !e.metaKey && !e.altKey && !(el && (/^(INPUT|TEXTAREA|SELECT)$/.test(el.tagName) || el.isContentEditable))) {
      e.preventDefault();
      if (window.innerWidth < 960) setMenu(true);
      filter.focus();
    }
  });

  // ---- folder trees: collapse or expand every folder at once
  document.querySelectorAll('.ftree-toggle').forEach(function (b) {
    b.addEventListener('click', function () {
      var tree = b.closest('.ftree'), all = tree.querySelectorAll('details');
      var open = b.textContent === 'Expand all';
      for (var i = 0; i < all.length; i++) all[i].open = open || all[i].parentNode.parentNode.classList.contains('ft');
      b.textContent = open ? 'Collapse all' : 'Expand all';
    });
  });

  // ---- folder browser: bigger trees open one folder at a time, like a file manager. The nested
  // list the build wrote is read once and stays in the page as the "tree" view.
  var SVG = 'http://www.w3.org/2000/svg';
  function icon(path, cls) {
    var s = document.createElementNS(SVG, 'svg'); s.setAttribute('viewBox', '0 0 16 16'); s.setAttribute('aria-hidden', 'true');
    if (cls) s.setAttribute('class', cls);
    path.split('|').forEach(function (d) { var p = document.createElementNS(SVG, 'path'); p.setAttribute('d', d); s.appendChild(p); });
    return s;
  }
  var UP = 'M8 13V3.5|M3.75 7.75 8 3.5l4.25 4.25';
  var SEP = 'M6 4l4 4-4 4';
  function readTree(ul) {
    var out = [];
    for (var i = 0; i < ul.children.length; i++) {
      var li = ul.children[i];
      var row = li.querySelector(':scope > .ft-row, :scope > details > summary');
      var sub = li.querySelector(':scope > details > ul');
      var name = row.querySelector('.ft-name'), desc = row.querySelector('.ft-desc'), ic = row.querySelector('.ft-icon');
      out.push({
        name: name ? name.textContent : '…', more: li.classList.contains('ft-more'),
        desc: desc ? desc.textContent.replace(/^!/, '') : '', warn: row.classList.contains('ft-warn'),
        dir: !!(ic && ic.classList.contains('ft-dir')), icon: ic ? ic.cloneNode(true) : null,
        children: sub ? readTree(sub) : [],
      });
    }
    return out;
  }
  function countLabel(n) { return n === 1 ? '1 item' : n + ' items'; }

  document.querySelectorAll('.ftree[data-explore]').forEach(function (fig) {
    var treeList = fig.querySelector('.ft');
    var top = readTree(treeList);
    // a single top folder (the game folder, a zip) is where the browser starts, as if opened
    var rootNode = top.length === 1 && top[0].dir ? top[0] : { name: 'Folders', children: top, dir: true };
    var path = [rootNode];

    var fx = document.createElement('div'); fx.className = 'fx';
    var bar = document.createElement('div'); bar.className = 'fx-bar';
    var up = document.createElement('button'); up.type = 'button'; up.className = 'fx-up';
    up.setAttribute('aria-label', 'Up one folder'); up.title = 'Up one folder'; up.appendChild(icon(UP));
    var crumbs = document.createElement('ol'); crumbs.className = 'fx-path'; crumbs.setAttribute('aria-label', 'Folder path');
    bar.appendChild(up); bar.appendChild(crumbs);
    var about = document.createElement('p'); about.className = 'fx-about';
    var list = document.createElement('ul'); list.className = 'fx-list';
    var live = document.createElement('p'); live.className = 'sr-only'; live.setAttribute('aria-live', 'polite');
    fx.appendChild(bar); fx.appendChild(about); fx.appendChild(list); fx.appendChild(live);
    fig.insertBefore(fx, treeList);
    fig.classList.add('is-explorer');

    function item(n) {
      var li = document.createElement('li');
      var el = document.createElement(n.dir ? 'button' : 'div');
      el.className = 'fx-item' + (n.dir ? ' fx-dir' : '') + (n.warn ? ' fx-warn' : '') + (n.more ? ' fx-more' : '');
      if (n.dir) el.type = 'button';
      if (n.icon) el.appendChild(n.icon.cloneNode(true));
      var name = document.createElement('span'); name.className = 'fx-name'; name.textContent = n.more ? '… and more' : n.name.replace(/\/$/, '');
      el.appendChild(name);
      var meta = document.createElement('span'); meta.className = 'fx-meta';
      if (n.dir && n.children.length) meta.textContent = countLabel(n.children.length);
      el.appendChild(meta);
      if (n.desc) {
        var d = document.createElement('span'); d.className = 'fx-desc';
        if (n.warn) { var w = document.createElement('b'); w.className = 'ft-warn-mark'; w.textContent = '!'; d.appendChild(w); }
        d.appendChild(document.createTextNode(n.desc));
        el.appendChild(d);
      }
      if (n.dir) el.addEventListener('click', function () { go(path.concat([n]), 'in'); });
      li.appendChild(el);
      return li;
    }
    function fill(target, nodes) {
      target.textContent = '';
      var head = document.createElement('li'); head.className = 'fx-head'; head.setAttribute('aria-hidden', 'true');
      ['Name', 'What it is', 'Contains'].forEach(function (t) { var s = document.createElement('span'); s.textContent = t; head.appendChild(s); });
      target.appendChild(head);
      if (!nodes.length) { var e = document.createElement('li'); e.className = 'fx-empty'; e.textContent = 'Nothing more to show in this folder.'; target.appendChild(e); }
      // folders first, then files, as a file manager lists them (each group in the page's order)
      var sorted = nodes.filter(function (n) { return n.dir; }).concat(nodes.filter(function (n) { return !n.dir; }));
      sorted.forEach(function (n) { target.appendChild(item(n)); });
    }
    function draw(dir) {
      var here = path[path.length - 1];
      crumbs.textContent = '';
      path.forEach(function (n, i) {
        var li = document.createElement('li');
        if (i) li.appendChild(icon(SEP, 'fx-sep'));
        var label = n.name.replace(/\/$/, '');
        if (i === path.length - 1) {
          var cur = document.createElement('span'); cur.className = 'fx-crumb'; cur.setAttribute('aria-current', 'location'); cur.textContent = label; li.appendChild(cur);
        } else {
          var b = document.createElement('button'); b.type = 'button'; b.className = 'fx-crumb'; b.textContent = label;
          b.addEventListener('click', function () { go(path.slice(0, i + 1), 'out'); });
          li.appendChild(b);
        }
        crumbs.appendChild(li);
      });
      crumbs.scrollLeft = crumbs.scrollWidth;
      up.disabled = path.length === 1;
      about.textContent = here.desc || '';
      about.hidden = !here.desc;
      about.classList.toggle('fx-warn', !!here.warn);
      fill(list, here.children);
      list.classList.remove('fx-in', 'fx-out');
      if (dir) { void list.offsetWidth; list.classList.add(dir === 'in' ? 'fx-in' : 'fx-out'); }
    }
    function go(p, dir) {
      var from = path[path.length - 1];
      path = p;
      draw(dir);
      live.textContent = path[path.length - 1].name.replace(/\/$/, '') + ', ' + countLabel(path[path.length - 1].children.length);
      // keep the keyboard where the reader is: on the first item going in, on the folder just left going out
      var focus = list.querySelector('.fx-dir, .fx-item');
      if (dir === 'out') {
        list.querySelectorAll('.fx-dir').forEach(function (b) { if (b.querySelector('.fx-name').textContent === from.name.replace(/\/$/, '')) focus = b; });
      }
      if (focus && fx.contains(document.activeElement)) focus.focus({ preventScroll: true });
    }
    up.addEventListener('click', function () { if (path.length > 1) go(path.slice(0, -1), 'out'); });
    fx.addEventListener('keydown', function (e) {
      if ((e.key === 'Backspace' || (e.altKey && e.key === 'ArrowLeft')) && path.length > 1) { e.preventDefault(); go(path.slice(0, -1), 'out'); }
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        var items = Array.prototype.slice.call(list.querySelectorAll('button.fx-item'));
        var i = items.indexOf(document.activeElement);
        if (i === -1 && e.key === 'ArrowDown' && items.length && !bar.contains(document.activeElement)) return;
        var next = items[e.key === 'ArrowDown' ? Math.min(i + 1, items.length - 1) : Math.max(i - 1, 0)];
        if (next) { e.preventDefault(); next.focus(); }
      }
    });

    // the browser keeps its height while folders change, so the page under it does not jump:
    // the tallest folder, measured once (and again when the width changes)
    function measure() {
      var probe = document.createElement('ul'); probe.className = 'fx-list'; probe.style.cssText = 'position:absolute;visibility:hidden;left:0;right:0';
      fx.appendChild(probe);
      var tallest = 0;
      (function walk(n) {
        if (!n.dir) return;
        fill(probe, n.children); tallest = Math.max(tallest, probe.offsetHeight);
        n.children.forEach(walk);
      })(rootNode);
      probe.remove();
      list.style.minHeight = tallest + 'px';
    }

    var view = fig.querySelector('.ftree-view'), toggle = fig.querySelector('.ftree-toggle');
    view.addEventListener('click', function () {
      var tree = !fig.classList.contains('show-tree');
      fig.classList.toggle('show-tree', tree);
      view.setAttribute('aria-pressed', tree ? 'true' : 'false');
      view.textContent = tree ? 'Show as folders' : 'Show as tree';
      toggle.hidden = !tree;
    });
    draw();
    measure();
    var w = fx.offsetWidth;
    window.addEventListener('resize', function () { if (fx.offsetWidth !== w) { w = fx.offsetWidth; measure(); } });
  });

  // ---- section links: clicking the # copies the section's address
  document.querySelectorAll('.prose .anchor').forEach(function (a) {
    a.addEventListener('click', function () {
      var url = location.href.split('#')[0] + a.getAttribute('href');
      if (navigator.clipboard && navigator.clipboard.writeText) {
        navigator.clipboard.writeText(url).then(function () {
          a.classList.add('copied'); setTimeout(function () { a.classList.remove('copied'); }, 1400);
        }, function () {});
      }
    });
  });

  // ---- copy buttons
  document.querySelectorAll('.code .copy').forEach(function (b) {
    b.addEventListener('click', function () {
      var text = b.closest('.code').querySelector('code').innerText;
      var done = function () {
        b.textContent = 'Copied'; b.classList.add('done');
        setTimeout(function () { b.textContent = 'Copy'; b.classList.remove('done'); }, 1600);
      };
      // the async clipboard can be missing or refused (http, permissions): fall back to a hidden textarea
      var legacy = function () {
        var t = document.createElement('textarea'); t.value = text; t.setAttribute('readonly', '');
        t.style.cssText = 'position:fixed;top:0;left:0;opacity:0'; document.body.appendChild(t); t.select();
        try { if (document.execCommand('copy')) done(); } catch (e) {}
        t.remove(); b.focus();
      };
      if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(text).then(done, legacy);
      else legacy();
    });
  });

  // ---- "on this page": mark the section being read
  var toc = document.querySelector('.toc');
  if (toc && 'IntersectionObserver' in window) {
    var links = {};
    toc.querySelectorAll('a').forEach(function (a) { links[decodeURIComponent(a.hash.slice(1))] = a; });
    var heads = Array.prototype.filter.call(document.querySelectorAll('.prose h2[id], .prose h3[id]'), function (h) { return links[h.id]; });
    var on = null;
    function pick() {
      var best = heads[0];
      for (var i = 0; i < heads.length; i++) { if (heads[i].getBoundingClientRect().top < 120) best = heads[i]; else break; }
      var a = best && links[best.id];
      if (a !== on) {
        if (on) on.classList.remove('on');
        if (a) { a.classList.add('on'); var tr = toc.getBoundingClientRect(), ar = a.getBoundingClientRect(); if (ar.top < tr.top || ar.bottom > tr.bottom) toc.scrollTop += ar.top - tr.top - 60; }
        on = a;
      }
    }
    var ticking = false;
    window.addEventListener('scroll', function () { if (!ticking) { ticking = true; requestAnimationFrame(function () { ticking = false; pick(); }); } }, { passive: true });
    pick();
  }
})();
