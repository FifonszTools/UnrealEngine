// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	UCurveLinearColorAtlas.cpp
=============================================================================*/

#include "Curves/CurveLinearColorAtlas.h"
#include "Curves/CurveLinearColor.h"
#include "UObject/ObjectEditorOptionalSupport.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CurveLinearColorAtlas)


UCurveLinearColorAtlas::UCurveLinearColorAtlas(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Filter = TextureFilter::TF_Bilinear;
	SRGB = false;
	AddressX = TA_Clamp;
	AddressY = TA_Clamp;
	CompressionSettings = TC_HDR;
}

#if WITH_EDITORONLY_DATA
FGuid UCurveLinearColorAtlas::BuildLightingGuid()
{
	return BuildLightingGuidFromHash();
}

void UCurveLinearColorAtlas::PostInitProperties()
{
	Super::PostInitProperties();

	if (!HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
	{
		// A load reuses this object for the saved one of the same name
		EditorOnlyData = UE::EditorOptional::CreateEditorOptionalObject<UCurveLinearColorAtlasEditorOnlyData>(this);
	}
}

void UCurveLinearColorAtlas::DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass)
{
	Super::DeclareConstructClasses(OutConstructClasses, SpecificSubclass);
	OutConstructClasses.Add(FTopLevelAssetPath(UCurveLinearColorAtlasEditorOnlyData::StaticClass()));
}

void UCurveLinearColorAtlas::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	if (Ar.IsLoading() && !GradientCurves_DEPRECATED.IsEmpty() && EditorOnlyData)
	{
		EditorOnlyData->GradientCurves = MoveTemp(GradientCurves_DEPRECATED);
		GradientCurves_DEPRECATED.Reset();
	}
}

TArray<TObjectPtr<UCurveLinearColor>>& UCurveLinearColorAtlas::GetGradientCurves()
{
	check(EditorOnlyData);
	return EditorOnlyData->GradientCurves;
}

const TArray<TObjectPtr<UCurveLinearColor>>& UCurveLinearColorAtlas::GetGradientCurves() const
{
	static const TArray<TObjectPtr<UCurveLinearColor>> NoCurves;
	return EditorOnlyData ? EditorOnlyData->GradientCurves : NoCurves;
}

bool UCurveLinearColorAtlas::GetEditorCurveIndex(const UCurveLinearColor* InCurve, int32& OutIndex) const
{
	OutIndex = GetGradientCurves().IndexOfByKey(InCurve);
	return OutIndex != INDEX_NONE;
}

bool UCurveLinearColorAtlas::GetEditorCurvePosition(const UCurveLinearColor* InCurve, float& OutPosition) const
{
	int32 Index = INDEX_NONE;
	const bool bFound = GetEditorCurveIndex(InCurve, Index);
	OutPosition = bFound ? (float)Index : 0.0f;
	return bFound;
}
#endif // WITH_EDITORONLY_DATA

bool UCurveLinearColorAtlas::GetCurveIndex(UCurveLinearColor* InCurve, int32& Index)
{
#if WITH_EDITORONLY_DATA
	return GetEditorCurveIndex(InCurve, Index);
#else
	Index = INDEX_NONE;
	return false;
#endif
}

bool UCurveLinearColorAtlas::GetCurvePosition(UCurveLinearColor* InCurve, float& Position)
{
#if WITH_EDITORONLY_DATA
	return GetEditorCurvePosition(InCurve, Position);
#else
	Position = 0.0f;
	return false;
#endif
}

void UCurveLinearColorAtlasEditorOnlyData::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

#if WITH_EDITORONLY_DATA
	// Cooks for targets without editor-only data don't write the atlas's pointer to this object, and a load names it
	// after the saved object, so point the atlas here
	if (Ar.IsLoading() && !IsTemplate())
	{
		GetOuterUCurveLinearColorAtlas()->EditorOnlyData = this;
	}
#endif
}

#if WITH_EDITOR
void UCurveLinearColorAtlasEditorOnlyData::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	GetOuterUCurveLinearColorAtlas()->PostEditChangeProperty(PropertyChangedEvent);
}
#endif

