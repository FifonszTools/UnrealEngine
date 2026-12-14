---
name: chaos-cloth-asset-conversion
description: "Convert a legacy UClothingAssetCommon on a SkeletalMesh into a new UChaosClothAsset, then bind it to skeletal mesh sections."
---

Workflow to convert legacy Chaos cloth to the new ChaosClothAsset format:
1. Call ListClothingAssets(SkeletalMeshPath) and locate entries where bRequiresMatchingLodIndex == false (those are legacy UClothingAssetCommon).
2. For each legacy asset, call ConvertClothingAssetCommonToChaosClothAsset(SkeletalMeshPath, ClothingAssetName, OutputPackagePath, AssetName). Pass OutputPackagePath as a content folder like "/Game/Cloth/" and AssetName as an empty string to use the default "CA_Converted_<source>" name.
3. The returned path points to a new UChaosClothAsset. Its embedded Dataflow graph has been baked from the legacy config; the source UClothingAssetCommon is referenced by the ClothingAssetImport node. Use that node's Reimport button to refresh the geometry after edits to the legacy asset.
4. To bind the new asset to skeletal mesh sections, call CreateClothingAsset(SkeletalMeshPath, NewClothAssetPath) to attach it, then AssignClothingToSection(...) for each desired LOD/section. Pass ClothingLodIndex equal to LodIndex because UChaosClothAsset-derived assets have bRequiresMatchingLodIndex == true.
5. Optionally call RemoveClothingFromSection(...) to unbind the legacy clothing once the new binding has been validated.
