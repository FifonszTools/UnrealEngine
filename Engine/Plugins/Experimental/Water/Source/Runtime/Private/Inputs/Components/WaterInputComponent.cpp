// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Inputs/Components/WaterInputComponent.h"

#include "WaterInputsSubsystem.h"
#include "WaterSubsystem.h"
#include "WaterZoneActor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/UObjectThreadContext.h"

UWaterInputComponent::UWaterInputComponent(const FObjectInitializer& ObjectInitializer)
	: USceneComponent(ObjectInitializer)
{
	bWantsOnUpdateTransform = true;
}

void UWaterInputComponent::SetWeight(float InWeight)
{
	if (Weight != InWeight)
	{
		Weight = InWeight;
		DirtyRenderState();
	}
}

void UWaterInputComponent::OnRegister()
{
	Super::OnRegister();

	bCanUpdateZoneFromTransform = true;

	if (UWaterInputsSubsystem* Inputs = GetWorld()->GetSubsystem<UWaterInputsSubsystem>())
	{
		Inputs->OnWaterZonesChanged.RemoveAll(this);
		Inputs->OnWaterZonesChanged.AddUObject(this, &UWaterInputComponent::OnWaterZonesChanged);

		if (OwningWaterZone.IsNull() && !HasAnyFlags(RF_WasLoaded))
		{
			Inputs->RequestZoneAssignment(this, false);
		}
	}

	if (bActive)
	{
		RegisterInput();
	}
}

void UWaterInputComponent::OnUnregister()
{
	bCanUpdateZoneFromTransform = false;

	if (UWaterInputsSubsystem* Inputs = GetWorld()->GetSubsystem<UWaterInputsSubsystem>())
	{
		Inputs->OnWaterZonesChanged.RemoveAll(this);
	}

	// Unconditional: bActive can flip without a matching unregister (paste, reset-to-default); unregistering when not registered is a no-op.
	UnregisterInput();

	Super::OnUnregister();
}

#if WITH_EDITOR
void UWaterInputComponent::PreSave(FObjectPreSaveContext SaveContext)
{
	if (!SaveContext.IsCooking())
	{
		if (UWaterInputsSubsystem* Inputs = UWorld::GetSubsystem<UWaterInputsSubsystem>(GetWorld()))
		{
			Inputs->FlushPendingZoneAssignment(this);
		}

		if (!HasAnyFlags(RF_WasLoaded))
		{
			UpdateWaterZone(false);
		}
	}

	Super::PreSave(SaveContext);
}

void UWaterInputComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UWaterInputComponent, bActive))
	{
		if (bActive)
		{
			RegisterInput();
		}
		else
		{
			UnregisterInput();
		}
	}
	else if (bActive)
	{
		DirtyRenderState();
	}
}

void UWaterInputComponent::PostEditUndo()
{
	Super::PostEditUndo();
	// Ownership is transactional alongside the edited geometry; undo restores the saved assignment.

	if (IsValid(this) && IsRegistered() && bActive)
	{
		RegisterInput();
	}
	else
	{
		UnregisterInput();
	}
}
#endif

void UWaterInputComponent::ApplyWorldOffset(const FVector& InOffset, bool bWorldShift)
{
	// A world shift moves inputs and zones in separate callbacks; their saved ownership remains authoritative throughout.
	TGuardValue<bool> Guard(bCanUpdateZoneFromTransform, false);
	Super::ApplyWorldOffset(InOffset, bWorldShift);
}

void UWaterInputComponent::OnUpdateTransform(EUpdateTransformFlags UpdateTransformFlags, ETeleportType Teleport)
{
	Super::OnUpdateTransform(UpdateTransformFlags, Teleport);

	if (bCanUpdateZoneFromTransform && GetOwner() && GetOwner()->HasActorRegisteredAllComponents())
	{
		UpdateWaterZone();
	}

	if (bActive)
	{
		DirtyRenderState();
	}
}

AWaterZone* UWaterInputComponent::GetWaterZone() const
{
	return OwningWaterZone.Get();
}

FBox2D UWaterInputComponent::GetWaterInputZoneBounds() const
{
	const FVector2D Location(GetComponentLocation());
	return FBox2D(Location, Location);
}

void UWaterInputComponent::UpdateWaterZone(bool bReassign)
{
	if (!IsValid(this) || IsTemplate() || !IsRegistered() || IsRunningCookCommandlet() || FUObjectThreadContext::Get().IsRoutingPostLoad)
	{
		return;
	}

	if (!GetOwner() || !GetOwner()->HasActorRegisteredAllComponents())
	{
		return;
	}

	// A soft path remains authoritative when its zone is unloaded. Ordinary registration/loading cannot replace it.
	if (bReassign || (OwningWaterZone.IsNull() && !HasAnyFlags(RF_WasLoaded)))
	{
		const FBox2D InputBounds = GetWaterInputZoneBounds();
		const TSoftObjectPtr<AWaterZone> FoundZone = InputBounds.bIsValid ? UWaterSubsystem::FindWaterZone(GetWorld(), InputBounds, GetOwner() ? GetOwner()->GetLevel() : nullptr) : nullptr;

		if (FoundZone != OwningWaterZone)
		{
#if WITH_EDITOR
			if (!GetWorld()->IsGameWorld())
			{
				Modify();
			}
#endif
			OwningWaterZone = FoundZone;
		}
	}

	DirtyRenderState();
}

void UWaterInputComponent::OnWaterZonesChanged(bool bReassign, const FSoftObjectPath& DeletedZone)
{
	if (!DeletedZone.IsNull() && OwningWaterZone.ToSoftObjectPath() == DeletedZone)
	{
#if WITH_EDITOR
		Modify();
#endif
		OwningWaterZone.Reset();
	}

	if (UWaterInputsSubsystem* Inputs = GetWorld()->GetSubsystem<UWaterInputsSubsystem>())
	{
		Inputs->RequestZoneAssignment(this, bReassign);
	}
}

void UWaterInputComponent::UpdateWaterZoneFromNotification(bool bReassign)
{
	// Recheck at execution: a queued edit may be followed by streaming removal before the next tick.
	const AWaterZone* Zone = OwningWaterZone.Get();
	if (!OwningWaterZone.IsNull() && (!Zone || Zone->GetWaterZoneIndex() == INDEX_NONE))
	{
		bReassign = false;
	}

	UpdateWaterZone(bReassign);
}

void UWaterInputComponent::RegisterInput()
{
	if (!IsValid(this) || !IsRegistered())
	{
		return;
	}

	if (UWaterInputsSubsystem* WaterInputsSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UWaterInputsSubsystem>() : nullptr)
	{
		InputHandle = WaterInputsSubsystem->RegisterWaterInput(this);
	}
}

void UWaterInputComponent::UnregisterInput()
{
	InputHandle.Reset();
}

void UWaterInputComponent::DirtyRenderState()
{
	// Constructors can dirty render state during async loading, before the input is registered.
	if (!InputHandle)
	{
		return;
	}

	if (UWaterInputsSubsystem* WaterInputsSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UWaterInputsSubsystem>() : nullptr)
	{
		WaterInputsSubsystem->DirtyRenderState(this);
	}
}
