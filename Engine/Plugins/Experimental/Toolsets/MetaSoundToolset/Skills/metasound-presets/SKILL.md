---
name: metasound-presets
description: "Making and retuning MetaSound presets: find a MetaSound, make a preset of it, change its input defaults, save. Use when the user wants a variation of an existing sound rather than a new graph."
---

## A preset retunes, it does not rebuild
A preset inherits its whole graph from a parent MetaSound. All it can change is the defaults of the
parent's graph inputs. If the request needs different behaviour rather than different values, a preset
cannot deliver it -- say so rather than working around it.

## Making a new preset
1. FindMetaSoundAssets with terms from the request, such as "loop" or "random". Each result says
   whether it is a patch or a source, and whether it is itself a preset.
2. CreateSourcePresetBuilder for a source, CreatePatchPresetBuilder for a patch, passing the result's
   AssetPath and a builder name of your choosing. The returned Inputs are everything the preset can
   change, with their current defaults. Read them rather than guessing input names.
3. SetDefaults on that builder. For a graph input leave Node empty and put the input's name in Pin.
   Values are text parsed against the input's type: "0.5", "true", an asset path; arrays as JSON.
4. BuildToAsset to write the preset as a new asset in the user's project.

## Retuning an existing preset
AttachBuilderToAsset on it with Page "Default", SetDefaults, then CommitBuilderToAsset to save in place.
BuildToAsset on an attached builder writes a copy instead. DetachBuilderFromAsset when finished;
uncommitted edits are lost.

## Refusals are rules
Some editors only accept a preset whose parent chain ends at a MetaSound that ships with the engine.
There, FindMetaSoundAssets lists only valid parents, and the creators and AttachBuilderToAsset refuse
anything else. Pick another search result rather than retrying the refused one.
