// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestPawnFlowFlags.h"

#include "NetPhysTestLog.h"
#include "Physics/NetworkPhysicsSettingsComponent.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestPawnFlowFlags)

namespace UE::NetPhysics::Tests::Private
{
	/** Set on the server right before the spawn and still there when the clients spawn their copies. */
	static FNetPhysPawnFlowFlags GFlowFlagsForNextPawns;

	/** The engine's settings structs cannot be built outside their module, so the asset is filled in through its properties. */
	static bool SetFlowFlag(const UStruct* Struct, void* Container, const TCHAR* Name, bool bValue)
	{
		const FBoolProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FBoolProperty>(Struct, Name) : nullptr;
		if (Property != nullptr)
		{
			Property->SetPropertyValue_InContainer(Container, bValue);
		}
		return Property != nullptr;
	}
}

ANetPhysTestFlowFlagsPawn::ANetPhysTestFlowFlagsPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	FlowSettingsComponent = CreateDefaultSubobject<UNetworkPhysicsSettingsComponent>(TEXT("FlowSettings"));
}

void ANetPhysTestFlowFlagsPawn::PreRegisterAllComponents()
{
	/** Before the settings component registers: the network physics component reads the asset when it initializes. */
	if (!bHasReadFlowFlags && FlowSettingsComponent != nullptr)
	{
		bHasReadFlowFlags = true;
		const FNetPhysPawnFlowFlags& FlowFlags = UE::NetPhysics::Tests::Private::GFlowFlagsForNextPawns;
		UNetworkPhysicsSettingsDataAsset* Asset = NewObject<UNetworkPhysicsSettingsDataAsset>(this);
		const FStructProperty* SettingsProperty = FindFProperty<FStructProperty>(UNetworkPhysicsSettingsDataAsset::StaticClass(), TEXT("Settings"));
		const FStructProperty* ComponentProperty = SettingsProperty ? FindFProperty<FStructProperty>(SettingsProperty->Struct, TEXT("NetworkPhysicsComponentSettings")) : nullptr;
		void* Settings = SettingsProperty ? SettingsProperty->ContainerPtrToValuePtr<void>(Asset) : nullptr;
		void* Component = (ComponentProperty != nullptr && Settings != nullptr) ? ComponentProperty->ContainerPtrToValuePtr<void>(Settings) : nullptr;
		const UStruct* ComponentStruct = ComponentProperty ? ComponentProperty->Struct.Get() : nullptr;
		bool bAllSet = UE::NetPhysics::Tests::Private::SetFlowFlag(ComponentStruct, Component, TEXT("bOverrideEnableUnreliableFlow"), FlowFlags.bOverrideUnreliableFlow);
		bAllSet &= UE::NetPhysics::Tests::Private::SetFlowFlag(ComponentStruct, Component, TEXT("bEnableUnreliableFlow"), FlowFlags.bUnreliableFlow);
		bAllSet &= UE::NetPhysics::Tests::Private::SetFlowFlag(ComponentStruct, Component, TEXT("bOverrideEnableReliableFlow"), FlowFlags.bOverrideReliableFlow);
		bAllSet &= UE::NetPhysics::Tests::Private::SetFlowFlag(ComponentStruct, Component, TEXT("bEnableReliableFlow"), FlowFlags.bReliableFlow);
		if (!bAllSet)
		{
			UE_LOGF(LogNetPhysicsTests, Error, "A flow switch of the network physics settings data asset was not found by name");
		}
		FlowSettingsComponent->SettingsDataAsset = Asset;
	}
	Super::PreRegisterAllComponents();
}

void ANetPhysTestFlowFlagsPawn::SetFlowFlagsForNextPawns(const FNetPhysPawnFlowFlags& InFlowFlags)
{
	UE::NetPhysics::Tests::Private::GFlowFlagsForNextPawns = InFlowFlags;
}
