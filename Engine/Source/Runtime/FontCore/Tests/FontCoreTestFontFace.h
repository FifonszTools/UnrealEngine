// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Fonts/CompositeFont.h"
#include "Fonts/FontFaceInterface.h"
#include "UObject/Object.h"

#include "FontCoreTestFontFace.generated.h"

/**
 * A font face object for the FontCore tests. The font code takes a face's file, loading policy and distance field settings
 * from an object that implements IFontFaceInterface, and outside these tests only UFontFace in Engine does.
 * FontCore.Build.cs keeps Tests/ out of FontCore itself, so this class exists only in the tests.
 */
UCLASS()
class UFontCoreTestFontFace : public UObject, public IFontFaceInterface
{
	GENERATED_BODY()

public:
	/** The font file the face loads lazily */
	FString FontFilename;

	/** Bitmap, or one of the distance field modes with its px/em resolution */
	FFontRasterizationSettings RasterizationSettings;

#if WITH_EDITORONLY_DATA
	virtual void InitializeFromBulkData(const FString& InFilename, const EFontHinting InHinting, const void* InBulkDataPtr, const int32 InBulkDataSizeBytes) override {}
#endif

	virtual const FString& GetFontFilename() const override { return FontFilename; }
	virtual EFontHinting GetHinting() const override { return EFontHinting::Default; }
	virtual EFontLoadingPolicy GetLoadingPolicy() const override { return EFontLoadingPolicy::LazyLoad; }
	virtual EFontLayoutMethod GetLayoutMethod() const override { return EFontLayoutMethod::Metrics; }
	virtual bool IsAscendOverridden() const override { return false; }
	virtual int32 GetAscendOverriddenValue() const override { return 0; }
	virtual bool IsDescendOverridden() const override { return false; }
	virtual int32 GetDescendOverriddenValue() const override { return 0; }

	/** No data in memory, so the font cache loads the face from FontFilename */
	virtual FFontFaceDataConstRef GetFontFaceData() const override { return EmptyFaceData; }

	virtual FFontRasterizationSettings GetRasterizationSettings() const override { return RasterizationSettings; }

private:
	FFontFaceDataConstRef EmptyFaceData = FFontFaceData::MakeFontFaceData();
};
