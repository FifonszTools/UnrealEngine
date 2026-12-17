// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA3ImportDialogModel.h"

#include "DNA3CoordinateConvention.h"
#include "DNA3CoordinateSystem.h"
#include "DNA3Image.h"
#include "DNA3ImportOptions.h"
#include "DNA3Module.h"
#include "DNA3ObjectCensus.h"

#include "Containers/StringConv.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/Compositions.h>
#include <dna3/views/Descriptor.h>
#include <dna3algo/CoordinateSystem.h>
#include <pma/ScopedPtr.h>
#include <tdm/Types.h>

#define LOCTEXT_NAMESPACE "DNA3ImportDialogModel"

namespace UE::DNA3Editor::Private
{
	static const TCHAR* NameOf(tdm::rot_seq Sequence)
	{
		switch (Sequence)
		{
			case tdm::rot_seq::xyz: return TEXT("XYZ");
			case tdm::rot_seq::xzy: return TEXT("XZY");
			case tdm::rot_seq::yxz: return TEXT("YXZ");
			case tdm::rot_seq::yzx: return TEXT("YZX");
			case tdm::rot_seq::zxy: return TEXT("ZXY");
			case tdm::rot_seq::zyx: return TEXT("ZYX");
			default: return TEXT("");
		}
	}

	// What a fragment declares, with the sequence its conversion is asked for and the library's verdict
	// on that conversion.
	struct FValidatedConvention
	{
		tdm::coord_sys Axes;
		tdm::rot_sign Signs;
		tdm::rot_seq Sequence;
		dna3::FaceWinding Winding;
		tdm::rot_seq TargetSequence;
		dna3algo::Status Verdict;
	};

	// The library's verdict on re-expressing what Fragment declares under Convention with Sequence:
	// its conversion run over a scratch fragment that carries Fragment's declared conventions and no
	// data, so nothing of the source is loaded again or converted to ask. Validated remembers each
	// verdict: the fragments of a database declare few conventions.
	static dna3algo::Status ValidateConversion(const dna3::Fragment& Fragment, const FCoordinateConvention& Convention, tdm::rot_seq Sequence, TArray<FValidatedConvention, TInlineAllocator<4>>& Validated, pma::MemoryResource* MemRes)
	{
		const dna3::Descriptor<dna3::ReadOnly> Declared = Fragment.descriptor();
		FValidatedConvention Asked = {Declared.coordinateSystem(), Declared.rotationSigns(), Declared.rotationSequence(), Declared.faceWindingOrder(), Sequence, dna3algo::Status::Ok};
		for (const FValidatedConvention& Known : Validated)
		{
			if (Known.Axes == Asked.Axes && Known.Signs == Asked.Signs && Known.Sequence == Asked.Sequence && Known.Winding == Asked.Winding && Known.TargetSequence == Asked.TargetSequence)
			{
				return Known.Verdict;
			}
		}
		pma::ScopedPtr<dna3::Fragment> Scratch = pma::makeScoped<dna3::Fragment>(n2io::DatabaseId{0u}, n2io::AssetId{0u}, n2io::FragmentId{0u}, MemRes);
		dna3::Descriptor<dna3::ReadWrite> Descriptor = Scratch->descriptor();
		Descriptor.setCoordinateSystem(Asked.Axes);
		Descriptor.setRotationSigns(Asked.Signs);
		Descriptor.setRotationSequence(Asked.Sequence);
		Descriptor.setFaceWindingOrder(Asked.Winding);
		Asked.Verdict = dna3algo::convertCoordinateSystem(Scratch.get(), Convention.Axes, Sequence, Convention.Signs, Convention.Winding, MemRes).status;
		Validated.Add(Asked);
		return Asked.Verdict;
	}
}

FDNA3ImportDialogModel::FDNA3ImportDialogModel(const FDNA3ImportSource& InSource, const UDNA3ImportOptions& InOptions) :
	Source(InSource),
	// NewObject takes its template non-const and only reads it.
	Options(NewObject<UDNA3ImportOptions>(GetTransientPackage(), NAME_None, RF_Transient, const_cast<UDNA3ImportOptions*>(&InOptions))),
	System(InOptions.CoordinateSystem)
{
	using namespace UE::DNA3Editor;
	using namespace UE::DNA3Editor::Private;

	if (Source.Image.IsValid())
	{
		Locked = Source.Image->TryLock();
		TMap<uint32, int32> AssetIndices;
		for (const dna3::Fragment* Fragment : FragmentsOf(Locked->GetDNA()))
		{
			const dna3::Descriptor<dna3::ReadOnly> Descriptor = Fragment->descriptor();
			const uint32 AssetId = Fragment->assetId();
			int32* AssetIndex = AssetIndices.Find(AssetId);
			if (AssetIndex == nullptr)
			{
				AssetIndex = &AssetIndices.Add(AssetId, Assets.Num());
				FDNA3ImportDialogAsset& Asset = Assets.AddDefaulted_GetRef();
				Asset.DatabaseId = Fragment->databaseId();
				Asset.AssetId = AssetId;
				Asset.DatabaseName = TextOf(Descriptor.databaseName());
				Asset.Name = TextOf(Descriptor.assetName());
			}

			FDNA3ImportDialogFragment& Listed = Assets[*AssetIndex].Fragments.AddDefaulted_GetRef();
			Listed.FragmentId = Fragment->fragmentId();
			Listed.Name = TextOf(Descriptor.fragmentName());
			Listed.NumLODs = static_cast<int32>(Descriptor.numLODs());
			for (const FObjectTypeLabel& TypeLabel : ObjectTypeLabels())
			{
				const int32 Num = CountDefinedObjects(*Fragment, TypeLabel.Type);
				if (Num > 0)
				{
					Listed.ObjectTypes.Add({TypeLabel.Label, Num});
				}
			}
			Listed.bSelected = InOptions.Composition == FDNA3PersistentId() && (InOptions.AssetId == INDEX_NONE || InOptions.AssetId == static_cast<int64>(AssetId)) &&
				(InOptions.FragmentIds.IsEmpty() || InOptions.FragmentIds.Contains(Listed.FragmentId));
			Listed.Fragment = Fragment;
		}
		for (const dna3::Fragment* Fragment : FragmentsOf(Locked->GetDNA()))
		{
			const dna3::Compositions<dna3::ReadOnly> Held = Fragment->compositions();
			const n2io::LengthType NumHeld = Held.ids().length();
			for (n2io::LengthType Slot = 0; Slot < NumHeld; ++Slot)
			{
				// A slot whose key is null defines no composition.
				if (Held.ids()[Slot] == n2io::PersistentId())
				{
					continue;
				}
				FDNA3ImportDialogComposition& Listed = Compositions.AddDefaulted_GetRef();
				Listed.Id = Held.ids()[Slot];
				Listed.Name = Slot < Held.names().length() ? TextOf(Held.names()[Slot]) : FString();
				Listed.AssetIds = UE::DNA3Module::GetCompositionAssetIds(Locked, Listed.Id);
				Listed.bSelected = FDNA3PersistentId(Listed.Id) == InOptions.Composition;
			}
		}
	}
	Validate();
}

const FDNA3ImportSource& FDNA3ImportDialogModel::GetSource() const
{
	return Source;
}

TConstArrayView<FDNA3ImportDialogAsset> FDNA3ImportDialogModel::GetAssets() const
{
	return Assets;
}

int32 FDNA3ImportDialogModel::GetNumSelectedFragments(int32 AssetIndex) const
{
	int32 Num = 0;
	if (Assets.IsValidIndex(AssetIndex))
	{
		for (const FDNA3ImportDialogFragment& Fragment : Assets[AssetIndex].Fragments)
		{
			Num += Fragment.bSelected ? 1 : 0;
		}
	}
	return Num;
}

void FDNA3ImportDialogModel::SetFragmentSelected(int32 AssetIndex, int32 FragmentIndex, bool bSelected)
{
	if (Assets.IsValidIndex(AssetIndex) && Assets[AssetIndex].Fragments.IsValidIndex(FragmentIndex))
	{
		Assets[AssetIndex].Fragments[FragmentIndex].bSelected = bSelected;
		Validate();
	}
}

void FDNA3ImportDialogModel::SetAssetSelected(int32 AssetIndex, bool bSelected)
{
	if (Assets.IsValidIndex(AssetIndex))
	{
		for (FDNA3ImportDialogFragment& Fragment : Assets[AssetIndex].Fragments)
		{
			Fragment.bSelected = bSelected;
		}
		Validate();
	}
}

TConstArrayView<FDNA3ImportDialogComposition> FDNA3ImportDialogModel::GetCompositions() const
{
	return Compositions;
}

void FDNA3ImportDialogModel::SetCompositionSelected(int32 CompositionIndex, bool bSelected)
{
	if (Compositions.IsValidIndex(CompositionIndex))
	{
		Compositions[CompositionIndex].bSelected = bSelected;
		Validate();
	}
}

const FDNA3CoordinateSystem& FDNA3ImportDialogModel::GetCoordinateSystem() const
{
	return System;
}

void FDNA3ImportDialogModel::SetCoordinateSystem(const FDNA3CoordinateSystem& InSystem)
{
	System = InSystem;
	Validate();
}

dna3algo::Status FDNA3ImportDialogModel::GetCoordinateSystemVerdict() const
{
	return SystemValidation.Status;
}

const FString& FDNA3ImportDialogModel::GetRotationSequence() const
{
	return SystemValidation.RotationSequence;
}

const FText& FDNA3ImportDialogModel::GetRefusal() const
{
	return Refusal;
}

bool FDNA3ImportDialogModel::CanImport() const
{
	return Refusal.IsEmpty();
}

bool FDNA3ImportDialogModel::IsRefusedForTheCoordinateSystem() const
{
	// Nothing ticked is validated Ok: a refusing verdict over a source that passed is the refusal.
	return Source.Image.IsValid() && SystemValidation.Status != dna3algo::Status::Ok;
}

TArray<FDNA3ImportDialogImport> FDNA3ImportDialogModel::MakeImports() const
{
	TArray<FDNA3ImportDialogImport> Imports;
	if (!CanImport())
	{
		return Imports;
	}
	for (const FDNA3ImportDialogAsset& Asset : Assets)
	{
		TArray<uint32> FragmentIds;
		for (const FDNA3ImportDialogFragment& Fragment : Asset.Fragments)
		{
			if (Fragment.bSelected)
			{
				FragmentIds.Add(Fragment.FragmentId);
			}
		}
		if (FragmentIds.IsEmpty())
		{
			continue;
		}
		FDNA3ImportDialogImport& Import = Imports.AddDefaulted_GetRef();
		Import.Options.Reset(NewObject<UDNA3ImportOptions>(GetTransientPackage(), NAME_None, RF_Transient, Options.Get()));
		Import.Options->AssetId = static_cast<int64>(Asset.AssetId);
		if (FragmentIds.Num() == Asset.Fragments.Num())
		{
			FragmentIds.Reset();
		}
		Import.Options->FragmentIds = MoveTemp(FragmentIds);
		Import.Options->Composition = FDNA3PersistentId();
		Import.Options->CoordinateSystem = System;
		Import.AssetName = Asset.Name;
	}
	for (const FDNA3ImportDialogComposition& Composition : Compositions)
	{
		if (!Composition.bSelected)
		{
			continue;
		}
		FDNA3ImportDialogImport& Import = Imports.AddDefaulted_GetRef();
		Import.Options.Reset(NewObject<UDNA3ImportOptions>(GetTransientPackage(), NAME_None, RF_Transient, Options.Get()));
		Import.Options->AssetId = static_cast<int64>(Composition.Id.assetId());
		Import.Options->FragmentIds.Reset();
		Import.Options->Composition = FDNA3PersistentId(Composition.Id);
		Import.Options->CoordinateSystem = System;
		Import.AssetName = Composition.Name;
	}
	return Imports;
}

FDNA3CoordinateSystemValidation FDNA3ImportDialogModel::ValidateCoordinateSystem(const FDNA3CoordinateSystem& InSystem) const
{
	using namespace UE::DNA3Editor::Private;

	FDNA3CoordinateSystemValidation Validation;
	dna3algo::Status& Verdict = Validation.Status;
	const FCoordinateConvention Convention = ConventionOf(InSystem);
	pma::MemoryResource* MemRes = FDNA3Module::Get().GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch);

	struct FSequence
	{
		uint32 AssetId;
		bool bComposition;
		tdm::rot_seq Sequence;
	};
	TArray<FSequence, TInlineAllocator<4>> Sequences;
	TArray<FValidatedConvention, TInlineAllocator<4>> Validated;
	bool bOneSequence = true;
	// One stored image a ticked asset, then one a ticked composition: every fragment of its assets.
	for (int32 Index = 0; Index < Assets.Num() + Compositions.Num(); ++Index)
	{
		const bool bComposition = Index >= Assets.Num();
		const FDNA3ImportDialogComposition* Composition = bComposition ? &Compositions[Index - Assets.Num()] : nullptr;
		TArray<const dna3::Fragment*, TInlineAllocator<8>> Ticked;
		if (!bComposition)
		{
			for (const FDNA3ImportDialogFragment& Fragment : Assets[Index].Fragments)
			{
				if (Fragment.bSelected)
				{
					Ticked.Add(Fragment.Fragment);
				}
			}
		}
		else if (Composition->bSelected)
		{
			for (const FDNA3ImportDialogAsset& Asset : Assets)
			{
				if (Composition->AssetIds.Contains(Asset.AssetId))
				{
					for (const FDNA3ImportDialogFragment& Fragment : Asset.Fragments)
					{
						Ticked.Add(Fragment.Fragment);
					}
				}
			}
		}
		if (Ticked.IsEmpty())
		{
			continue;
		}
		const tdm::rot_seq Sequence = SequenceUnder(Ticked, Convention);
		if (!AreStoredIn(Ticked, Convention))
		{
			for (int32 TickedIndex = 0; TickedIndex < Ticked.Num() && Verdict == dna3algo::Status::Ok; ++TickedIndex)
			{
				Verdict = ValidateConversion(*Ticked[TickedIndex], Convention, Sequence, Validated, MemRes);
			}
		}
		bOneSequence = bOneSequence && (Sequences.IsEmpty() || Sequences[0].Sequence == Sequence);
		Sequences.Add({bComposition ? static_cast<uint32>(Composition->Id.assetId()) : Assets[Index].AssetId, bComposition, Sequence});
	}

	// A refused system has no sequence: the detector answers the source's own for one.
	FString& Named = Validation.RotationSequence;
	for (int32 Index = 0; Verdict == dna3algo::Status::Ok && Index < Sequences.Num(); ++Index)
	{
		const FSequence& Sequence = Sequences[Index];
		if (bOneSequence)
		{
			Named = NameOf(Sequence.Sequence);
			break;
		}
		Named += FString::Printf(TEXT("%s%s (%s %u)"), Named.IsEmpty() ? TEXT("") : TEXT(", "), NameOf(Sequence.Sequence),
			Sequence.bComposition ? TEXT("a composition of asset") : TEXT("asset"), Sequence.AssetId);
	}
	return Validation;
}

FText FDNA3ImportDialogModel::GetCoordinateSystemRefusal(dna3algo::Status Verdict)
{
	return Verdict == dna3algo::Status::Ok
		? FText::GetEmpty()
		: FText::Format(LOCTEXT("SystemRefused", "DNA3 refuses this coordinate system: {0}"), FText::FromString(UTF8_TO_TCHAR(dna3algo::statusName(Verdict))));
}

void FDNA3ImportDialogModel::Validate()
{
	SystemValidation = ValidateCoordinateSystem(System);

	int32 NumTicked = 0;
	for (int32 AssetIndex = 0; AssetIndex < Assets.Num(); ++AssetIndex)
	{
		NumTicked += GetNumSelectedFragments(AssetIndex);
	}
	for (const FDNA3ImportDialogComposition& Composition : Compositions)
	{
		NumTicked += Composition.bSelected ? 1 : 0;
	}
	if (!Source.Image.IsValid())
	{
		Refusal = Source.Refusal.IsEmpty() ? LOCTEXT("SourceRefused", "The file did not pass its validation.") : FText::FromString(Source.Refusal);
	}
	else if (NumTicked == 0)
	{
		Refusal = LOCTEXT("NothingSelected", "No fragment and no composition is selected.");
	}
	else
	{
		Refusal = GetCoordinateSystemRefusal(SystemValidation.Status);
	}
}

#undef LOCTEXT_NAMESPACE
