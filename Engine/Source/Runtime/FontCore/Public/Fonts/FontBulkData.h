// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Object.h"

#if WITH_EDITORONLY_DATA
#include "Serialization/BulkData.h"
#endif

#include "FontBulkData.generated.h"

#if WITH_EDITORONLY_DATA

/**
 * Font data of packages saved before font face assets (FEditorObjectVersion::AddedFontFaceAssets). Only FFontData's editor-only
 * BulkDataPtr_DEPRECATED refers to it, and cooked FFontData doesn't serialize that, so cooked data never holds one. UFont::PostLoad
 * upgrades runtime fonts that have one to a font face asset.
 */
UCLASS(MinimalAPI, ScriptPackage=SlateCore)
class UFontBulkData : public UObject
{
	GENERATED_BODY()

public:
	/** Default constructor */
	UFontBulkData();

	/** Construct the bulk font data from the given file */
	void Initialize(const FString& InFontFilename);

	/** Construct the bulk font data from the given data */
	void Initialize(const void* const InFontData, const int64 InFontDataSizeBytes);

	/** Locks the bulk font data and returns a read-only pointer to it */
	const void* Lock(int64& OutFontDataSizeBytes) const;

	/** Unlock the bulk font data, after which point the pointer returned by Lock no longer is valid */
	void Unlock();

	/** Returns the size of the bulk data in bytes */
	int64 GetBulkDataSize() const;

	// UObject interface
	virtual void Serialize(FArchive& Ar) override;

private:
	/** Internal bulk data */
	FByteBulkData BulkData;

	/** Critical section to prevent concurrent access when locking the internal bulk data */
	mutable FCriticalSection CriticalSection;
};

#endif // WITH_EDITORONLY_DATA
