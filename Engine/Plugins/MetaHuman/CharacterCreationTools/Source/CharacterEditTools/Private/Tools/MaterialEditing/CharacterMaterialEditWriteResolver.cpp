// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/MaterialEditing/CharacterMaterialEditWriteResolver.h"

#include "Algo/Contains.h"
#include "Algo/Find.h"
#include "Containers/StaticArray.h"
#include "Engine/Texture.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::CharacterEditTools::WriteResolver::Private
{
	const FCharacterMaterialEditTarget* FindTarget(
		TConstArrayView<FCharacterMaterialEditTarget> InTargets,
		const FCharacterMaterialMeshSlot& InSlot)
	{
		return Algo::FindBy(InTargets, InSlot, &FCharacterMaterialEditTarget::Slot);
	}

	/**
	 * Whether the slot restrictions of InTargets let InWrite land, which takes its RequiredParameter being accepted too; a slot
	 * InTargets lacks has nothing to refuse it.
	 */
	bool IsAccepted(
		TConstArrayView<FCharacterMaterialEditTarget> InTargets,
		const FCharacterMaterialEditWrite& InWrite)
	{
		const FCharacterMaterialEditTarget* Target = FindTarget(InTargets, InWrite.Target.Slot);
		return !Target
			|| (Target->bAcceptsEdits
				&& !Target->SkippedParameters.Contains(InWrite.Target.Parameter)
				&& (InWrite.RequiredParameter.IsNone() || !Target->SkippedParameters.Contains(InWrite.RequiredParameter)));
	}

	/** Removes the override of InInfo from InOutValues, the parameter values of one type of a dynamic instance. */
	template <typename ParameterValueType>
	void RemoveOverride(TArray<ParameterValueType>& InOutValues, const FMaterialParameterInfo& InInfo)
	{
		InOutValues.RemoveAll(
			[&InInfo](const ParameterValueType& InValue)
			{
				return InValue.ParameterInfo == InInfo;
			});
	}

	/**
	 * Gives InMaterial's parameter InName back the parent's value: a dynamic instance can't drop one override, so it is set to the
	 * parent's value, which updates what renders, and then removed from the overrides, so the instance reads the parent again.
	 * Returns whether InMaterial overrode it.
	 */
	bool RestoreParameter(
		UMaterialInstanceDynamic& InMaterial,
		FName InName,
		ECharacterMaterialEditParameterType InType)
	{
		const FMaterialParameterInfo GlobalInfo(InName);
		const UMaterialInterface* Parent = InMaterial.Parent;
		switch (InType)
		{
			case ECharacterMaterialEditParameterType::Vector:
			{
				if (!Algo::ContainsBy(InMaterial.VectorParameterValues, GlobalInfo, &FVectorParameterValue::ParameterInfo))
				{
					return false;
				}

				// Set even when the parent has no value, so that what renders drops the override's value too.
				FLinearColor ParentValue = FLinearColor::Black;
				if (Parent)
				{
					Parent->GetVectorParameterValue(FHashedMaterialParameterInfo(InName), ParentValue);
				}
				InMaterial.SetVectorParameterValue(InName, ParentValue);
				RemoveOverride(InMaterial.VectorParameterValues, GlobalInfo);
				return true;
			}

			case ECharacterMaterialEditParameterType::Texture:
			{
				if (!Algo::ContainsBy(InMaterial.TextureParameterValues, GlobalInfo, &FTextureParameterValue::ParameterInfo))
				{
					return false;
				}

				// Set even when the parent has no texture, as for the vector.
				UTexture* ParentValue = nullptr;
				if (Parent)
				{
					Parent->GetTextureParameterValue(FHashedMaterialParameterInfo(InName), ParentValue);
				}
				InMaterial.SetTextureParameterValue(InName, ParentValue);
				RemoveOverride(InMaterial.TextureParameterValues, GlobalInfo);
				return true;
			}

			default:
			{
				if (!Algo::ContainsBy(InMaterial.ScalarParameterValues, GlobalInfo, &FScalarParameterValue::ParameterInfo))
				{
					return false;
				}
				float ParentValue = 0.0f;
				if (Parent)
				{
					Parent->GetScalarParameterValue(FHashedMaterialParameterInfo(InName), ParentValue);
				}
				InMaterial.SetScalarParameterValue(InName, ParentValue);
				RemoveOverride(InMaterial.ScalarParameterValues, GlobalInfo);
				return true;
			}
		}
	}

	/** Writes InWrite onto InMaterial. A texture that is null or does not load restores the parameter instead. */
	void WriteParameter(
		UMaterialInstanceDynamic& InMaterial,
		const FCharacterMaterialEditWrite& InWrite)
	{
		const FName Name = InWrite.Target.Parameter;
		switch (InWrite.Type)
		{
			case ECharacterMaterialEditParameterType::Vector:
				InMaterial.SetVectorParameterValue(Name, InWrite.Vector);
				break;

			case ECharacterMaterialEditParameterType::Texture:
			{
				const TStrongObjectPtr<UTexture> Texture(InWrite.Texture.LoadSynchronous());
				if (Texture)
				{
					InMaterial.SetTextureParameterValue(Name, Texture.Get());
				}
				else
				{
					RestoreParameter(InMaterial, Name, InWrite.Type);
				}
				break;
			}

			default:
				InMaterial.SetScalarParameterValue(Name, InWrite.Scalar);
				break;
		}
	}

	void AppendLogEntry(FString& InOutText, const FString& InEntry)
	{
		InOutText += InOutText.IsEmpty() ? InEntry : FString::Printf(TEXT(", %s"), *InEntry);
	}

	FString DescribeParameter(const FCharacterMaterialEditParameterTarget& InTarget)
	{
		return FString::Printf(TEXT("%s.%s:%s"), *InTarget.Slot.MeshName.ToString(), *InTarget.Slot.MaterialSlotName.ToString(), *InTarget.Parameter.ToString());
	}
}

TArray<FCharacterMaterialEditWrite> FCharacterMaterialEditWriteResolver::SelectWinners(
	TConstArrayView<FCharacterMaterialEditWrite> InWrites,
	TConstArrayView<FCharacterMaterialEditTarget> InTargets)
{
	TArray<FCharacterMaterialEditWrite> Winners;
	TMap<FCharacterMaterialEditWriteKey, int32> WinnerIndices;
	for (const FCharacterMaterialEditWrite& Write : InWrites)
	{
		if (Write.Target.Parameter.IsNone() || !UE::CharacterEditTools::WriteResolver::Private::IsAccepted(InTargets, Write))
		{
			continue;
		}

		const FCharacterMaterialEditWriteKey Key = Write.GetKey();
		if (const int32* WinnerIndex = WinnerIndices.Find(Key))
		{
			// Of equal priorities the later write wins, as a later config overwrote an earlier one.
			if (Write.Priority >= Winners[*WinnerIndex].Priority)
			{
				Winners[*WinnerIndex] = Write;
			}
			continue;
		}

		WinnerIndices.Add(Key, Winners.Add(Write));
	}
	return Winners;
}

FString FCharacterMaterialEditWriteResolver::Resolve(
	TConstArrayView<FCharacterMaterialEditWrite> InWrites,
	TConstArrayView<FCharacterMaterialEditTarget> InTargets,
	TConstArrayView<FCharacterMaterialEditParameterTarget> InRestoreTargets)
{
	using namespace UE::CharacterEditTools::WriteResolver::Private;

	// The kinds of override a material holds; a Toggle is stored as a scalar, so Scalar covers it.
	constexpr TStaticArray<ECharacterMaterialEditParameterType, 3> ParameterStorageTypes(
		ECharacterMaterialEditParameterType::Scalar,
		ECharacterMaterialEditParameterType::Vector,
		ECharacterMaterialEditParameterType::Texture);

	const TArray<FCharacterMaterialEditWrite> Winners = SelectWinners(InWrites, InTargets);
	FString Written;
	FString Restored;
	TArray<FSlotRecord> NewRecords;
	for (const FCharacterMaterialEditTarget& Target : InTargets)
	{
		UMaterialInstanceDynamic* Material = Target.Material.Get();
		if (!IsValid(Material) || !Target.bAcceptsEdits)
		{
			continue;
		}

		// Another material in the slot got none of what the old one did.
		const FSlotRecord* PreviousRecord = Algo::FindBy(SlotRecords, Target.Slot, &FSlotRecord::Slot);
		const bool bSameMaterial = PreviousRecord && PreviousRecord->Material.Get() == Material;

		FSlotRecord& Record = NewRecords.AddDefaulted_GetRef();
		Record.Slot = Target.Slot;
		Record.Material = Material;
		for (const FCharacterMaterialEditWrite& Winner : Winners)
		{
			if (!(Winner.Target.Slot == Target.Slot))
			{
				continue;
			}

			// A texture that failed to load is recorded too: it would fail again, and loading is synchronous.
			const FCharacterMaterialEditWriteKey Key = Winner.GetKey();
			const FCharacterMaterialEditWrite* Previous = bSameMaterial ? PreviousRecord->Writes.Find(Key) : nullptr;
			if (!Previous || !Previous->HasSameValue(Winner))
			{
				WriteParameter(*Material, Winner);
				AppendLogEntry(Written, Winner.ToString());
			}
			Record.Writes.Add(Key, Winner);
		}

		if (bSameMaterial)
		{
			// A parameter a restriction now refuses keeps its override: the restriction says the edit tool must not touch it.
			for (const TPair<FCharacterMaterialEditWriteKey, FCharacterMaterialEditWrite>& Previous : PreviousRecord->Writes)
			{
				if (!Record.Writes.Contains(Previous.Key)
					&& !Target.SkippedParameters.Contains(Previous.Key.Target.Parameter)
					&& RestoreParameter(*Material, Previous.Key.Target.Parameter, Previous.Key.Type))
				{
					AppendLogEntry(Restored, DescribeParameter(Previous.Key.Target));
				}
			}
			continue;
		}

		// A new material may inherit overrides of parameters the writers declare, which nothing here recorded.
		for (const FCharacterMaterialEditParameterTarget& RestoreTarget : InRestoreTargets)
		{
			if (!(RestoreTarget.Slot == Target.Slot) || Target.SkippedParameters.Contains(RestoreTarget.Parameter))
			{
				continue;
			}

			// The type is not known here, so whichever override the material holds goes, unless a write sets that type.
			bool bRestored = false;
			for (const ECharacterMaterialEditParameterType Type : ParameterStorageTypes)
			{
				if (!Record.Writes.Contains({ RestoreTarget, Type }))
				{
					bRestored |= RestoreParameter(*Material, RestoreTarget.Parameter, Type);
				}
			}
			if (bRestored)
			{
				AppendLogEntry(Restored, DescribeParameter(RestoreTarget));
			}
		}
	}
	SlotRecords = MoveTemp(NewRecords);

	if (Written.IsEmpty() && Restored.IsEmpty())
	{
		return FString();
	}
	return FString::Printf(TEXT("written: %s; restored: %s"), Written.IsEmpty() ? TEXT("none") : *Written, Restored.IsEmpty() ? TEXT("none") : *Restored);
}

void FCharacterMaterialEditWriteResolver::Reset()
{
	SlotRecords.Reset();
}

void FCharacterMaterialEditWriteResolver::ResolveOnce(
	TConstArrayView<FCharacterMaterialEditWrite> InWrites,
	TConstArrayView<FCharacterMaterialEditTarget> InTargets,
	TConstArrayView<FCharacterMaterialEditParameterTarget> InRestoreTargets)
{
	// A resolver with no record treats every material as new.
	FCharacterMaterialEditWriteResolver Resolver;
	Resolver.Resolve(InWrites, InTargets, InRestoreTargets);
}
