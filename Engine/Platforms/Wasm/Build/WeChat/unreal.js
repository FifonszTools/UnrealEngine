// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Unreal Engine (Wasm, WebGPU) in a WeChat mini game.
//
//   const unreal = require('./unreal.js');
//   unreal.start({
//     dataUrl: 'https://cdn.example.com/game/',                       // the staged folder: wasm-manifest.json, UECommandLine.txt, the paks
//     glue: function () { return require('./ue/MyGame-Wasm-Shipping.js'); },
//     wasm: 'ue/MyGame-Wasm-Shipping.wasm.br'
//   });
//
// The engine runs single-threaded on the mini game's main thread (a -NoWasmProxyToPthread link, -WasmInline at run time): its main
// loop is the animation frame callback, its file reads are synchronous wx.getFileSystemManager() calls, and its WebGPU adapter and
// device are made here before it starts (its requests for them are answered synchronously). The game's data files are downloaded
// to the user directory once per start; the manifest handed to the engine names them by their wxfile:// paths.
//
// The rest of this file works around how the mini game's WebGPU differs from a browser's (tested on WeChat 8.0.77, Android): see
// the comment above each patch.
'use strict';

var G = GameGlobal;
var log = function (text) { console.log('[ue] ' + text); };

// ---------------------------------------------------------------- the browser the engine expects

function syncThen(value) {
  return {
    then: function (cb) { cb(value); return { catch: function () { return this; } }; },
    catch: function () { return this; }
  };
}

function Event(type, init) {
  this.type = type;
  this.detail = init ? init.detail : undefined;
  this.defaultPrevented = false;
}
Event.prototype.preventDefault = function () { this.defaultPrevented = true; };
Event.prototype.stopPropagation = function () {};

function CustomEvent(type, init) { Event.call(this, type, init); }
CustomEvent.prototype = Object.create(Event.prototype);
CustomEvent.prototype.constructor = CustomEvent;

function makeTarget(target) {
  var listeners = {};
  target.addEventListener = function (type, cb) { (listeners[type] = listeners[type] || []).push(cb); };
  target.removeEventListener = function (type, cb) {
    var list = listeners[type], index = list ? list.indexOf(cb) : -1;
    if (index >= 0) list.splice(index, 1);
  };
  target.dispatchEvent = function (event) {
    var list = (listeners[event.type] || []).slice();
    for (var i = 0; i < list.length; i++) {
      try { list[i](event); } catch (e) { log('listener for ' + event.type + ' threw: ' + e); }
    }
    return !event.defaultPrevented;
  };
  return target;
}

// The engine resolves the manifest's URLs with `new URL(url, location.href).href`; every URL it gets is absolute.
function URLShim(input, base) {
  var text = String(input);
  this.href = /^[a-z][a-z0-9+.-]*:/i.test(text) ? text : String(base || '') + text;
}

function utf8Decode(bytes) {
  var out = '', i = 0, n = bytes.length, c;
  while (i < n) {
    c = bytes[i++];
    if (c < 0x80) { out += String.fromCharCode(c); }
    else if (c < 0xe0) { out += String.fromCharCode(((c & 0x1f) << 6) | (bytes[i++] & 0x3f)); }
    else if (c < 0xf0) { out += String.fromCharCode(((c & 0x0f) << 12) | ((bytes[i++] & 0x3f) << 6) | (bytes[i++] & 0x3f)); }
    else {
      c = ((c & 0x07) << 18) | ((bytes[i++] & 0x3f) << 12) | ((bytes[i++] & 0x3f) << 6) | (bytes[i++] & 0x3f);
      out += String.fromCharCode(0xd800 + ((c - 0x10000) >> 10), 0xdc00 + ((c - 0x10000) & 0x3ff));
    }
  }
  return out;
}

function utf8Encode(text) {
  var out = [], i, c;
  for (i = 0; i < text.length; i++) {
    c = text.charCodeAt(i);
    if (c < 0x80) { out.push(c); }
    else if (c < 0x800) { out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f)); }
    else if (c >= 0xd800 && c < 0xdc00 && i + 1 < text.length) {
      c = 0x10000 + ((c - 0xd800) << 10) + (text.charCodeAt(++i) - 0xdc00);
      out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 0x3f), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    }
    else { out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f)); }
  }
  return new Uint8Array(out);
}

// A mini game takes a plain assignment; a browser has read-only window properties, where it throws
function setGlobal(name, value) {
  var own = Object.getOwnPropertyDescriptor(G, name);
  if (own && typeof own.set === 'function') return;   // a browser's window.location navigates when assigned
  try { G[name] = value; }
  catch (e) { try { Object.defineProperty(G, name, { value: value, writable: true, configurable: true }); } catch (e2) { /* keep the browser's */ } }
}

// Returns the game canvas, sized to the window at `maxDpr` canvas pixels per logical pixel, dressed as a page's #canvas
function setupGlobals(options) {
  var info = wx.getWindowInfo ? wx.getWindowInfo() : wx.getSystemInfoSync();
  var dpr = Math.min(info.pixelRatio || 1, options.maxDpr);
  var canvas = options.canvas || wx.createCanvas();
  canvas.width = Math.round(info.windowWidth * dpr);
  canvas.height = Math.round(info.windowHeight * dpr);
  makeTarget(canvas);
  // the glue's pointer-lock code toggles a class and the cursor code writes style.cursor: a mini game canvas has neither
  canvas.classList = { add: function () {}, remove: function () {}, toggle: function () {}, contains: function () { return false; } };
  if (!canvas.style) canvas.style = {};
  // A mini game canvas has no CSS size. The glue's WasmApplication_ResizeCanvas multiplies clientWidth by the canvas scale and
  // writes that back as the canvas size (NaN without it), and Emscripten's mouse events subtract getBoundingClientRect().
  var logicalWidth = Math.round(canvas.width / dpr), logicalHeight = Math.round(canvas.height / dpr);
  try {
    Object.defineProperty(canvas, 'clientWidth', { value: logicalWidth, writable: true, configurable: true });
    Object.defineProperty(canvas, 'clientHeight', { value: logicalHeight, writable: true, configurable: true });
  } catch (e) { canvas.clientWidth = logicalWidth; canvas.clientHeight = logicalHeight; }
  canvas.getBoundingClientRect = function () {
    return { x: 0, y: 0, left: 0, top: 0, right: logicalWidth, bottom: logicalHeight, width: logicalWidth, height: logicalHeight };
  };

  setGlobal('window', G);
  setGlobal('self', G);
  setGlobal('globalThis', G);
  makeTarget(G);
  setGlobal('Event', Event);
  setGlobal('CustomEvent', CustomEvent);
  // the mini game's own WebGPU uses DOMException (buffer.mapAsync rejects with a ReferenceError without it)
  function DOMExceptionShim(message, name) {
    this.message = message === undefined ? '' : String(message);
    this.name = name === undefined ? 'Error' : String(name);
    this.code = 0;
  }
  DOMExceptionShim.prototype.toString = function () { return this.name + ': ' + this.message; };
  setGlobal('DOMException', DOMExceptionShim);
  // the glue tests `gl instanceof WebGLRenderingContext`: a class nothing is an instance of
  function WebGLRenderingContextShim() {}
  if (typeof G.WebGLRenderingContext !== 'function') setGlobal('WebGLRenderingContext', WebGLRenderingContextShim);
  if (typeof G.WebGL2RenderingContext !== 'function') setGlobal('WebGL2RenderingContext', WebGLRenderingContextShim);
  setGlobal('URL', URLShim);
  var origin = (/^[a-z]+:\/\/[^/]+/i.exec(options.dataUrl) || ['http://localhost'])[0];
  setGlobal('location', {
    href: options.dataUrl + 'index.html', protocol: origin.split(':')[0] + ':', host: origin.replace(/^[a-z]+:\/\//i, ''),
    hostname: origin.replace(/^[a-z]+:\/\//i, '').split(':')[0], origin: origin, pathname: '/index.html', search: '', reload: function () {}
  });
  var device = wx.getDeviceInfo ? wx.getDeviceInfo() : {};
  setGlobal('navigator', {
    userAgent: 'Mozilla/5.0 (Linux; ' + (device.system || 'Android') + '; ' + (device.model || '') +
      ') AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0.0.0 Mobile Safari/537.36 MicroMessenger',
    vendor: 'Google Inc.', language: options.language, maxTouchPoints: 5, hardwareConcurrency: 8, deviceMemory: 8, onLine: true,
    gpu: null
  });
  setGlobal('document', makeTarget({
    querySelector: function (selector) { return selector === '#canvas' ? canvas : null; },
    getElementById: function (id) { return id === 'canvas' ? canvas : null; },
    getElementsByName: function () { return []; },
    createElement: function (tag) { return { tagName: tag, textContent: '' }; },
    head: { appendChild: function () {} },
    visibilityState: 'visible', hidden: false, pointerLockElement: null, title: '',
    hasFocus: function () { return true; },
    exitPointerLock: function () {}
  }));
  setGlobal('performance', { now: function () { return Date.now(); }, timeOrigin: Date.now() });
  var store = {};
  setGlobal('localStorage', {
    getItem: function (k) { return store[k] === undefined ? null : store[k]; },
    setItem: function (k, v) { store[k] = String(v); },
    removeItem: function (k) { delete store[k]; }
  });
  // the main thread of a mini game has WXWebAssembly only
  var WasmShim = {
    Memory: function (desc) { return new WXWebAssembly.Memory(desc); },
    instantiate: function (bytes, imports) { return WXWebAssembly.instantiate(bytes, imports); },
    validate: function () { return true; }
  };
  if (typeof WebAssembly !== 'undefined') {
    Object.keys(WebAssembly).forEach(function (key) { if (!(key in WasmShim)) WasmShim[key] = WebAssembly[key]; });
  }
  setGlobal('WebAssembly', WasmShim);
  ['open', 'close', 'focus', 'blur', 'stop', 'print'].forEach(function (name) { setGlobal(name, function () { return null; }); });
  setGlobal('matchMedia', function (query) {
    return { matches: /pointer:\s*coarse/.test(query), media: query,
      addEventListener: function () {}, removeEventListener: function () {}, addListener: function () {}, removeListener: function () {} };
  });
  setGlobal('screen', { width: canvas.width, height: canvas.height, availWidth: canvas.width, availHeight: canvas.height });
  setGlobal('URLSearchParams', function (search) {
    var params = {};
    String(search || '').replace(/^\?/, '').split('&').forEach(function (pair) {
      if (!pair) return;
      var parts = pair.split('=');
      params[decodeURIComponent(parts[0])] = parts.length > 1 ? decodeURIComponent(parts[1]) : '';
    });
    this.get = function (name) { return params[name] === undefined ? null : params[name]; };
    this.has = function (name) { return params[name] !== undefined; };
  });
  var TextDecoderShim = function () {};
  TextDecoderShim.prototype.decode = utf8Decode;
  setGlobal('TextDecoder', TextDecoderShim);
  var TextEncoderShim = function () {};
  TextEncoderShim.prototype.encode = utf8Encode;
  setGlobal('TextEncoder', TextEncoderShim);
  // Emscripten's random device; a mini game has no crypto
  setGlobal('crypto', { getRandomValues: function (array) {
    for (var i = 0; i < array.length; i++) array[i] = Math.floor(Math.random() * 256);
    return array;
  } });
  // no OPFS: the engine keeps its Saved directory in memory
  setGlobal('ueSavedInMemory', true);
  setGlobal('ueProfile', { poolSize: 1 });

  // WeChat stretches a canvas smaller than window x pixelRatio to the screen at first, but shows it 1:1 in the top left corner
  // once the mini game is back from the background. Setting the size again, even to the same value, stretches it again.
  wx.onShow(function () { var w = canvas.width, h = canvas.height; canvas.width = w; canvas.height = h; });

  log('canvas ' + canvas.width + 'x' + canvas.height + ' at ' + dpr + ' pixels per point (' + (device.model || info.model) + ')');
  return { canvas: canvas, dpr: dpr };
}

// Touches go to the canvas as the touch events Emscripten listens for (it iterates touches, changedTouches and targetTouches)
function setupInput(canvas) {
  function convert(list) {
    var out = [];
    for (var i = 0; i < (list || []).length; i++) {
      var t = list[i];
      out.push({ identifier: t.identifier, clientX: t.clientX, clientY: t.clientY, pageX: t.clientX, pageY: t.clientY,
        screenX: t.clientX, screenY: t.clientY, target: canvas });
    }
    return out;
  }
  function send(type) {
    return function (e) {
      var touches = convert(e.touches);
      canvas.dispatchEvent({
        type: type, touches: touches, targetTouches: touches, changedTouches: convert(e.changedTouches), target: canvas,
        timeStamp: e.timeStamp || Date.now(), ctrlKey: false, shiftKey: false, altKey: false, metaKey: false,
        preventDefault: function () {}, stopPropagation: function () {}
      });
    };
  }
  wx.onTouchStart(send('touchstart'));
  wx.onTouchMove(send('touchmove'));
  wx.onTouchEnd(send('touchend'));
  wx.onTouchCancel(send('touchcancel'));
}

// ---------------------------------------------------------------- the mini game's WebGPU

// The prototypes of the pass encoders (render, compute, render bundle), from throwaway objects
function passPrototypes(device) {
  var encoder = device.createCommandEncoder();
  var render = encoder.beginRenderPass({ colorAttachments: [] });
  var out = { encoder: Object.getPrototypeOf(encoder), render: Object.getPrototypeOf(render) };
  try { render.end(); } catch (e) { /* an empty pass may be invalid; only its prototype is wanted */ }
  var compute = encoder.beginComputePass();
  out.compute = Object.getPrototypeOf(compute);
  try { compute.end(); } catch (e) { /* */ }
  if (device.createRenderBundleEncoder) {
    try { out.bundle = Object.getPrototypeOf(device.createRenderBundleEncoder({ colorFormats: ['bgra8unorm'] })); } catch (e) { /* no bundles */ }
  }
  return out;
}

// The adapter reports desktop limits, but the device enforces the WebGPU spec defaults whatever it was asked for and reports
// (one encoder per case: 8 dynamic uniform buffers valid and 9 dropped, 8 storage buffers per stage and not 9, 4 storage
// textures and not 5, 16384 bytes of workgroup storage, 256 invocations). An object over a real limit is invalid, and so is
// every command buffer that uses it, silently. The adapter the engine gets reports the defaults, so it sizes things for them.
var LIMIT_CAPS = {
  maxTextureDimension1D: 8192, maxTextureDimension2D: 8192, maxTextureDimension3D: 2048, maxTextureArrayLayers: 256,
  maxBindGroups: 4, maxBindGroupsPlusVertexBuffers: 24, maxBindingsPerBindGroup: 1000,
  maxDynamicUniformBuffersPerPipelineLayout: 8, maxDynamicStorageBuffersPerPipelineLayout: 4,
  maxSampledTexturesPerShaderStage: 16, maxSamplersPerShaderStage: 16, maxStorageBuffersPerShaderStage: 8,
  maxStorageTexturesPerShaderStage: 4, maxUniformBuffersPerShaderStage: 12,
  maxUniformBufferBindingSize: 65536, maxStorageBufferBindingSize: 134217728, maxBufferSize: 268435456,
  maxVertexBuffers: 8, maxVertexAttributes: 16, maxVertexBufferArrayStride: 2048, maxInterStageShaderVariables: 16,
  maxColorAttachments: 8, maxColorAttachmentBytesPerSample: 32,
  maxComputeWorkgroupStorageSize: 16384, maxComputeInvocationsPerWorkgroup: 256,
  maxComputeWorkgroupSizeX: 256, maxComputeWorkgroupSizeY: 256, maxComputeWorkgroupSizeZ: 64, maxComputeWorkgroupsPerDimension: 65535
};
var LIMIT_FLOORS = { minUniformBufferOffsetAlignment: 256, minStorageBufferOffsetAlignment: 256 };

function capAdapterLimits(adapter) {
  var o = {};
  for (var k in adapter.limits) o[k] = adapter.limits[k];
  for (var c in LIMIT_CAPS) if (o[c] > LIMIT_CAPS[c]) o[c] = LIMIT_CAPS[c];
  for (var f in LIMIT_FLOORS) if (o[f] < LIMIT_FLOORS[f]) o[f] = LIMIT_FLOORS[f];
  // the limits live on the adapter or its prototype, as a getter or a value: an own property shadows either
  Object.defineProperty(adapter, 'limits', { configurable: true, enumerable: true, value: o });
}

// The device reports no validation error (popErrorScope always answers null), and the engine relies on those to leave out the
// pipelines a device cannot run (LightGridInjectionCS binds 9 storage buffers, Histogram uses 32768 bytes of workgroup storage,
// BitonicSort 512 invocations); using one drops the whole command buffer. So the objects over LIMIT_CAPS are found here and
// reported as a browser would: to the innermost open validation error scope, and as the rejection of the async pipeline calls.
// Only the counted limits are checked (bindings per stage, dynamic buffers, workgroup size and storage, vertex attributes).
function emulateLimitValidation(device) {
  if (typeof G.GPUValidationError === 'undefined') G.GPUValidationError = function GPUValidationError(message) { this.message = message; };
  var proto = Object.getPrototypeOf(device), C = LIMIT_CAPS, reported = 0, real = {};
  ['pushErrorScope', 'popErrorScope', 'createShaderModule', 'createBindGroupLayout', 'createPipelineLayout', 'createComputePipeline',
   'createRenderPipeline', 'createComputePipelineAsync', 'createRenderPipelineAsync'].forEach(function (n) { real[n] = proto[n]; });
  var scopes = function (d) { return d.__ueScopes || (d.__ueScopes = []); };
  proto.createShaderModule = function (desc) {
    var m = real.createShaderModule.apply(this, arguments);
    try { m.__ueCode = String(desc.code || ''); } catch (e) { /* */ }
    return m;
  };
  proto.pushErrorScope = function (filter) { scopes(this).push({ filter: filter, error: null }); return real.pushErrorScope.apply(this, arguments); };
  proto.popErrorScope = function () {
    var shadow = scopes(this).pop(), answer = real.popErrorScope.apply(this, arguments);
    return shadow && shadow.error ? Promise.resolve(answer).then(function (e) { return e || shadow.error; }, function () { return shadow.error; }) : answer;
  };
  var fail = function (d, obj, message) {
    try { obj.__ueInvalid = message; } catch (e) { /* */ }
    var st = scopes(d);
    for (var i = st.length - 1; i >= 0; i--) if (st[i].filter === 'validation') { st[i].error = st[i].error || new G.GPUValidationError(message); break; }
    if (reported++ < 20) log('webgpu: over the device limits, reported as a validation error: ' + message);
  };
  var tally = function (entries, t) {
    (entries || []).forEach(function (e) {
      var kind = e.buffer ? (e.buffer.type === 'storage' || e.buffer.type === 'read-only-storage' ? 'storage' : 'uniform') :
        e.texture || e.externalTexture ? 'sampled' : e.sampler ? 'sampler' : e.storageTexture ? 'storageTex' : 'other';
      if (e.buffer && e.buffer.hasDynamicOffset) t[kind === 'uniform' ? 'dynU' : 'dynS']++;
      [1, 2, 4].forEach(function (bit) { if (e.visibility & bit) { var s = t.stages[bit] = t.stages[bit] || {}; s[kind] = (s[kind] || 0) + 1; } });
    });
    return t;
  };
  var over = function (t) {
    var bad = [];
    if (t.dynU > C.maxDynamicUniformBuffersPerPipelineLayout) bad.push(t.dynU + ' dynamic uniform buffers');
    if (t.dynS > C.maxDynamicStorageBuffersPerPipelineLayout) bad.push(t.dynS + ' dynamic storage buffers');
    Object.keys(t.stages).forEach(function (bit) {
      var s = t.stages[bit], stage = { 1: 'vertex', 2: 'fragment', 4: 'compute' }[bit];
      [['uniform', 'maxUniformBuffersPerShaderStage'], ['storage', 'maxStorageBuffersPerShaderStage'], ['sampled', 'maxSampledTexturesPerShaderStage'],
       ['sampler', 'maxSamplersPerShaderStage'], ['storageTex', 'maxStorageTexturesPerShaderStage']].forEach(function (k) {
        if ((s[k[0]] || 0) > C[k[1]]) bad.push(stage + ' ' + s[k[0]] + ' ' + k[0]);
      });
    });
    return bad;
  };
  var newTally = function () { return { dynU: 0, dynS: 0, stages: {} }; };
  proto.createBindGroupLayout = function (desc) {
    var r = real.createBindGroupLayout.apply(this, arguments);
    try {
      r.__ueEntries = desc.entries;
      var bad = over(tally(desc.entries, newTally()));
      if (bad.length) fail(this, r, 'bind group layout "' + (desc.label || '') + '": ' + bad.join(', '));
    } catch (e) { /* */ }
    return r;
  };
  proto.createPipelineLayout = function (desc) {
    var r = real.createPipelineLayout.apply(this, arguments);
    try {
      var t = newTally(), bad = [], groups = desc.bindGroupLayouts || [];
      groups.forEach(function (g) { if (g && g.__ueInvalid) bad.push('an invalid bind group layout'); if (g) tally(g.__ueEntries, t); });
      if (groups.length > C.maxBindGroups) bad.push(groups.length + ' bind groups');
      bad = bad.concat(over(t));
      if (bad.length) fail(this, r, 'pipeline layout "' + (desc.label || '') + '": ' + bad.join(', '));
    } catch (e) { /* */ }
    return r;
  };
  // the size in bytes of a WGSL type as an array element (scalars, vectors, matrices, nested arrays; structs count 0)
  var sizeOf = function (type) {
    type = type.replace(/\s+/g, '');
    var m = /^array<(.+),(\d+)u?>$/.exec(type);
    if (m) return Number(m[2]) * sizeOf(m[1]);
    m = /^vec([234])<?(f32|u32|i32|f16)?>?([fuih])?$/.exec(type);
    if (m) { var w = (m[2] === 'f16' || m[3] === 'h') ? 2 : 4; return (m[1] === '3' ? 4 : Number(m[1])) * w; }
    if (/^(atomic<)?(f32|u32|i32)>?$/.test(type)) return 4;
    if (type === 'f16') return 2;
    m = /^mat(\d)x(\d)<?(f32)?>?f?$/.exec(type);
    if (m) return Number(m[1]) * (m[2] === '3' ? 4 : Number(m[2])) * 4;
    return 0;
  };
  var computeProblems = function (desc) {
    var bad = [];
    if (desc.layout && desc.layout !== 'auto' && desc.layout.__ueInvalid) bad.push('an invalid pipeline layout');
    var code = (desc.compute && desc.compute.module && desc.compute.module.__ueCode) || '', entry = desc.compute && desc.compute.entryPoint;
    if (code) {
      var at = entry ? code.indexOf('fn ' + entry + '(') : -1;
      var head = at >= 0 ? code.slice(Math.max(0, at - 200), at) : code;
      var ws = /@workgroup_size\(([^)]*)\)/g, m, last = null;
      while ((m = ws.exec(head))) last = m[1];
      if (last) {
        var dims = last.split(',').map(function (x) { return parseInt(x, 10); });
        if (dims.every(function (x) { return x > 0; })) {
          var n = dims.reduce(function (a, b) { return a * b; }, 1);
          if (n > C.maxComputeInvocationsPerWorkgroup) bad.push(n + ' invocations');
          if (dims[0] > C.maxComputeWorkgroupSizeX || (dims[1] || 1) > C.maxComputeWorkgroupSizeY || (dims[2] || 1) > C.maxComputeWorkgroupSizeZ) bad.push('workgroup size ' + dims.join('x'));
        }
      }
      var wg = /var<workgroup>\s*\w+\s*:\s*([^;]+);/g, bytes = 0;
      while ((m = wg.exec(code))) bytes += sizeOf(m[1]);
      if (bytes > C.maxComputeWorkgroupStorageSize) bad.push(bytes + ' bytes of workgroup storage');
    }
    return bad;
  };
  var renderProblems = function (desc) {
    var bad = [];
    if (desc.layout && desc.layout !== 'auto' && desc.layout.__ueInvalid) bad.push('an invalid pipeline layout');
    var attrs = 0;
    ((desc.vertex && desc.vertex.buffers) || []).forEach(function (b) { if (b && b.attributes) attrs += b.attributes.length; });
    if (attrs > C.maxVertexAttributes) bad.push(attrs + ' vertex attributes');
    return bad;
  };
  var label = function (desc, stage) { return '"' + (desc.label || '') + '" ' + ((desc[stage] && desc[stage].entryPoint) || ''); };
  proto.createComputePipeline = function (desc) {
    var r = real.createComputePipeline.apply(this, arguments);
    try { var bad = computeProblems(desc); if (bad.length) fail(this, r, 'compute pipeline ' + label(desc, 'compute') + ': ' + bad.join(', ')); } catch (e) { /* */ }
    return r;
  };
  proto.createRenderPipeline = function (desc) {
    var r = real.createRenderPipeline.apply(this, arguments);
    try { var bad = renderProblems(desc); if (bad.length) fail(this, r, 'render pipeline ' + label(desc, 'vertex') + ': ' + bad.join(', ')); } catch (e) { /* */ }
    return r;
  };
  var asyncReject = function (bad, what) {
    var message = what + ': ' + bad.join(', ');
    if (reported++ < 20) log('webgpu: over the device limits, async pipeline rejected: ' + message);
    return Promise.reject(typeof G.GPUPipelineError === 'function' ? new G.GPUPipelineError(message, { reason: 'validation' }) : new Error(message));
  };
  if (real.createComputePipelineAsync) proto.createComputePipelineAsync = function (desc) {
    var bad = []; try { bad = computeProblems(desc); } catch (e) { /* */ }
    return bad.length ? asyncReject(bad, 'compute pipeline ' + label(desc, 'compute')) : real.createComputePipelineAsync.apply(this, arguments);
  };
  if (real.createRenderPipelineAsync) proto.createRenderPipelineAsync = function (desc) {
    var bad = []; try { bad = renderProblems(desc); } catch (e) { /* */ }
    return bad.length ? asyncReject(bad, 'render pipeline ' + label(desc, 'vertex')) : real.createRenderPipelineAsync.apply(this, arguments);
  };
}

// Pass encoder calls the mini game gets wrong:
// - setVertexBuffer / setIndexBuffer without a size ("the rest of the buffer") drop the whole command buffer, silently.
// - setBindGroup has only the older (index, group, dynamicOffsets[]) form: handed the newer five-argument form, it takes the
//   whole heap view as the offsets and converts every element of it (minutes, gigabytes).
function fixPassEncoders(protos) {
  [protos.render, protos.compute, protos.bundle].forEach(function (proto) {
    if (!proto) return;
    var realBG = proto.setBindGroup;
    proto.setBindGroup = function (index, group, offsets, start, count) {
      if (arguments.length >= 5 && offsets && offsets.subarray) return realBG.call(this, index, group, Array.from(offsets.subarray(start, start + count)));
      return realBG.apply(this, arguments);
    };
    if (proto === protos.compute) return;
    var realVB = proto.setVertexBuffer, realIB = proto.setIndexBuffer;
    proto.setVertexBuffer = function (slot, buffer, offset, size) {
      if (!buffer) return realVB.apply(this, arguments);
      offset = offset || 0;
      return realVB.call(this, slot, buffer, offset, size === undefined || size === null ? buffer.size - offset : size);
    };
    proto.setIndexBuffer = function (buffer, format, offset, size) {
      offset = offset || 0;
      return realIB.call(this, buffer, format, offset, size === undefined || size === null ? buffer.size - offset : size);
    };
  });
}

// Occlusion queries (begin/endOcclusionQuery, resolveQuerySet) each void the whole command buffer. They are dropped, and each
// resolve writes "visible" for every query instead, so the engine's occlusion culling keeps everything.
function emulateOcclusionQueries(device, protos) {
  protos.render.beginOcclusionQuery = function () {};
  protos.render.endOcclusionQuery = function () {};
  var realBegin = protos.encoder.beginRenderPass;
  protos.encoder.beginRenderPass = function (desc) {
    if (desc && desc.occlusionQuerySet) { desc = Object.assign({}, desc); delete desc.occlusionQuerySet; }
    return realBegin.call(this, desc);
  };
  // the results are written with queue.writeBuffer, which needs COPY_DST: the engine makes its resolve buffers without it
  var deviceProto = Object.getPrototypeOf(device), realBuffer = deviceProto.createBuffer;
  deviceProto.createBuffer = function (desc) {
    if (desc && (desc.usage & 0x200) && !(desc.usage & 0x08)) desc = Object.assign({}, desc, { usage: desc.usage | 0x08 });
    return realBuffer.call(this, desc);
  };
  protos.encoder.resolveQuerySet = function (querySet, first, count, destination, destinationOffset) {
    var ones = new Uint32Array(count * 2);
    for (var i = 0; i < count; i++) ones[i * 2] = 1;
    device.queue.writeBuffer(destination, destinationOffset || 0, ones);
  };
}

// Multiple render targets (more than one color attachment, e.g. Mobile BloomSetup with EyeAdaptation/SunShaft/DoF) are not
// supported by the mini game's WebGPU and silently drop the whole command buffer. Keep only the first attachment and drop
// the pass's draws so the rest of the frame still renders.
function skipMultiRenderTargetPasses(protos) {
  var realBegin = protos.encoder.beginRenderPass;
  protos.encoder.beginRenderPass = function (desc) {
    var isMRT = desc && desc.colorAttachments && desc.colorAttachments.length > 1;
    var pass = realBegin.call(this, isMRT ? Object.assign({}, desc, { colorAttachments: [desc.colorAttachments[0]] }) : desc);
    if (isMRT) {
      var noop = function () {};
      pass.setPipeline = noop;
      pass.draw = noop;
      pass.drawIndexed = noop;
      pass.drawIndirect = noop;
      pass.drawIndexedIndirect = noop;
    }
    return pass;
  };
}

// Compute writes to 3D storage textures of rgb10a2unorm are dropped although the adapter reports texture-formats-tier1 (the
// tonemapper's LUT stayed black, so every frame was). Those textures, their views, the shaders' declarations and the bind group
// layouts use rgba8unorm instead. Only the 3D case: rg11b10ufloat storage targets are render targets too.
function swapTierOneStorageFormats(device) {
  var FROM = 'rgb10a2unorm', TO = 'rgba8unorm';
  var proto = Object.getPrototypeOf(device);
  var realTexture = proto.createTexture, realModule = proto.createShaderModule, realLayout = proto.createBindGroupLayout;
  proto.createTexture = function (desc) {
    var swap = desc && (desc.usage & 0x08) && desc.dimension === '3d' && desc.format === FROM;
    if (swap) {
      desc = Object.assign({}, desc, { format: TO });
      if (desc.viewFormats) desc.viewFormats = desc.viewFormats.map(function (f) { return f === FROM ? TO : f; });
    }
    var texture = realTexture.call(this, desc);
    if (swap) { try { texture.__ueSwap = true; } catch (e) { /* */ } }
    return texture;
  };
  var textureProto = Object.getPrototypeOf(realTexture.call(device, { size: [1, 1], format: 'rgba8unorm', usage: 0x04 }));
  var realView = textureProto.createView;
  textureProto.createView = function (desc) {
    if (this.__ueSwap && desc && desc.format === FROM) desc = Object.assign({}, desc, { format: TO });
    return realView.call(this, desc);
  };
  proto.createShaderModule = function (desc) {
    if (desc && typeof desc.code === 'string' && desc.code.indexOf('texture_storage_3d<' + FROM) >= 0) {
      desc = Object.assign({}, desc, { code: desc.code.split('texture_storage_3d<' + FROM).join('texture_storage_3d<' + TO) });
    }
    return realModule.call(this, desc);
  };
  var swapped = function (e) { return e.storageTexture && e.storageTexture.viewDimension === '3d' && e.storageTexture.format === FROM; };
  proto.createBindGroupLayout = function (desc) {
    if (desc && desc.entries && desc.entries.some(swapped)) {
      desc = Object.assign({}, desc, { entries: desc.entries.map(function (e) {
        return swapped(e) ? Object.assign({}, e, { storageTexture: Object.assign({}, e.storageTexture, { format: TO }) }) : e;
      }) });
    }
    return realLayout.call(this, desc);
  };
}

// The engine presents with copyTextureToTexture(back buffer -> canvas texture); the mini game ignores copies into the canvas
// texture. The back buffer is drawn onto it with a full-screen triangle instead.
function presentByDrawing(device, canvas, protos) {
  var contextProto = Object.getPrototypeOf(canvas.getContext('webgpu'));
  var realGet = contextProto.getCurrentTexture;
  contextProto.getCurrentTexture = function () {
    var t = realGet.apply(this, arguments);
    try { t.__ueCanvas = true; } catch (e) { /* */ }
    return t;
  };
  var module = device.createShaderModule({ code:
    '@group(0) @binding(0) var src: texture_2d<f32>;\n' +
    '@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {\n' +
    '  var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));\n' +
    '  return vec4f(p[i], 0.0, 1.0);\n' +
    '}\n' +
    '@fragment fn fs(@builtin(position) pos: vec4f) -> @location(0) vec4f {\n' +
    '  return vec4f(textureLoad(src, vec2i(pos.xy), 0).rgb, 1.0);\n' +
    '}\n' });
  var pipelines = {};
  var realCopy = protos.encoder.copyTextureToTexture;
  protos.encoder.copyTextureToTexture = function (from, to) {
    if (!to || !to.texture || !to.texture.__ueCanvas) return realCopy.apply(this, arguments);
    var format = to.texture.format || 'bgra8unorm';
    var pipeline = pipelines[format] || (pipelines[format] = device.createRenderPipeline({
      layout: 'auto',
      vertex: { module: module, entryPoint: 'vs' },
      fragment: { module: module, entryPoint: 'fs', targets: [{ format: format }] }
    }));
    var pass = this.beginRenderPass({ colorAttachments: [{ view: to.texture.createView(), loadOp: 'clear', clearValue: { r: 0, g: 0, b: 0, a: 1 }, storeOp: 'store' }] });
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, device.createBindGroup({ layout: pipeline.getBindGroupLayout(0), entries: [{ binding: 0, resource: from.texture.createView() }] }));
    pass.draw(3);
    pass.end();
  };
}

// The adapter and the device, made before the engine starts; the engine's own requests for them get these, synchronously
async function makeDevice(canvas) {
  var gpu = wx.getGPU && wx.getGPU();
  if (!gpu) throw new Error('this WeChat has no WebGPU (wx.getGPU)');
  var adapter = await gpu.requestAdapter();
  if (!adapter) throw new Error('requestAdapter() returned null');
  capAdapterLimits(adapter);
  // Everything the adapter offers: the engine computes its device limits from the adapter and builds its pipeline layouts for
  // them. The limits go in as a plain object (requiredLimits reads own properties only).
  var features = [], limits = {};
  if (adapter.features && adapter.features.forEach) adapter.features.forEach(function (f) { features.push(f); });
  for (var name in adapter.limits) limits[name] = adapter.limits[name];
  var attempts = [{ requiredFeatures: features, requiredLimits: limits }, { requiredLimits: limits }, { requiredFeatures: features }, {}];
  var device = null;
  for (var i = 0; i < attempts.length && !device; i++) {
    try { device = await adapter.requestDevice(attempts[i]); } catch (e) { log('webgpu: requestDevice [' + Object.keys(attempts[i]) + '] failed: ' + e); }
  }
  if (!device) throw new Error('requestDevice() failed');
  // The device makes no resources before a canvas context has been configured with it, and it must be the game canvas: a
  // device first configured on an off-screen canvas never shows on screen. The engine configures this same context again.
  canvas.getContext('webgpu').configure({ device: device, format: gpu.getPreferredCanvasFormat(), alphaMode: 'opaque' });

  var protos = passPrototypes(device);
  fixPassEncoders(protos);
  emulateOcclusionQueries(device, protos);
  skipMultiRenderTargetPasses(protos);
  swapTierOneStorageFormats(device);
  emulateLimitValidation(device);
  presentByDrawing(device, canvas, protos);

  G.navigator.gpu = {
    requestAdapter: function () { return syncThen(adapter); },
    getPreferredCanvasFormat: function () { return gpu.getPreferredCanvasFormat(); }
  };
  adapter.requestDevice = function () { return syncThen(device); };
  return device;
}

// ---------------------------------------------------------------- files

function request(url) {
  return new Promise(function (resolve, reject) {
    wx.request({
      url: url, timeout: 30000,
      success: function (res) { res.statusCode === 200 ? resolve(res.data) : reject(new Error(url + ' -> HTTP ' + res.statusCode)); },
      fail: function (e) { reject(new Error(url + ': ' + (e && e.errMsg || e))); }
    });
  });
}

function download(url, filePath) {
  return new Promise(function (resolve, reject) {
    wx.downloadFile({
      url: url, filePath: filePath, timeout: 600000,
      success: function (res) { res.statusCode === 200 ? resolve(res) : reject(new Error(url + ' -> HTTP ' + res.statusCode)); },
      fail: function (e) { reject(new Error(url + ': ' + (e && e.errMsg || e))); }
    });
  });
}

// The staged data files, cached in the user directory by manifest sha1 + size. Deferred-tier shader files are skipped because
// the mini game always runs the forward tier (-WebGPUNoMobileDeferred). Returns the manifest the engine gets (wxfile:// paths).
async function fetchGameFiles(dataUrl, manifest, onProgress) {
  var fs = wx.getFileSystemManager();
  var root = wx.env.USER_DATA_PATH + '/ue/';
  var cacheFile = root + '.cache.json';
  var cache = {};
  try { cache = JSON.parse(fs.readFileSync(cacheFile, 'utf8')); } catch (e) { /* first run or corrupt */ }
  var entries = manifest.filter(function (entry) { return entry.tier !== 'deferred'; });
  var total = 0, done = 0, out = [], dirty = false;
  entries.forEach(function (entry) { total += entry.size || 0; });
  for (var i = 0; i < entries.length; i++) {
    var entry = entries[i], filePath = root + entry.url;
    var cached = false;
    if (entry.sha1 && cache[entry.url] === entry.sha1) {
      try { cached = fs.statSync(filePath).size === entry.size; } catch (e) { /* missing */ }
    }
    if (!cached) {
      fs.mkdirSync(filePath.slice(0, filePath.lastIndexOf('/')), true);
      await download(dataUrl + entry.url, filePath);
      if (entry.sha1) { cache[entry.url] = entry.sha1; dirty = true; }
    }
    done += entry.size || 0;
    onProgress(done, total);
    out.push({ path: entry.path, url: filePath, size: entry.size, late: !!entry.late });
  }
  if (dirty) {
    try { fs.mkdirSync(root, true); fs.writeFileSync(cacheFile, JSON.stringify(cache), 'utf8'); } catch (e) { /* */ }
  }
  return out;
}

function splitArgs(text) {
  var out = [], current = '', quoted = false;
  for (var i = 0; i < text.length; i++) {
    var c = text[i];
    if (c === '"') quoted = !quoted;
    else if (!quoted && /\s/.test(c)) { if (current) { out.push(current); current = ''; } }
    else current += c;
  }
  if (current) out.push(current);
  return out;
}

// ---------------------------------------------------------------- start

// options:
//   dataUrl      the staged folder, ending in '/': wasm-manifest.json, UECommandLine.txt and the files the manifest lists. Its
//                domain must be on the mini game's request and download allowlists (or the debug mode be on)
//   glue         a function that returns the engine's glue, require('./ue/<Game>-Wasm-Shipping.js'): called after the subpackage loads
//   wasm         the engine's wasm in the package, 'ue/<Game>-Wasm-Shipping.wasm.br'
//   subpackage   the subpackage that holds the glue and the wasm ('ue'; null when they are in the main package)
//   args         more engine command line arguments
//   maxDpr       canvas pixels per logical pixel (2)
//   language     navigator.language ('zh-CN')
//   canvas       the canvas to draw on (the mini game's first wx.createCanvas() is the screen)
//   log          function(text) for the engine's output and this file's (console.log)
//   onProgress   function(bytesDone, bytesTotal) while the data files download
// Returns a promise for the emscripten Module once the engine has started; it rejects when the start fails.
async function start(options) {
  options = Object.assign({ subpackage: 'ue', args: [], maxDpr: 2, language: 'zh-CN', onProgress: function () {} }, options);
  if (!options.dataUrl || !options.glue || !options.wasm) throw new Error('unreal.start: dataUrl, glue and wasm are required');
  if (!/\/$/.test(options.dataUrl)) options.dataUrl += '/';
  if (options.log) log = options.log;

  var view = setupGlobals(options), canvas = view.canvas;
  setupInput(canvas);
  if (options.subpackage) {
    await new Promise(function (resolve, reject) {
      wx.loadSubpackage({ name: options.subpackage, success: resolve, fail: function (e) { reject(new Error('loadSubpackage(' + options.subpackage + '): ' + (e && e.errMsg || e))); } });
    });
  }
  var manifest = await request(options.dataUrl + 'wasm-manifest.json');
  if (typeof manifest === 'string') manifest = JSON.parse(manifest);
  var commandLine = splitArgs(String(await request(options.dataUrl + 'UECommandLine.txt')));
  var wasmManifest = await fetchGameFiles(options.dataUrl, manifest, options.onProgress);
  await makeDevice(canvas);

  var args = commandLine.concat([
    // one thread, the main loop on animation frames, no audio (the mini game has no Web Audio worklet)
    '-WasmInline', '-nothreading', '-onethread', '-nosound', '-NoLogThread',
    // the mobile forward renderer, the pipelines made synchronously (there is no createRenderPipelineAsync), no render bundles,
    // ASTC textures (the phones have no BC)
    '-WebGPUNoMobileDeferred', '-WebGPUNoSM5', '-WebGPUSyncPipelines', '-WebGPURenderBundles=0', '-WebGPUASTC',
    '-WebWorkerThreads=2', '-WebBrowserLang=' + options.language,
    '-resx=' + canvas.width, '-resy=' + canvas.height, '-windowed', '-ForceRes',
    '-UERunTimeOrigin=' + (G.performance.timeOrigin / 1000).toFixed(3)
  ], options.args);

  // an instantiation failure or an abort before the glue's promise settles, which emscripten would leave pending
  var fail;
  var failed = new Promise(function (resolve, reject) { fail = reject; });
  var Module = {
    canvas: canvas,
    canvasScale: view.dpr,
    arguments: args,
    wasmManifest: wasmManifest,
    // main() returns at once (the engine runs on animation frames): the runtime must stay
    noExitRuntime: true,
    print: function (text) { log(text); },
    printErr: function (text) { log(text); },
    locateFile: function (file) { return options.wasm.slice(0, options.wasm.lastIndexOf('/') + 1) + file; },
    instantiateWasm: function (imports, done) {
      WXWebAssembly.instantiate(options.wasm, imports).then(function (result) { done(result.instance, result.module); },
        function (error) { log('instantiating ' + options.wasm + ' failed: ' + error); fail(new Error('instantiating ' + options.wasm + ' failed: ' + error)); });
      return {};
    },
    onAbort: function (what) { log('abort: ' + what); fail(new Error('abort: ' + what)); }
  };
  G.Module = Module;
  await Promise.race([options.glue()(Module), failed]);
  return Module;
}

module.exports = { start: start };
