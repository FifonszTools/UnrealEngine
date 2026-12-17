// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_COMPILER || defined(__INTELLISENSE__)

#include "AutoRTFM/Defines.h"
#include "VerseAssetReflection.h"
#include "SolarisStringKey.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/SourceProject/SourceProject.h"

class FSolarisRuntime;

namespace Verse::Assets
{

class AUTORTFM_DISABLE FKnownAssetTypes
{
public:
	virtual ~FKnownAssetTypes() = default;

	virtual uLang::CUTF8String GenerateAssetManifest(
		const TArray<FAssetData>& BinaryAssets,
		const uLang::CUTF8String& PackageName,
		const uLang::CSourcePackage::SSettings& Settings,
		const bool bRequiresInternalAPI,
		TSet<uLang::CUTF8String>& OutDependencyPackages,
		TSet<FSoftObjectPath>& OutClassImports,
		uLang::CUTF8String& OutDigestNotes) const = 0;

	virtual void Refresh(FSolarisRuntime& Runtime) = 0;

	virtual void RegisterAssetReflectionOverride(Verse::AssetReflection::IOverride* Override) = 0;
	virtual void UnregisterAssetReflectionOverride(Verse::AssetReflection::IOverride* Override) = 0;

	virtual void RegisterInstancedAssetReflection(Verse::AssetReflection::IInstancedAsset* InstancedAsset) = 0;
	virtual void UnregisterInstancedAssetReflection(Verse::AssetReflection::IInstancedAsset* InstancedAsset) = 0;

	static TUniquePtr<FKnownAssetTypes> MakeInstance();
};

} // namespace Verse::Assets
#endif // WITH_VERSE_COMPILER || defined(__INTELLISENSE__)
