// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestPawnSettings.h"

#include "Math/UnrealMathUtility.h"
#include "NetPhysTestLog.h"
#include "Physics/NetworkPhysicsSettingsComponent.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestPawnSettings)

namespace UE::NetPhysics::Tests::Private
{
	/** What the next settings pawns carry: set on the server right before the spawn and still there when the clients spawn their copies. */
	static FNetPhysPawnSettings GSettingsForNextPawns;

	/** A struct member of a settings struct, found by name: the engine's settings structs cannot be built outside their module, so the asset is filled in through its properties. */
	static void* FindSettingsMember(const UStruct* Struct, void* Container, const TCHAR* Name, const UStruct*& OutMemberStruct)
	{
		const FStructProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FStructProperty>(Struct, Name) : nullptr;
		OutMemberStruct = Property ? Property->Struct.Get() : nullptr;
		return Property ? Property->ContainerPtrToValuePtr<void>(Container) : nullptr;
	}

	static bool SetSettingsBool(const UStruct* Struct, void* Container, const TCHAR* Name, bool bValue)
	{
		const FBoolProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FBoolProperty>(Struct, Name) : nullptr;
		if (Property != nullptr)
		{
			Property->SetPropertyValue_InContainer(Container, bValue);
		}
		return Property != nullptr;
	}

	static bool SetSettingsCount(const UStruct* Struct, void* Container, const TCHAR* Name, int32 Value)
	{
		const FUInt16Property* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FUInt16Property>(Struct, Name) : nullptr;
		if (Property != nullptr)
		{
			Property->SetPropertyValue_InContainer(Container, static_cast<uint16>(FMath::Clamp(Value, 0, 65535)));
		}
		return Property != nullptr;
	}

	static bool SetSettingsEnum(const UStruct* Struct, void* Container, const TCHAR* Name, int64 Value)
	{
		const FEnumProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FEnumProperty>(Struct, Name) : nullptr;
		if (Property != nullptr)
		{
			Property->GetUnderlyingProperty()->SetIntPropertyValue(Property->ContainerPtrToValuePtr<void>(Container), Value);
		}
		return Property != nullptr;
	}

	static UNetworkPhysicsSettingsDataAsset* MakeSettingsAsset(UObject* Outer, const FNetPhysPawnSettings& PawnSettings)
	{
		UNetworkPhysicsSettingsDataAsset* Asset = NewObject<UNetworkPhysicsSettingsDataAsset>(Outer);
		const UStruct* SettingsStruct = nullptr;
		const UStruct* GeneralStruct = nullptr;
		const UStruct* ComponentStruct = nullptr;
		void* Settings = FindSettingsMember(UNetworkPhysicsSettingsDataAsset::StaticClass(), Asset, TEXT("Settings"), SettingsStruct);
		void* General = FindSettingsMember(SettingsStruct, Settings, TEXT("GeneralSettings"), GeneralStruct);
		void* Component = FindSettingsMember(SettingsStruct, Settings, TEXT("NetworkPhysicsComponentSettings"), ComponentStruct);

		bool bAllSet = SetSettingsBool(GeneralStruct, General, TEXT("bOverrideSimProxyRepMode"), PawnSettings.bOverrideSimProxyRepMode);
		bAllSet &= SetSettingsEnum(GeneralStruct, General, TEXT("SimProxyRepMode"), static_cast<int64>(PawnSettings.SimProxyRepMode));
		bAllSet &= SetSettingsBool(ComponentStruct, Component, TEXT("bOverrideRedundantInputs"), PawnSettings.bOverrideRedundantInputs);
		bAllSet &= SetSettingsCount(ComponentStruct, Component, TEXT("RedundantInputs"), PawnSettings.RedundantInputs);
		bAllSet &= SetSettingsBool(ComponentStruct, Component, TEXT("bOverrideRedundantRemoteInputs"), PawnSettings.bOverrideRedundantRemoteInputs);
		bAllSet &= SetSettingsCount(ComponentStruct, Component, TEXT("RedundantRemoteInputs"), PawnSettings.RedundantRemoteInputs);
		bAllSet &= SetSettingsBool(ComponentStruct, Component, TEXT("bOverrideRedundantStates"), PawnSettings.bOverrideRedundantStates);
		bAllSet &= SetSettingsCount(ComponentStruct, Component, TEXT("RedundantStates"), PawnSettings.RedundantStates);
		bAllSet &= SetSettingsBool(ComponentStruct, Component, TEXT("bOverrideCompareStateToTriggerRewind"), PawnSettings.bOverrideCompareState);
		bAllSet &= SetSettingsBool(ComponentStruct, Component, TEXT("bCompareStateToTriggerRewind"), PawnSettings.bCompareState);
		bAllSet &= SetSettingsBool(ComponentStruct, Component, TEXT("bOverridebCompareStateToTriggerRewindIncludeSimProxies"), PawnSettings.bOverrideCompareStateIncludeSimProxies);
		bAllSet &= SetSettingsBool(ComponentStruct, Component, TEXT("bCompareStateToTriggerRewindIncludeSimProxies"), PawnSettings.bCompareStateIncludeSimProxies);
		bAllSet &= SetSettingsBool(ComponentStruct, Component, TEXT("bOverrideCompareInputToTriggerRewind"), PawnSettings.bOverrideCompareInput);
		bAllSet &= SetSettingsBool(ComponentStruct, Component, TEXT("bCompareInputToTriggerRewind"), PawnSettings.bCompareInput);
		if (!bAllSet)
		{
			UE_LOGF(LogNetPhysicsTests, Error, "A property of the network physics settings data asset the test pawn sets was not found by name");
		}
		return Asset;
	}
}

ANetPhysTestSettingsPawn::ANetPhysTestSettingsPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SettingsComponent = CreateDefaultSubobject<UNetworkPhysicsSettingsComponent>(TEXT("NetworkPhysicsSettings"));
}

void ANetPhysTestSettingsPawn::PreRegisterAllComponents()
{
	/** Before the settings component registers: it hands its settings to the physics thread then, and the network physics component reads them when it initializes. */
	if (!bHasReadSettings && SettingsComponent != nullptr)
	{
		bHasReadSettings = true;
		const FNetPhysPawnSettings& PawnSettings = UE::NetPhysics::Tests::Private::GSettingsForNextPawns;
		if (PawnSettings.bHasAsset)
		{
			SettingsComponent->SettingsDataAsset = UE::NetPhysics::Tests::Private::MakeSettingsAsset(this, PawnSettings);
		}
	}
	Super::PreRegisterAllComponents();
}

void ANetPhysTestSettingsPawn::SetSettingsForNextPawns(const FNetPhysPawnSettings& InSettings)
{
	UE::NetPhysics::Tests::Private::GSettingsForNextPawns = InSettings;
}

ANetPhysTestSettingsPayloadPawn::ANetPhysTestSettingsPayloadPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Payload, ENetPhysDriveRegistration::AtInitialize, /*bInAddComponentAtInitialize*/ false);
}

FNetPhysTestDrivePayloadExternalHandler::FNetPhysTestDrivePayloadExternalHandler(const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>& InCallbackLog, UNetPhysTestDriveComponent* InDrive)
	: CallbackLog(InCallbackLog)
	, Drive(InDrive)
{
}

void FNetPhysTestDrivePayloadExternalHandler::ValidateInput_External(FNetPhysTestPawnPayloadInput& Input) const
{
	const UNetPhysTestDriveComponent* CurrentDrive = Drive.Get();
	FNetPhysTestDriveAsync* Async = CurrentDrive ? CurrentDrive->GetAsync() : nullptr;
	if (Async == nullptr)
	{
		return;
	}
	const uint8 Flags = (Input.bReceivedData ? 1 : 0) | (Input.bDataAltered ? 2 : 0) | (Input.bImportant ? 4 : 0) | FNetPhysPawnCallbackRow::PayloadModelFlag | FNetPhysPawnCallbackRow::GameThreadFlag;
	Async->LogCallback(ENetPhysPawnCallback::ValidateInput, Flags, Input.MoveX, Input.ServerFrame, Input.Marks);
	const float Clamp = CallbackLog->ValidationClamp.load();
	if (Clamp > 0.0f)
	{
		Input.MoveX = FMath::IsFinite(Input.MoveX) ? FMath::Clamp(Input.MoveX, -Clamp, Clamp) : 0.0f;
		Input.MoveY = FMath::IsFinite(Input.MoveY) ? FMath::Clamp(Input.MoveY, -Clamp, Clamp) : 0.0f;
	}
}
