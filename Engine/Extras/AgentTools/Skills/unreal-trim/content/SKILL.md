---
name: unreal-trim-content
description: Cut an Unreal 5.9 game's cooked content to what it uses - cook scope, the exact used set from the asset read logger, never-read cuts with keep rules, redirects and stubs, and per-class levers for textures, meshes, audio, animation, effects, UI and fonts, data files and the map - with the run coverage each needs. Use after measuring content by class, folder and package. Triggers on phrases such as "cook less content", "remove unused assets", "smaller textures", "audio size", "what does the game actually load".
---

# Content: scope, the used set, and per-class levers

Content is usually most of the download. Work in this order: scope (1), the used set (2-3), substitutes (4), then classes
(5-12). Cook fresh after any config-level change (an incremental cook keeps every unchanged package, so a cut does not show;
one incremental cook after config changes also lost every script-language package). Check each scope change with the cook dry
run (`-CookList -showrejected -cookshowinstigators`, [measure 11](../measure/SKILL.md)) before a real cook.

## 1. Cook scope

- **Maps:** cook only the maps that ship (`MapsToCook`, `-map=`); a test or sample map pulls its whole closure.
- **Editor content:** `bSkipEditorContent=True` / `-SkipCookingEditorContent`; editor-only meshes and materials (gizmos, editor
  spheres, camera meshes, landscape preview grids) still cook when a startup package or a plugin's settings name them: find
  them in the cook list's instigators and never-cook their folders.
- **Never-cook folders:** `DirectoriesToNeverCook` for test, sample and development content. Use folders, with a trailing
  slash on plugin mounts (`/MyPlugin/Dev/`). Never put a plugin root in it (one cook failed in an asset reference restriction
  check), and never never-cook a folder that holds anything the used set needs (one list cut the sky).
- **Always-cook sources:** primary asset types marked always-cook in the Asset Manager settings, startup and management assets
  that hold hard references to catalogues, `DirectoriesToAlwaysCook`, and plugins whose settings always cook their own content.
  On one game about 20,000 packages came from two management assets. A plugin that always cooks its own content (a denoiser
  plugin's models: 100 MB in two projects) leaves only when the plugin is disabled.
- **Cultures and movies:** `+CulturesToStage=en` (only what ships), `InternationalizationPreset=English`, `bSkipMovies=True`
  for movies the game never plays.

## 2. The exact used set (cook what loads)

The biggest content lever for games with large catalogues: cook exactly the packages the game loads plus their hard
dependencies, and nothing reachable only through soft references.

1. Build the used set from rendered coverage runs with the asset read logger ([measure 10](../measure/SKILL.md)): every map,
   mode, menu, HUD state, loadout item, win and loss screen, plus several seeds. Native null-RHI runs are not enough for
   anything the renderer or the HUD loads.
2. Roots = the used set + what the game asks for by name or id (config, primary asset ids) + the soft-reference targets of
   what loads (so a soft-only reference does not lose its cook source) + whatever an ensure or a lookup on the startup path
   needs. With the 5.9 cook list files, pass roots with `-PackageListFile=<file>` (one package per line) and never-cook folders with `-NeverCookListFile=<file>`; without it, a project Asset Manager `ModifyCook` override
   or primary asset labels.
3. Cook with `-SkipSoftReferences`. Dry run first; then a fresh cook.
4. Verify: a coverage run whose logs have no "Couldn't find file for package", "Missing Dependency" (missing import or export),
   failed ensures on missing assets, or missing script classes. Counters that say 0 failed loads are not enough: one cook lost a
   map's World Partition actor content while the harness reported 0 failed package loads; the log's "Missing Dependency" lines
   showed it.
5. Regenerate the set when features or content change; every new sound or widget must be in a coverage run.

## 3. Never-read cuts (and why unread is not unused)

Packages no run read are candidates, not cuts. Keep, even when unread: soft targets of read packages and their closures, the
map's import closure, UI (unless a rendered HUD run covered it), engine content, script-language code packages, anything named
in config or in a code string, redirect targets, and identity content a short run may miss (victory screen sounds, death
paths). Then check the candidates against a **full-content, rendered reference build**: a set taken on a build that already
lacked a loader (water materials, a locomotion feature) says those are unread, and cutting them makes the gap permanent (one
player stood in the reference pose because the locomotion feature had never been cooked, and no read set could show it).
Script: `scripts/trim_usedset.py neverread` (with `--keep` rules).

## 4. Substitutes: redirects and stubs

- `[CoreRedirects]` applies at cook time (the cooker redirects each dependency before exploring it) and at run time. Forms that
  keep the original out of the cook: a `PackageRedirects` entry to a same-name stub package, or a `PackageRedirects` +
  `ObjectRedirects` pair to an existing cheap asset of the same class. An `ObjectRedirects` alone substitutes in the referencer
  but the original still cooks. `Removed=true` does nothing for soft references.
- Stubs: a 4x4 texture, a one-second silent wave, an empty Niagara system, a unit cube, made by an editor Python script into a
  project-owned folder. Never redirect `/Engine/` or engine-plugin content to project stubs: editor modules load it before the
  project mounts (a cook editor crashed).
- Check statically before landing: no `Removed` target is hard-imported by a kept package (a null where code dereferences it is
  a crash); stub class equals the original's class. Script: planned; check by hand meanwhile.

## 5. Textures

- **Caps per group, per platform:** `[<Platform> DeviceProfile] +TextureLODGroups=(Group=...,MaxLODSize=...,
  OptionalMaxLODSize=...)` for the cooking platform's profile. Only `MaxLODSize` acts in the cooker; the per-quality caps
  (`MaxLODSize_Low` ...) do not. A platform profile without groups inherits 16384 caps (one web cook would have shipped about
  440 MB of textures for a closure that fits in about 29 MB at mobile caps). Changing LOD settings re-keys the texture DDC (a
  full re-encode on the next cook).
- **Per texture:** `LODBias` keeps the exact mip chain and leaves the top mips out; `MaxTextureSize` resamples from the source
  (the new top mip is not the old mip 1: 36 % less fine detail on one set). A device-profile group `LODBias` also halves engine
  textures. Virtual textures ignore `MaxLODSize`. A shader that samples an explicit mip level must move it when the top goes.
- **Caps do not touch single-mip textures** (no mips: UI, some noise and data textures): list textures with one mip above
  128 px; fix them in their settings (one game had 12.4 MB of them, one a 4096x4096 noise texture nothing read).
- **Oodle Texture RDO:** project `[/Script/Engine.TextureEncodingProjectSettings] bFinalUsesRDO=True`, `FinalRDOLambda=30`, or
  per texture/group `LossyCompressionAmount`. A small, uniform encoding change; it makes BC blocks compressible (-57 % on BC5 and
  BC7 for one game). It breaks smooth painted gradients (4x4 block steps): keep low lambdas on skies and gradients, or ask.
- **Optional top mips** (`OptionalMaxLODSize` below `MaxLODSize`) go to optional containers: useful only with a loader that
  defers them and a game that does not read them before play ([delivery 3](../delivery/SKILL.md)).
- **What did not pay:** exact and near duplicates (under 1 % on one game), per-package overhead, transport codecs for desktop
  (WebP or JPEG at 0.44-0.72x the bytes need about 25 s of start-up CPU to re-encode BC; Basis ETC1S is too lossy and UASTC
  larger than RDO BC on desktop: revisit only for mobile browsers without BC). BC is about 1.7x ASTC bytes for the same
  textures; do not estimate a desktop or web cook from an Android one.
- Wanted mip sizes: `ListStreamingTextures` at fixed views tells which textures render below their cooked size (free-camera
  views miss close-ups: a candidate list, not a cut). Look check every cap ([validate](../validate/SKILL.md)).

## 6. Meshes

- Nanite data is not cooked for platforms without Nanite; check a desktop proxy is not carrying it (one Windows proxy cook had
  tree meshes of 3-6 MB each that were 0.1 MB on mobile).
- **MinLOD per platform:** `r.StaticMesh.MinLodQualityLevel` / `r.SkeletalMesh.MinLodQualityLevel` in the platform's
  `[SystemSettings]` or scalability sections, with `r.StaticMesh.StripMinLodDataDuringCooking=1` (and the skeletal one): LODs
  below MinLOD cook out on platforms without mesh LOD streaming. A look change: shots.
- **Distance fields:** `r.GenerateMeshDistanceFields` or per-mesh `DistanceFieldResolutionScale=0` where no reader reaches the
  mesh (far terrain beyond the global distance field: -5.9 MB on one game, no visible change). Software Lumen loses its input
  without them. A per-mesh cap can make a lower scale a no-op.
- **The Nanite fallback** is what hardware Lumen traces: a coarser fallback brightened one scene.
- **Collision:** convex data may be read at run time by gameplay (fire spread, navigation modifiers); NavCollision is needed with
  a dynamic navmesh; simplifying collision changes gameplay. Complex-as-simple on meshes no query uses complex collision for is
  safe (-2 MB on one game).
- Editor-only and never-read meshes nothing imports: cook scope (section 1).

## 7. Audio

- **Codec per platform:** measure the formats the platform decodes. On one web game the same waves were 48.0 MB in Bink Audio
  and 32.0 MB in RAD Audio (-33 %; RAD decodes at 0.41 ms per channel-second in wasm, Bink at 0.31). Audio data is already
  compressed: Brotli and store zlib do not shrink it, so its stored bytes are its download bytes.
- **Platform cook overrides** (quality modifier, sample rate per quality, sound-cue quality index, streaming threshold) act
  only when the platform's data-driven platform info names its settings section (`TargetSettingsIniSectionName`). RAD encodes
  only 48, 44.1, 32 and 24 kHz, and 24 kHz was not smaller than 32 kHz. Channel count cannot change at cook: redirect
  multichannel waves to stereo twins and 3D sources to mono assets.
- **Variations:** sets of numbered variations where the game plays one at random: keep K per set (2 for ambience spots, 3-4
  for footsteps and impacts) and redirect the rest to the kept ones; never trim identity sounds (weapons, hits, eliminations,
  victory, UI). "Loaded" is not "played": the lists cut only never-loaded waves and set members.
- Never-loaded waves (a lobby music pack in a game with no lobby): cook scope or the used set.
- A listening check for every audio row ([validate](../validate/SKILL.md)).

## 8. Animation

- Frame stripping per platform: `a.StripFramesOnCompression=1` and `a.StripOddFramesWhenFrameStripping=1` as CVars of the
  cooking platform's device profile (assets with frame stripping allowed). ACL error tolerances are per compression asset.
- Families the game never plays (emotes, vehicles, swimming, lobby idles, other skeletons' pets): redirect each sequence to a
  neutral one on the same skeleton with the same additive type; do not redirect anim blueprints, blend spaces or montages.
- **Always check locomotion with a visual shot of the character moving on the ground**: motion matching databases and
  locomotion layers live in feature plugins and data that no import map shows; a pass/fail gate never looked at poses.

## 9. Effects

- Niagara emitters prune at cook by the platform's quality level (`fx.Niagara.QualityLevel` in the platform's device profile
  CVars, the Niagara quality range in its `[SystemSettings]`, `fx.NiagaraAllowRuntimeScalabilityChanges=0`). GPU emitters are
  still cooked when `fx.NiagaraAllowGPUParticles=0` (a run-time switch): prune them at their source.
- Cascade systems still referenced by content keep the Cascade runtime; replace them only as content work.

## 10. UI, fonts, localization

- Composite fonts' fallback faces for scripts the game never shows (CJK, Arabic, Thai, emoji, monospace) are often the largest
  pak items (57 MB of a 106 MB pak on one game, 5 MB on another): leave them out with pak rules for Shipping, or redirect the
  faces; non-Latin text then draws as boxes. Check every HUD and menu screen. Some fallback faces exist twice (a cooked
  `.ufont` and a Slate `.ttf`).
- Localization: stage only the shipped cultures; the engine's English locres can go when the source strings are English
  (`[Staging] +DisallowedLocalizationTargets=Engine`); a game's own English locres too, if every string's source is the
  English text (check the HUD).
- ICU data: only with `bCompileICU=false`. The web platform already builds without ICU and leaves its data out of the paks
  (`BaseWasmPakFileRules.ini`): on the web the text lever is localization (`*.locres`) and fonts, not ICU.
- Slate editor styles (automation, launcher, docking, message log, tutorials, crash tracker) are never drawn by a game.
- HUD widgets: only rendered runs show what the HUD loads. Adding a soft-loaded config object or a UI director as a root
  changes behaviour unless everything it loads comes too (one HUD vanished): add a read set as a whole.

## 11. Data files and the pak

- Files a Shipping game never opens (tool data, reference drawings, JSON a binary replaced): audit every file read in the
  game's code, then an allow-list pak rule for Shipping ([snippets](../references/snippets.md)).
- Pak rule traps: in a chunked build every exclusion section needs `bOverrideChunkManifest=true` (or UAT skips it for
  chunk-assigned files); `*` matches inside one folder and `...` across folders; `+Files` match the file's source path, not a
  project-relative one; the first matching section wins; a Shipping-only rule is absent from a Development stage.
- Platform binary config files for other platforms, plugin descriptors and plugin config of plugins the binary does not
  enable, and the asset registry (it follows the package count) are pak items too.

## 12. The map

- Measure the map: World Partition cells, HLODs, landscape, foliage and instance data, navmesh, level instances (their
  content may escape the rules until they are broken into the level).
- Cut what the play area never sees: a play radius plus a vista ring, one HLOD layer, far foliage, rare props and vehicles, other
  biomes' ambient sound actors, loot sources the mode does not use. Bake procedural (PCG) output to instances if the PCG runtime
  should leave the binary.
- **Shadow-map textures from static lighting.** A map with built lighting stores the stationary lights' static shadows as
  shadow-map textures (`ShadowMapTexture2D`) inside its `<Map>_BuiltData` package, cooked with every mip, on every platform
  that supports distance-field shadows. **The 5.9 web cook drops them today:** `WasmPlatformProperties::
  SupportsDistanceFieldShadows()` is false, so `FShadowMap2D::Serialize` writes no texture when cooking for Wasm, and the web
  has no static shadows from stationary lights. The lever below saves no web bytes until that property turns true (then
  these bytes come back, and so does the lever); check the property in your branch before changing lighting for the web.
  Cost on desktop and mobile, measured on one engine's test maps: a template map's two shadow maps 89 KB, ordinary lit test maps a median of 22 KB and at most 5-10 MB, and a lightmap
  stress map 93-115 MB (bytes before Brotli, computed from size and format: DXT1, DXT5 when a texel uses 4 light channels).
  **Find the offenders:** `scripts/trim_report.py stage` lists `_BuiltData` packages under the class
  `MapBuildDataRegistry` (bucket "level") with their bytes; for the textures inside, load each `_BuiltData` package in the
  editor and list its `ShadowMapTexture2D` (and `LightMapTexture2D`) objects with size and format. **The lever** is per map
  and a look change, so the user decides: stationary lights that do not need precomputed shadows become movable
  (dynamic shadows, a frame-time cost), or the map is rebuilt with fewer or smaller shadow maps (a lower lightmap resolution,
  `bCastStaticShadow` off on meshes whose static shadow nobody sees). Dropping the textures without that
  leaves the map with **no static shadows from its stationary lights**. Re-measure after a lighting rebuild: the
  `_BuiltData` package changes as a whole.
- For the web, what is loaded before play depends on where play starts: starting where less is visible (an aircraft, a menu
  scene, a small start area) moves the rest out of the first download ([delivery 3](../delivery/SKILL.md)).

## 13. Advanced: generate instead of ship (project work, ask first)

When the game's own tools made content from small recipes (tiling textures, synthesized sound palettes, distance fields,
instance placements), shipping the recipe and generating at load can beat any codec: on one game 59.6 MB of the download came
from 0.61 MB of recipes, and procedural tiling textures alone took 44.8 MB off the store download. It costs load-time CPU and
memory (measure them; generation must not lengthen the load) and determinism work (the generated bytes must match on every
machine). Engine-side precalc can sometimes be re-derived the same way (distance fields rebuilt from compact codes). This is
code the project owns: propose it with numbers, do not start it unasked.
