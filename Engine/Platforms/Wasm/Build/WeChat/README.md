# unreal.js: running Unreal Engine in a WeChat mini game (Wasm + WebGPU)

`unreal.js` is the mini game host library. It emulates the browser environment the engine expects, patches the differences
between WeChat WebGPU and browser WebGPU, downloads the data files, and starts the engine.
This folder is the template used by `-WasmWeChat` packaging: it is copied as a whole into `<stage>-WeChat/` and the
placeholders (`%UE_...%`) are filled in.

> **Prerequisite (Android only — specific WeChat build required):**
> WeChat WebGPU is Android-only (not available on iOS or in the WeChat DevTools simulator) and currently renders a black canvas
> on release WeChat 8.0.80. Testing **requires** the official WeChat 8.0.77 WebGPU test APK provided by WeChat's
> `webgpu_cpp_sdk`: [weixin_dev_0x28004dff.apk](https://devtools.wxqcloud.qq.com.cn/WechatWebDev/publish/android/weixin_dev_0x28004dff.apk).

## 1. Generating the mini game project

```bash
RunUAT.bat BuildCookRun -project=<uproject> -platform=Wasm -cookflavor=ASTC -clientconfig=Shipping -build -cook -stage -pak -iostore -package ^
  -WasmWeChat -WasmWeChatAppId=<your appid> -WasmWeChatDataUrl=https://cdn.example.com/game/
```

| Switch | Default | Effect |
|---|---|---|
| `-cookflavor=ASTC` | BC (desktop) | Cooks ASTC textures for mobile GPUs (`unreal.js` passes `-WebGPUASTC`); required for Android devices |
| `-WasmWeChat` | off | Builds with `-NoWasmProxyToPthread -WasmPthreadPoolSize=0` (mini games have no Workers with shared memory, so the engine runs single-threaded on the main thread); generates `<stage>-WeChat/` at the end of Package |
| `-WasmWeChatDataUrl=` | `http://127.0.0.1:8900/` | Where the data files are served from, i.e. the stage folder itself |
| `-WasmWeChatAppId=` | `touristappid` | Written to `project.config.json`; touristappid cannot preview on a device |

These switches can also be passed through `-AdditionalPackageOptions`. The mini game always loads `.wasm.br`: with
`-WasmNoBrotli`, packaging compresses the wasm for the mini game only. With `-skipbuild`, the binary must have been built with `-WasmWeChat`, otherwise packaging fails.

Generated project:

```
<stage>-WeChat/
├── game.js                 calls unreal.start (see section 3)
├── unreal.js               host library
├── game.json               landscape, declares the "ue" subpackage
├── project.config.json
└── ue/                     subpackage
    ├── game.js             subpackage entry (WeChat requires one in every subpackage)
    ├── <Game>-Wasm-Shipping.js       engine glue, lowered to ES2018
    └── <Game>-Wasm-Shipping.wasm.br  engine wasm (Brotli)
```

Open `<stage>-WeChat/` in WeChat DevTools, click **Preview** to generate a QR code, and scan it on an Android device
running the WeChat 8.0.77 test APK (the DevTools simulator does not support WebGPU). On first launch, the mini game stays on
WeChat's loading screen while downloading the staged data files; subsequent launches reuse the local cache.

## 2. Where the data files live

pak / ucas / utoc and other data files are **not** in the mini game package. At runtime they are downloaded from `dataUrl` into
the user data folder (`wx.env.USER_DATA_PATH/ue/`) and cached in `.cache.json` by each manifest entry's `sha1` and `size`
(unchanged files are skipped on subsequent launches; updated files re-download automatically; `deferred`-tier shader files are
skipped since the mini game always runs the forward tier). The `dataUrl` directory must serve:

- `wasm-manifest.json` and `UECommandLine.txt`
- every non-`deferred` file listed in the manifest (`Engine/` and `<Game>/Content/`)

Upload the stage folder (`<stage>/`, not `<stage>-WeChat/`) to a server or CDN. You may omit `<stage>/<Game>/Binaries/`
since `.wasm.br` is already bundled inside the mini game's `ue/` subpackage.

- Release: the `dataUrl` domain must be added to both the **request** and **downloadFile** domain allowlists in the mini game
  admin console.
- Development: on the PC run `Engine/Platforms/Wasm/Build/Tools/web/serve.py --root <stage> --port 8900`, on the phone run
  `adb reverse tcp:8900 tcp:8900`, and **enable debug mode** in the mini game (`···` menu in the top-right corner; otherwise
  `127.0.0.1` is blocked by the domain check).
- Switching servers later does not require re-running `BuildCookRun`: update `dataUrl` in `<stage>-WeChat/game.js`, upload
  the data files to the new server, and click **Preview** again in WeChat DevTools.

## 3. Integrating into your own mini game

1. Copy `unreal.js` and `ue/` into your project.
2. Declare the subpackage in `game.json`:

   ```json
   { "subpackages": [{ "name": "ue", "root": "ue/" }] }
   ```

3. Start the engine from `game.js`:

   ```js
   var unreal = require('./unreal.js');

   unreal.start({
     dataUrl: 'https://cdn.example.com/game/',
     glue: function () { return require('./ue/MyGame-Wasm-Shipping.js'); },
     wasm: 'ue/MyGame-Wasm-Shipping.wasm.br',
     onProgress: function (done, total) {
       console.log('Downloading ' + Math.round(done * 100 / total) + '%');
     }
   }).then(function (Module) {
     console.log('Engine started');
   }, function (error) {
     console.error('Startup failed: ' + error);
   });
   ```

`glue` is a function rather than a path: it is only called after the subpackage has loaded, and the relative path in `require`
is resolved against your own `game.js`, so `unreal.js` can live anywhere.

## 4. API

### `unreal.start(options)` → `Promise<Module>`

Resolves with the Emscripten `Module` once the engine's `main()` has returned and the main loop has been handed to
`requestAnimationFrame`; rejects if any step fails. Call it only once per mini game.

| Option | Required | Default | Description |
|---|---|---|---|
| `dataUrl` | yes | | Data file directory, ending in `/` (appended if missing) |
| `glue` | yes | | `function () { return require('./ue/<Game>-Wasm-Shipping.js'); }` |
| `wasm` | yes | | Path inside the package, `'ue/<Game>-Wasm-Shipping.wasm.br'` |
| `subpackage` | | `'ue'` | Subpackage containing the glue and wasm; pass `null` if they are in the main package |
| `args` | | `[]` | Extra engine command line arguments, e.g. `['-ExecCmds=stat fps']` |
| `maxDpr` | | `2` | Upper bound on canvas pixels per logical pixel; 2 on a 3x screen saves a lot of GPU |
| `language` | | `'zh-CN'` | `navigator.language` and `-WebBrowserLang` |
| `canvas` | | new | Canvas to render to; in a mini game the first `wx.createCanvas()` is the screen |
| `log` | | `console.log` | `function (text)`, receives engine output and `unreal.js` logs |
| `onProgress` | | none | `function (bytesDone, bytesTotal)`, data file download progress |

### Startup sequence

1. Emulate the browser environment (window, document, location, navigator, TextEncoder/Decoder, crypto,
   WebAssembly→WXWebAssembly, ...), dress the canvas up as the web page's `#canvas`, and forward touch events to the engine.
2. `wx.loadSubpackage(subpackage)`.
3. Read `wasm-manifest.json` and `UECommandLine.txt`, then download any missing or updated non-`deferred` data files (cached by `sha1` + `size`).
4. Create the WebGPU adapter and device and install the patches (section 5); the engine's adapter/device requests return
   them synchronously.
5. Load the glue, instantiate the wasm, start the engine.

### Engine arguments always appended

Appended after the contents of `UECommandLine.txt`:

```
-WasmInline -nothreading -onethread -nosound -NoLogThread
-WebGPUNoMobileDeferred -WebGPUNoSM5 -WebGPUSyncPipelines -WebGPURenderBundles=0 -WebGPUASTC
-WebWorkerThreads=2 -WebBrowserLang=<language> -resx=<canvas width> -resy=<canvas height> -windowed -ForceRes
```

followed by `options.args`.

## 5. WeChat WebGPU differences and how unreal.js handles them

Measured on the WeChat 8.0.77 test build for Android ([weixin_dev_0x28004dff.apk](https://devtools.wxqcloud.qq.com.cn/WechatWebDev/publish/android/weixin_dev_0x28004dff.apk)); WebGPU renders a black canvas on release 8.0.80.

| WeChat behavior | Handling |
|---|---|
| The adapter reports desktop-class limits but enforces the WebGPU spec default limits; objects over the limits are invalid and any command buffer using them is silently dropped | The adapter limits seen by the engine are capped to the spec defaults |
| No validation errors are reported (`popErrorScope` always returns null), so the engine cannot skip pipelines over the limits | Bind counts, dynamic buffer counts, workgroup size and shared memory are checked statically, and validation errors are reported the way browsers do |
| `setVertexBuffer` / `setIndexBuffer` without a size drop the whole command buffer | The size is filled in |
| Only the 3-argument `setBindGroup` is supported | 5-argument calls are converted to 3 arguments |
| Occlusion queries invalidate the command buffer | Queries are removed and results are always written as "visible" |
| Multiple render targets (MRT, e.g. Mobile BloomSetup with EyeAdaptation/SunShaft/DoF) invalidate the command buffer | Passes with more than one color attachment are reduced to the first attachment and their draws are skipped |
| Writes to 3D `rgb10a2unorm` storage textures have no effect (tonemapper LUT is black) | `rgba8unorm` is used instead |
| Copies to the canvas texture have no effect | Present draws a fullscreen triangle instead |
| The device cannot create resources before a context is configured, and it must be the game canvas | The game canvas is configured right after the device is created |
| No `createRenderPipelineAsync`; render bundles are unusable | Engine arguments `-WebGPUSyncPipelines -WebGPURenderBundles=0` |
| After returning to the foreground the canvas is no longer stretched and the image sits in the top-left corner | The canvas size is reset on `wx.onShow` |

## 6. Known limitations

- No audio (`-nosound`).
- Dynamic point lights do not work (LightGridInjectionCS needs 9 storage buffers, over the limit of 8, so it is skipped).
- Occlusion culling is effectively disabled.
- Sampled texture limit is 16; materials with many textures may be skipped.
- MRT render passes (`colorAttachments.length > 1`, such as Mobile BloomSetup with EyeAdaptation/SunShaft/DoF) have their draws skipped.
- `buffer.mapAsync` is unavailable, so readback features get no data.

## 7. Troubleshooting

- Stuck while loading: check the `log` output to see whether it stops at the subpackage, the manifest, the downloads or
  WebGPU. `request:fail` / `downloadFile:fail` usually means the domain is not in the allowlist, or **debug mode** is off during
  development.
- `ASM_CONSTS[emAsmAddr] is not a function`: the glue and wasm come from different builds (WeChat caches package files);
  repackage and clear the cache.
- Black screen while the engine runs: check the WeChat version (see section 5); a new black screen is usually an object over
  the limits, and the log will contain lines like `webgpu: over the device limits`.
