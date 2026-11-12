// Animated ordered-dither streaks in black and crimson, drawn into every canvas.dither.
// The shader runs at one fragment per dither pixel and the canvas is scaled up with crisp pixels, so it
// stays cheap: about 60k fragments a frame for a full-HD hero, capped at 30 fps, paused off screen.
// On the home page the hero also draws the BLSE emblem (assets/emblem.js) on the same grid and palette: its
// own light quantised by the same Bayer matrix, a black gap round its outline and a darker halo beyond.
(function () {
  'use strict';
  var canvases = document.querySelectorAll('canvas.dither');
  if (!canvases.length) return;
  var reduce = window.matchMedia('(prefers-reduced-motion: reduce)');

  var VERT = 'attribute vec2 a;void main(){gl_Position=vec4(a,0.,1.);}';
  var FRAG = [
    // mediump is 16-bit on many phone GPUs: the hash turns blocky and the time steps after a minute
    '#ifdef GL_FRAGMENT_PRECISION_HIGH',
    'precision highp float;',
    '#else',
    'precision mediump float;',
    '#endif',
    'uniform vec2 u_res;uniform float u_time;uniform float u_hero;uniform float u_seed;',
    // emblem: centre (cells, y up), field height (cells), strength; field aspect, emblem fill, distance span
    'uniform sampler2D u_emt;uniform vec4 u_em;uniform vec3 u_emi;',
    // tones: ground, three crimsons
    'const vec3 C0=vec3(.039,.039,.039);const vec3 C1=vec3(.165,.024,.047);',
    'const vec3 C2=vec3(.353,.039,.082);const vec3 C3=vec3(.561,.059,.122);const vec3 C4=vec3(.78,.098,.165);',
    'float h(vec2 p){p=fract(p*vec2(123.34,456.21));p+=dot(p,p+45.32);return fract(p.x*p.y);}',
    'float n(vec2 p){vec2 i=floor(p),f=fract(p);vec2 u=f*f*(3.-2.*f);',
    ' return mix(mix(h(i),h(i+vec2(1,0)),u.x),mix(h(i+vec2(0,1)),h(i+vec2(1,1)),u.x),u.y);}',
    'float fbm(vec2 p){float s=0.,a=.5;for(int i=0;i<4;i++){s+=a*n(p);p=p*2.03+vec2(17.1,3.7);a*=.5;}return s;}',
    'float b2(vec2 a){a=floor(a);return fract(dot(a,vec2(.5,a.y*.75)));}',
    'float b4(vec2 a){return b2(.5*a)*.25+b2(a);}',
    'float b8(vec2 a){return b4(.5*a)*.25+b2(a);}',
    'void main(){',
    ' vec2 px=gl_FragCoord.xy;',
    ' vec2 uv=px/u_res;',
    ' float asp=u_res.x/u_res.y;',
    ' float t=u_time*.045+u_seed;',
    // horizontal streaks: low frequency along x, high along y, slowly flowing
    ' vec2 q=vec2(uv.x*asp*.55-t*.9,uv.y*(u_hero>.5?5.5:3.2));',
    ' q.y+=.35*sin(uv.x*2.1+t*1.7)+.25*n(vec2(uv.x*1.4+t,3.1));',
    ' float s=fbm(q);',
    ' float band=smoothstep(.28,.78,s);',
    // ramp from the calm left side to the lit right side
    ' float r=smoothstep(.16,1.02,uv.x+.08*sin(uv.y*3.+t*2.));',
    ' r=r*r*(3.-2.*r);',
    // a slow glow that breathes on the right
    ' vec2 g=vec2((uv.x-.86)*asp*.6,(uv.y-.55+.06*sin(t*3.))*1.4);',
    ' float glow=exp(-dot(g,g)*2.2)*(.85+.15*sin(t*4.));',
    ' float f=r*(.18+.95*band)+.45*glow*band;',
    ' f=clamp(f*.86-.04,0.,1.);',
    ' if(u_em.w>0.){',
    '  vec2 e=(px-u_em.xy)/u_em.z;vec2 tc=vec2(e.x/u_emi.x+.5,.5-e.y);',
    '  float eh=u_em.z*u_emi.y,d=1e3,tn=0.;',
    '  if(tc.x>0.&&tc.x<1.&&tc.y>0.&&tc.y<1.){vec4 m=texture2D(u_emt,tc);d=(m.g-.5)*2.*u_emi.z*eh;tn=m.r;}',
    '  float gap=max(1.5,eh*.009);',
    // inside: the logo's own light (bright ankh, dim gears), with the streaks flowing through it
    '  if(d<0.){tn=clamp((tn-.06)/.8,0.,1.);f=clamp((.46+.56*tn+.08*(band-.5))*u_em.w,0.,1.);}',
    '  else if(d<gap)f*=1.-u_em.w;',
    '  else f*=1.-.86*u_em.w*(1.-smoothstep(gap,gap+eh*.14,d));',
    ' }',
    ' float v=f*4.;float i=floor(v);',
    ' float k=min(i+step(b8(px)+.0078,v-i),4.);',
    ' vec3 c=C0;',
    ' if(k>3.5)c=C4;else if(k>2.5)c=C3;else if(k>1.5)c=C2;else if(k>.5)c=C1;',
    ' gl_FragColor=vec4(c,1.);',
    '}'
  ].join('\n');

  // ---- the same field on the CPU, one still frame: for browsers without WebGL
  function fr(x) { return x - Math.floor(x); }
  function hh(x, y) { x = fr(x * 123.34); y = fr(y * 456.21); var d = x * (x + 45.32) + y * (y + 45.32); x += d; y += d; return fr(x * y); }
  function nz(x, y) {
    var ix = Math.floor(x), iy = Math.floor(y), fx = x - ix, fy = y - iy;
    var ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy);
    var a = hh(ix, iy), b = hh(ix + 1, iy), c = hh(ix, iy + 1), d = hh(ix + 1, iy + 1);
    return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uy;
  }
  function fbm(x, y) { var s = 0, a = .5; for (var i = 0; i < 4; i++) { s += a * nz(x, y); x = x * 2.03 + 17.1; y = y * 2.03 + 3.7; a *= .5; } return s; }
  function b2(x, y) { x = Math.floor(x); y = Math.floor(y); return fr(x * .5 + y * y * .75); }
  function b4(x, y) { return b2(.5 * x, .5 * y) * .25 + b2(x, y); }
  function b8(x, y) { return b4(.5 * x, .5 * y) * .25 + b2(x, y); }
  function ss(a, b, x) { var t = Math.min(1, Math.max(0, (x - a) / (b - a))); return t * t * (3 - 2 * t); }
  var TONES = [[10, 10, 10], [42, 6, 12], [90, 10, 21], [143, 15, 31], [199, 25, 42]];
  function Still(canvas, hero, seed, why) {
    canvas.dataset.fx = 'still: ' + why;
    var ctx = canvas.getContext('2d');
    if (!ctx) { canvas.classList.add('still'); return null; }
    var f = { canvas: canvas, dead: true, visible: false, draw: function () {} }, em = null, emData = null;
    if (hero) loadEmblem(function (img) {
      var c = document.createElement('canvas'); c.width = img.width; c.height = img.height;
      var x = c.getContext('2d'); x.drawImage(img, 0, 0);
      try { emData = x.getImageData(0, 0, c.width, c.height); } catch (e) { return; }
      f.resize(true);
    });
    f.resize = function (force) {
      var sz = size(canvas, hero);
      if (!sz && !force) return;
      sz = { cols: canvas.width, rows: canvas.height };
      em = emData && place(canvas);
      if (em) em.data = emData;
      var W = sz.cols, H = sz.rows, img = ctx.createImageData(W, H), px = img.data;
      var asp = W / H, t = seed, ys = hero ? 5.5 : 3.2;
      for (var j = 0; j < H; j++) {
        var fy = H - j - .5, v = fy / H;
        for (var i = 0; i < W; i++) {
          var u = (i + .5) / W;
          var qx = u * asp * .55 - t * .9, qy = v * ys + .35 * Math.sin(u * 2.1 + t * 1.7) + .25 * nz(u * 1.4 + t, 3.1);
          var band = ss(.28, .78, fbm(qx, qy));
          var r = ss(.16, 1.02, u + .08 * Math.sin(v * 3 + t * 2)); r = r * r * (3 - 2 * r);
          var gx = (u - .86) * asp * .6, gy = (v - .55 + .06 * Math.sin(t * 3)) * 1.4;
          var glow = Math.exp(-(gx * gx + gy * gy) * 2.2) * (.85 + .15 * Math.sin(t * 4));
          var val = Math.min(1, Math.max(0, (r * (.18 + .95 * band) + .45 * glow * band) * .86 - .04));
          if (em) val = emblemAt(em, i + .5, fy, val, band);
          val *= 4;
          var k = Math.floor(val); k = Math.min(k + (val - k >= b8(i + .5, fy) + .0078 ? 1 : 0), 4);
          var c = TONES[k], o = (j * W + i) * 4;
          px[o] = c[0]; px[o + 1] = c[1]; px[o + 2] = c[2]; px[o + 3] = 255;
        }
      }
      ctx.putImageData(img, 0, 0);
    };
    return f;
  }
  // ---- the emblem (home page hero only)
  var EM = window.BLSE_EMBLEM;
  function loadEmblem(done) {
    if (!EM) return;
    var img = new Image();
    img.onload = function () { done(img); };
    img.src = EM.src; // a data: URI, so WebGL may read it when the page is opened from file:// too
  }
  // where the emblem goes, in dither cells (y up): right of the text on wide screens; on narrower ones the
  // CSS gives it a slot above the heading (.hero-emblem), right-aligned. null: no emblem.
  function place(canvas) {
    var host = canvas.parentElement, hr = host.getBoundingClientRect();
    var W = hr.width, H = hr.height, cell = parseFloat(canvas.style.width) / canvas.width;
    if (!W || !H || !cell) return null;
    var ratio = EM.ratio, slot = host.querySelector('.hero-emblem'), sr = slot && slot.getBoundingClientRect();
    if (sr && sr.height) {
      var sh = sr.height;
      return { x: (sr.right - hr.left - sh * ratio * .5) / cell, y: canvas.height - (sr.top - hr.top + sh * .5) / cell, z: sh / EM.fill / cell, w: 1 };
    }
    var right = 0, rg = document.createRange();
    host.querySelectorAll('.masthead-inner > :not(.hero-emblem)').forEach(function (el) {
      // the text's own extent, not its box: the button row is a full-width flex box
      var parts = el.classList.contains('actions') ? el.children : [el];
      for (var i = 0; i < parts.length; i++) {
        var r;
        if (parts[i] === el) { rg.selectNodeContents(el); r = rg.getBoundingClientRect(); } else r = parts[i].getBoundingClientRect();
        if (r.width) right = Math.max(right, r.right - hr.left);
      }
    });
    var gapL = Math.max(40, W * .05), padR = Math.max(32, W * .06);
    var avail = W - right - gapL - padR, eh = Math.min(H * .8, avail / ratio);
    if (eh < 200) return null; // too cramped to read: the mark in the sidebar carries it
    return { x: (right + gapL + avail * .5) / cell, y: canvas.height - H * .5 / cell, z: eh / EM.fill / cell, w: 1 };
  }
  // the shader's emblem step, for the still frame
  function emblemAt(em, x, y, val, band) {
    var d = em.data, e = (x - em.x) / em.z, ey = (y - em.y) / em.z;
    var u = e / EM.aspect + .5, v = .5 - ey;
    if (u <= 0 || u >= 1 || v <= 0 || v >= 1) return val;
    var fx = u * d.width - .5, fy = v * d.height - .5, ix = Math.max(0, Math.floor(fx)), iy = Math.max(0, Math.floor(fy));
    var ax = Math.min(1, Math.max(0, fx - ix)), ay = Math.min(1, Math.max(0, fy - iy));
    var jx = Math.min(d.width - 1, ix + 1), jy = Math.min(d.height - 1, iy + 1), p = d.data, w = d.width;
    function at(c) {
      var a = p[(iy * w + ix) * 4 + c], b = p[(iy * w + jx) * 4 + c], g = p[(jy * w + ix) * 4 + c], h = p[(jy * w + jx) * 4 + c];
      return ((a + (b - a) * ax) * (1 - ay) + (g + (h - g) * ax) * ay) / 255;
    }
    var eh = em.z * EM.fill, dist = (at(1) - .5) * 2 * EM.span * eh, gap = Math.max(1.5, eh * .009);
    if (dist < 0) { var tn = Math.min(1, Math.max(0, (at(0) - .06) / .8)); return Math.min(1, Math.max(0, (.46 + .56 * tn + .08 * (band - .5)) * em.w)); }
    if (dist < gap) return val * (1 - em.w);
    return val * (1 - .86 * em.w * (1 - ss(gap, gap + eh * .14, dist)));
  }

  // canvas size in dither pixels; null when unchanged
  function size(canvas, hero) {
    var host = canvas.parentElement;
    var dpr = Math.min(window.devicePixelRatio || 1, 3);
    var cellDev = Math.max(2, Math.round((hero ? 3 : 2.5) * dpr));
    var cssCell = cellDev / dpr;
    var cols = Math.ceil(host.clientWidth / cssCell), rows = Math.ceil(host.clientHeight / cssCell);
    if (cols === canvas.width && rows === canvas.height && canvas.dataset.sized) return null;
    canvas.dataset.sized = '1';
    canvas.width = cols; canvas.height = rows;
    canvas.style.width = cols * cssCell + 'px';
    canvas.style.height = rows * cssCell + 'px';
    return { cols: cols, rows: rows };
  }
  function seedOf() { var seed = 0, key = location.pathname; for (var i = 0; i < key.length; i++) seed = (seed * 31 + key.charCodeAt(i)) % 997; return seed / 97; }

  function Field(canvas) {
    var hero = canvas.parentElement.classList.contains('hero');
    var seed = seedOf();
    var gl = null;
    try { gl = canvas.getContext('webgl', { antialias: false, alpha: false, preserveDrawingBuffer: false, powerPreference: 'low-power' }); } catch (e) {}
    if (!gl) return Still(canvas, hero, seed, 'no webgl');
    function sh(type, src) {
      var s = gl.createShader(type); gl.shaderSource(s, src); gl.compileShader(s);
      if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
      return s;
    }
    var prog;
    try {
      prog = gl.createProgram();
      gl.attachShader(prog, sh(gl.VERTEX_SHADER, VERT));
      gl.attachShader(prog, sh(gl.FRAGMENT_SHADER, FRAG));
      gl.linkProgram(prog);
      if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(prog));
    } catch (e) { return Still(canvas, hero, seed, e.message); }
    gl.useProgram(prog);
    var buf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, buf);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 3, -1, -1, 3]), gl.STATIC_DRAW);
    var loc = gl.getAttribLocation(prog, 'a');
    gl.enableVertexAttribArray(loc);
    gl.vertexAttribPointer(loc, 2, gl.FLOAT, false, 0, 0);
    var U = {
      res: gl.getUniformLocation(prog, 'u_res'),
      time: gl.getUniformLocation(prog, 'u_time'),
      hero: gl.getUniformLocation(prog, 'u_hero'),
      seed: gl.getUniformLocation(prog, 'u_seed'),
      em: gl.getUniformLocation(prog, 'u_em'),
      emi: gl.getUniformLocation(prog, 'u_emi')
    };
    gl.uniform4f(U.em, 0, 0, 1, 0);
    gl.uniform1f(U.hero, hero ? 1 : 0);
    gl.uniform1f(U.seed, seed); // each page gets its own field, the same one every visit

    var f = { canvas: canvas, gl: gl, visible: true, w: 0, h: 0 }, emOn = false, em = null, emT0 = -1;
    if (hero) loadEmblem(function (img) {
      if (f.dead) return;
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
      gl.pixelStorei(gl.UNPACK_COLORSPACE_CONVERSION_WEBGL, gl.NONE);
      try { gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGB, gl.RGB, gl.UNSIGNED_BYTE, img); } catch (e) { return; }
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      gl.uniform3f(U.emi, EM.aspect, EM.fill, EM.span);
      emOn = true;
      f.resize(true);
    });
    f.resize = function (force) {
      var sz = size(canvas, hero);
      if (sz) {
        gl.viewport(0, 0, sz.cols, sz.rows);
        gl.uniform2f(U.res, sz.cols, sz.rows);
      } else if (!force && !emOn) return;
      if (emOn) em = place(canvas); // the text can reflow (a font arriving) without the canvas changing size
      f.draw(f.last || 0);
    };
    f.draw = function (t) {
      f.last = t;
      if (em) {
        // the emblem develops out of the dither once, over 1.6 s; whole at once under reduced motion
        if (emT0 < 0) emT0 = t;
        var p = reduce.matches ? 1 : Math.min(1, (t - emT0) / 1.6);
        gl.uniform4f(U.em, em.x, em.y, em.z, em.w * p * p * (3 - 2 * p));
      }
      gl.uniform1f(U.time, t);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
    };
    canvas.addEventListener('webglcontextlost', function (e) { e.preventDefault(); canvas.classList.add('still'); f.dead = true; });
    return f;
  }

  var fields = [];
  for (var i = 0; i < canvases.length; i++) {
    var f = Field(canvases[i]);
    if (f) fields.push(f);
  }
  if (!fields.length) return;

  fields.forEach(function (f) { f.resize(); });
  // a window moved to a screen with another scale keeps its CSS size, so no resize event fires
  (function watchScale() {
    var mq = window.matchMedia('(resolution: ' + (window.devicePixelRatio || 1) + 'dppx)');
    var on = function () { if (mq.removeEventListener) mq.removeEventListener('change', on); fields.forEach(function (f) { f.resize(); }); watchScale(); };
    if (mq.addEventListener) mq.addEventListener('change', on);
  })();
  if (fields.every(function (f) { return f.dead; })) { var rt; window.addEventListener('resize', function () { clearTimeout(rt); rt = setTimeout(function () { fields.forEach(function (f) { f.resize(); }); }, 200); }); return; }
  var ro = 'ResizeObserver' in window ? new ResizeObserver(function () { fields.forEach(function (f) { f.resize(); }); }) : null;
  if (ro) fields.forEach(function (f) { ro.observe(f.canvas.parentElement); });
  else window.addEventListener('resize', function () { fields.forEach(function (f) { f.resize(); }); });

  if ('IntersectionObserver' in window) {
    var io = new IntersectionObserver(function (entries) {
      entries.forEach(function (e) {
        fields.forEach(function (f) { if (f.canvas.parentElement === e.target) f.visible = e.isIntersecting; });
      });
      kick();
    });
    fields.forEach(function (f) { io.observe(f.canvas.parentElement); });
  }

  var start = performance.now(), prev = 0, raf = 0;
  function frame(now) {
    raf = 0;
    if (reduce.matches || document.hidden) return;
    var any = false;
    if (now - prev >= 33) {
      prev = now;
      var t = (now - start) / 1000;
      fields.forEach(function (f) { if (f.visible && !f.dead) { f.draw(t); any = true; } });
    } else any = fields.some(function (f) { return f.visible && !f.dead; });
    if (any) raf = requestAnimationFrame(frame);
  }
  function kick() { if (!raf && !reduce.matches && !document.hidden) raf = requestAnimationFrame(frame); }
  document.addEventListener('visibilitychange', kick);
  if (reduce.addEventListener) reduce.addEventListener('change', kick);
  // under reduced motion the field rests on one frame, drawn by resize()
  kick();
})();
