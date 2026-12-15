// The WeChat mini game written by the Wasm packager (-WasmWeChat). To put the engine in a mini game of your own, copy
// unreal.js and the ue/ folder into it, add the "ue" subpackage to its game.json and call unreal.start as below.
var unreal = require('./unreal.js');

unreal.start({
  // the staged folder; its domain goes on the mini game's request and downloadFile allowlists (or turn on the debug mode)
  dataUrl: '%UE_DATA_URL%',
  glue: function () { return require('./ue/%UE_BINARY%.js'); },
  wasm: 'ue/%UE_BINARY%.wasm.br',
  onProgress: function (done, total) { console.log('[ue] data ' + Math.round(done * 100 / (total || 1)) + '%'); }
}).then(function () {
  console.log('[ue] the engine is running');
}, function (error) {
  console.error('[ue] the engine failed to start: ' + (error && error.stack || error));
});
