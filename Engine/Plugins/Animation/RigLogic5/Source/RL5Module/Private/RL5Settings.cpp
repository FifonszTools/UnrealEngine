// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RL5Settings.h"

#include "HAL/IConsoleManager.h"
#include "RL5Module.h"
#include "UObject/Class.h"

#if WITH_EDITOR
#include "Misc/DataDrivenPlatformInfoRegistry.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(RL5Settings)

namespace UE::RL5Module::Private
{
	static void SetByProjectSetting(const TCHAR* Name, int32 Value)
	{
		if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			Variable->Set(Value, ECVF_SetByProjectSetting);
		}
	}

	static void SetByProjectSetting(const TCHAR* Name, float Value)
	{
		if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			Variable->Set(Value, ECVF_SetByProjectSetting);
		}
	}

	static void SetByProjectSetting(const TCHAR* Name, const FString& Value)
	{
		if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			Variable->Set(*Value, ECVF_SetByProjectSetting);
		}
	}

	int64 EnumeratorValueOf(const UEnum& Enum, const FString& Name)
	{
		if (Name.IsEmpty())
		{
			return INDEX_NONE;
		}
		const int64 Value = Enum.GetValueByNameString(Name);
		if (Value == INDEX_NONE)
		{
			UE_LOGF(LogRL5, Warning, "%ls names no enumerator of %ls: it overrides nothing", *Name, *Enum.GetName());
		}
		return Value;
	}
}

FName URL5Settings::GetCategoryName() const
{
	return TEXT("Plugins");
}

#if WITH_EDITOR
void URL5Settings::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	SetConsoleVariableDefaults();
}

ERL5FloatingPointType URL5Settings::GetFloatingPointType(FName Platform) const
{
	switch (static_cast<ERL5CookedFloatingPointType>(FloatingPointType.GetValueForPlatform(Platform)))
	{
	case ERL5CookedFloatingPointType::Float:
		return ERL5FloatingPointType::Float;
	case ERL5CookedFloatingPointType::HalfFloat:
		return OfTargetBuild(Platform).bHalfFloats ? ERL5FloatingPointType::HalfFloat : ERL5FloatingPointType::Float;
	default:
		return OfTargetBuild(Platform).bHalfFloats && FDataDrivenPlatformInfoRegistry::GetPlatformInfo(Platform).PlatformGroupName != FName(TEXT("Desktop")) ? ERL5FloatingPointType::HalfFloat : ERL5FloatingPointType::Float;
	}
}

ERL5FloatingPointModel URL5Settings::GetFloatingPointModel(FName Platform) const
{
	return FloatingPointModel.GetValueForPlatform(Platform) == static_cast<int32>(ERL5FloatingPointModel::Fast) ? ERL5FloatingPointModel::Fast : ERL5FloatingPointModel::Precise;
}

ERL5InstructionSet URL5Settings::GetInstructionSet(FName Platform) const
{
	const int32 Value = InstructionSet.GetValueForPlatform(Platform);
	if (Value <= static_cast<int32>(ERL5InstructionSet::Any) || Value > static_cast<int32>(ERL5InstructionSet::NEON))
	{
		return OfProcessorFamily(Platform);
	}
	const ERL5InstructionSet Named = static_cast<ERL5InstructionSet>(Value);
	const FRL5TargetBuild Build = OfTargetBuild(Platform);
	const bool bBuilt = Named == ERL5InstructionSet::Scalar || (Named == ERL5InstructionSet::NEON ? Build.bArm : Build.bX86);
	return bBuilt ? Named : OfProcessorFamily(Platform);
}

ERL5InstructionSet URL5Settings::GetCookedInstructionSet(FName Platform) const
{
	switch (static_cast<ERL5CookedJointsLayout>(JointsLayout.GetValueForPlatform(Platform)))
	{
	case ERL5CookedJointsLayout::SixteenRows:
		return ERL5InstructionSet::AVX;
	case ERL5CookedJointsLayout::EightRows:
		return OfTargetBuild(Platform).bArm ? ERL5InstructionSet::NEON : ERL5InstructionSet::SSE;
	case ERL5CookedJointsLayout::FollowTheCookingMachine:
		return FRL5Configuration::OfPlatform(n2io::PersistentId(), nullptr).Resolved().InstructionSet;
	default:
		return OfProcessorFamily(Platform);
	}
}

TOptional<FRL5TargetBuild> URL5Settings::FindTargetBuild(FName Platform)
{
	struct FEntry
	{
		const TCHAR* Name;
		FRL5TargetBuild Build;
	};
	// Half floats: RL5Lib.Build.cs names Win64, Linux, LinuxArm64, Mac, Android and the IOS group; RL5Lib_Nintendo (Switch,
	// Switch2), RL5Lib_PS4, RL5Lib_PS5, RL5Lib_XB1 and RL5Lib_XSX name them themselves; WinGDK and Wasm have none.
	const FEntry Entries[] = {
		{TEXT("Windows"), {true, true, false}},
		{TEXT("WinGDK"), {false, true, false}},
		{TEXT("Linux"), {true, true, false}},
		{TEXT("LinuxArm64"), {true, false, true}},
		{TEXT("Mac"), {true, true, true}},
		{TEXT("IOS"), {true, false, true}},
		{TEXT("TVOS"), {true, false, true}},
		{TEXT("VisionOS"), {true, false, true}},
		{TEXT("Android"), {true, true, true}},
		{TEXT("Switch"), {true, false, true}},
		{TEXT("Switch2"), {true, false, true}},
		{TEXT("PS4"), {true, true, false}},
		{TEXT("PS5"), {true, true, false}},
		{TEXT("XB1"), {true, true, false}},
		{TEXT("XSX"), {true, true, false}},
		{TEXT("Wasm"), {false, false, false}},
	};
	for (const FEntry& Entry : Entries)
	{
		if (Platform == FName(Entry.Name))
		{
			return Entry.Build;
		}
	}
	return TOptional<FRL5TargetBuild>();
}

FRL5TargetBuild URL5Settings::OfTargetBuild(FName Platform)
{
	return FindTargetBuild(Platform).Get(FRL5TargetBuild{false, true, true});
}

ERL5InstructionSet URL5Settings::OfProcessorFamily(FName Platform)
{
	const FRL5TargetBuild Build = OfTargetBuild(Platform);
	return Build.bArm ? ERL5InstructionSet::NEON : Build.bX86 ? ERL5InstructionSet::AVX : ERL5InstructionSet::Scalar;
}
#endif

void URL5Settings::SetConsoleVariableDefaults() const
{
	using namespace UE::RL5Module::Private;

	check(IsInGameThread());
	SetByProjectSetting(TEXT("a.RigLogic5.RepresentationPolicy"), StaticEnum<ERL5RepresentationPolicy>()->GetNameStringByValue(static_cast<int64>(RepresentationPolicy)));
	SetByProjectSetting(TEXT("a.RigLogic5.ResidencyEvictionDelay"), ResidencyEvictionDelay);
	SetByProjectSetting(TEXT("a.RigLogic5.ResidencyRetryDelay"), ResidencyRetryDelay);
	SetByProjectSetting(TEXT("a.RigLogic5.StreamInEditor"), bStreamInEditor ? 1 : 0);
}
