// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "DNA3Asset.h"
#include "DNA3AssetFactory.h"
#include "DNA3CoordinateSystem.h"
#include "DNA3Image.h"
#include "DNA3ImportOptions.h"
#include "UObject/StrongObjectPtr.h"

#include <dna3algo/Types.h>

namespace dna3
{
	class Fragment;
}

// One object type a fragment defines, with how many of it.
struct FDNA3ImportDialogObjectType
{
	const TCHAR* Label = nullptr;
	int32 Num = 0;
};

struct FDNA3ImportDialogFragment
{
	uint32 FragmentId = 0;
	// As the image states it; empty when it states none.
	FString Name;
	// The declared LOD-axis length.
	int32 NumLODs = 0;
	// The object types dna3algo::definedObjects finds objects of, in the schema's order.
	TArray<FDNA3ImportDialogObjectType> ObjectTypes;
	bool bSelected = false;
	// Of the source's image, read through the model's locked image.
	const dna3::Fragment* Fragment = nullptr;
};

// One DNA3 asset of the source and its fragments, in the image's order.
struct FDNA3ImportDialogAsset
{
	uint32 DatabaseId = 0;
	uint32 AssetId = 0;
	// As the first fragment states them; empty when it states none.
	FString DatabaseName;
	FString Name;
	TArray<FDNA3ImportDialogFragment> Fragments;
};

// One composition of the source, held by a fragment of the DNA3 asset its id names.
struct FDNA3ImportDialogComposition
{
	n2io::PersistentId Id;
	// As the image states it; empty when it states none.
	FString Name;
	// The DNA3 assets it names that the source holds, its own first, then in the image's order.
	TArray<uint32> AssetIds;
	bool bSelected = false;
};

// One UDNA3Asset an import makes: the options that import it from the source, and the DNA3 asset's
// name as the image states it - of an import of a composition, the composition's.
struct FDNA3ImportDialogImport
{
	TStrongObjectPtr<UDNA3ImportOptions> Options;
	FString AssetName;
};

// The library's verdict on a coordinate system for the ticked fragments, and the rotation sequence their
// stored images declare under it: one where they agree, else one per image with its asset's id, a
// composition's marked; empty with nothing ticked and under a refusal.
struct FDNA3CoordinateSystemValidation
{
	dna3algo::Status Status = dna3algo::Status::Ok;
	FString RotationSequence;
};

// What the import dialog shows and decides over a source ReadSource read: a tick per asset's fragment and per
// composition, the coordinate system and the rotation sequence the images are stored under, and whether the
// import may go ahead. A refused source lists nothing.
class FDNA3ImportDialogModel
{
public:
	// Options give the first state: its coordinate system; every fragment ticked and no composition,
	// or the fragments of its AssetId and FragmentIds alone where it names them, or its Composition
	// alone where it names one. Its other settings pass through to MakeImports.
	DNA3EDITOR_API FDNA3ImportDialogModel(const FDNA3ImportSource& InSource, const UDNA3ImportOptions& InOptions);

	DNA3EDITOR_API const FDNA3ImportSource& GetSource() const;

	DNA3EDITOR_API TConstArrayView<FDNA3ImportDialogAsset> GetAssets() const;
	DNA3EDITOR_API int32 GetNumSelectedFragments(int32 AssetIndex) const;
	DNA3EDITOR_API void SetFragmentSelected(int32 AssetIndex, int32 FragmentIndex, bool bSelected);
	// Every fragment of the asset.
	DNA3EDITOR_API void SetAssetSelected(int32 AssetIndex, bool bSelected);

	// The compositions the fragments of the source hold, in the image's order.
	DNA3EDITOR_API TConstArrayView<FDNA3ImportDialogComposition> GetCompositions() const;
	DNA3EDITOR_API void SetCompositionSelected(int32 CompositionIndex, bool bSelected);

	DNA3EDITOR_API const FDNA3CoordinateSystem& GetCoordinateSystem() const;
	DNA3EDITOR_API void SetCoordinateSystem(const FDNA3CoordinateSystem& InSystem);

	// The first refusal of dna3algo::convertCoordinateSystem over a ticked asset or composition, asked of
	// the declared conventions alone on a fragment holding no data: what the data refuses is the import's
	// to meet. Nothing of the model changes.
	DNA3EDITOR_API FDNA3CoordinateSystemValidation ValidateCoordinateSystem(const FDNA3CoordinateSystem& InSystem) const;
	// What the dialog says of a refusing verdict, in the library's word for it; empty for Ok.
	static FText GetCoordinateSystemRefusal(dna3algo::Status Verdict);

	// ValidateCoordinateSystem's result for the coordinate system.
	DNA3EDITOR_API dna3algo::Status GetCoordinateSystemVerdict() const;
	DNA3EDITOR_API const FString& GetRotationSequence() const;

	// Why the import cannot go ahead, the first of: the source's refusal, no fragment and no
	// composition ticked, the coordinate system's refusal. Empty when it can.
	DNA3EDITOR_API const FText& GetRefusal() const;
	DNA3EDITOR_API bool CanImport() const;
	// Whether the refusal is the coordinate system's: nothing else stands in the import's way.
	DNA3EDITOR_API bool IsRefusedForTheCoordinateSystem() const;

	// One import per asset with a ticked fragment (none named where all are), then one per ticked composition,
	// in the image's order, each with the options given at construction and the coordinate system. Empty
	// unless CanImport.
	DNA3EDITOR_API TArray<FDNA3ImportDialogImport> MakeImports() const;

private:
	void Validate();

	FDNA3ImportSource Source;
	// Stands as long as the fragments' pointers do.
	FDNA3ImageLock<UE::DNA3Module::FFixedResidency> Locked;
	TStrongObjectPtr<UDNA3ImportOptions> Options;
	TArray<FDNA3ImportDialogAsset> Assets;
	TArray<FDNA3ImportDialogComposition> Compositions;
	FDNA3CoordinateSystem System;
	FDNA3CoordinateSystemValidation SystemValidation;
	FText Refusal;
};
