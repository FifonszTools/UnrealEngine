// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestSettings.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Math/UnrealMathUtility.h"
#include "Misc/CString.h"
#include "NetPhysTestLog.h"
#include "Physics/NetworkPhysicsComponent.h"

namespace UE::NetPhysics::Tests
{

namespace Private
{
	/** Names of the console variables a live scope has set, across every scope of the process. */
	static TArray<FString>& GetOwnedCVarNames()
	{
		static TArray<FString> Names;
		return Names;
	}

	static FNetPhysPhysicsSettings ReadPhysicsSettings(const UPhysicsSettings& Object)
	{
		FNetPhysPhysicsSettings Settings;
		Settings.bTickPhysicsAsync = Object.bTickPhysicsAsync;
		Settings.AsyncFixedTimeStepSize = Object.AsyncFixedTimeStepSize;
		Settings.MaxPhysicsDeltaTime = Object.MaxPhysicsDeltaTime;
		Settings.bSubstepping = Object.bSubstepping;
		Settings.bSubsteppingAsync = Object.bSubsteppingAsync;
		Settings.PhysicsPrediction = Object.PhysicsPrediction;
		Settings.ChaosSettings = Object.ChaosSettings;
		return Settings;
	}

	static void WritePhysicsSettings(UPhysicsSettings& Object, const FNetPhysPhysicsSettings& Settings)
	{
		Object.bTickPhysicsAsync = Settings.bTickPhysicsAsync;
		Object.AsyncFixedTimeStepSize = Settings.AsyncFixedTimeStepSize;
		Object.MaxPhysicsDeltaTime = Settings.MaxPhysicsDeltaTime;
		Object.bSubstepping = Settings.bSubstepping;
		Object.bSubsteppingAsync = Settings.bSubsteppingAsync;
		Object.PhysicsPrediction = Settings.PhysicsPrediction;
		Object.ChaosSettings = Settings.ChaosSettings;
	}

	/** The priority the variable was last set at, and at least code priority, so the set takes and a later set at code priority still can. */
	static EConsoleVariableFlags GetSetPriority(const IConsoleVariable& CVar)
	{
		const uint32 Current = static_cast<uint32>(CVar.GetFlags()) & ECVF_SetByMask;
		return static_cast<EConsoleVariableFlags>(FMath::Max(Current, static_cast<uint32>(ECVF_SetByCode)));
	}

	static bool HasValue(const IConsoleVariable& CVar, const TCHAR* Value)
	{
		if (CVar.IsVariableFloat())
		{
			return CVar.GetFloat() == FCString::Atof(Value);
		}
		if (CVar.IsVariableInt())
		{
			return CVar.GetInt() == FCString::Atoi(Value);
		}
		if (CVar.IsVariableBool())
		{
			return CVar.GetBool() == FCString::ToBool(Value);
		}
		return CVar.GetString() == Value;
	}
}

FNetPhysPhysicsSettings::FNetPhysPhysicsSettings()
{
	PhysicsPrediction.bEnablePhysicsPrediction = true;
}

TConstArrayView<FNetPhysBaselineCVar> GetBaselineCVars()
{
	static const FNetPhysBaselineCVar BaselineCVars[] = {
		/** The game thread never waits inside a world tick; the fixture joins the solver after it instead, so no step is dropped below the cap. */
		{ TEXT("p.AsyncPhysicsBlockMode"), TEXT("2") },
		{ TEXT("p.MaxPhysicsStepsPerGameTick"), TEXT("3") },
		{ TEXT("p.ForceDisableAsyncPhysics"), TEXT("0") },
		{ TEXT("p.UseAsyncInterpolation"), TEXT("1") },
		{ TEXT("p.SkipPhysicsReplication"), TEXT("0") },
		{ TEXT("p.Resim.ForceSkipResim"), TEXT("0") },
		{ TEXT("p.Chaos.BubbleResim.Enable"), TEXT("0") },
		{ TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("0") },
		{ TEXT("np2.Quantization.Enabled"), TEXT("0") },
		{ TEXT("np2.Snapshot.Enable"), TEXT("0") },
		{ TEXT("np2.Resim.StartResimInsideFrame"), TEXT("0") },
		{ TEXT("np2.TickOffsetUpdateIntervalTime"), TEXT("100") },
		{ TEXT("np2.TickOffsetBufferTime"), TEXT("90") },
		{ TEXT("np2.TickOffsetCorrectionSizeTimeLimit"), TEXT("2000") },
		{ TEXT("np2.TickOffsetCorrectionTimeLimit"), TEXT("5000") },
		{ TEXT("np2.TimeDilationAmount"), TEXT("0.025") },
		{ TEXT("np2.TimeDilationEscalation"), TEXT("1") },
		{ TEXT("np2.TimeDilationEscalationDecay"), TEXT("0.05") },
		{ TEXT("np2.TimeDilationEscalationDecayMax"), TEXT("0.5") },
		{ TEXT("np2.TimeDilationMax"), TEXT("1.25") },
		{ TEXT("np2.TimeDilationMin"), TEXT("0.75") },
		{ TEXT("cadence.Enable"), TEXT("0"), /*bOptional*/ true },
	};
	return BaselineCVars;
}

TConstArrayView<FNetPhysBaselineCVar> GetBlockingPacingCVars()
{
	static const FNetPhysBaselineCVar BlockingPacingCVars[] = {
		{ TEXT("p.AsyncPhysicsBlockMode"), TEXT("1") },
		{ TEXT("p.Resim.RewindBeforeAdvance"), TEXT("0") },
		{ TEXT("p.Resim.OnlyRewindIsNotBlockingIfLastStep"), TEXT("1") },
		{ TEXT("p.Resim.ResimulateOnSpecifiedStep"), TEXT("-1") },
		{ TEXT("p.AsyncInterpolationMultiplier"), TEXT("1") },
	};
	return BlockingPacingCVars;
}

FScopedNetPhysicsSettings::~FScopedNetPhysicsSettings()
{
	RestoreAll();
}

void FScopedNetPhysicsSettings::ApplyPhysicsSettings(const FNetPhysPhysicsSettings& Settings)
{
	UPhysicsSettings* Object = UPhysicsSettings::Get();
	if (!SavedPhysicsSettings.IsSet())
	{
		SavedPhysicsSettings = Private::ReadPhysicsSettings(*Object);
	}
	Private::WritePhysicsSettings(*Object, Settings);
}

void FScopedNetPhysicsSettings::SetFrameRatio(int32 Ratio)
{
	if (!SavedFrameRatio.IsSet())
	{
		SavedFrameRatio = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
	}
	UE::NetworkPhysicsUtils::SetNetworkPhysicsFrameRatio(Ratio);
}

void FScopedNetPhysicsSettings::SetServerDeltaTime(float Seconds)
{
	if (!SavedServerDeltaTime.IsSet())
	{
		SavedServerDeltaTime = UE::NetworkPhysicsUtils::GetNetworkPhysicsServerDeltaTime();
	}
	UE::NetworkPhysicsUtils::SetNetworkPhysicsServerDeltaTime(Seconds);
}

bool FScopedNetPhysicsSettings::ApplyBaselineCVars()
{
	bool bAllSet = true;
	for (const FNetPhysBaselineCVar& CVar : GetBaselineCVars())
	{
		if (CVar.bOptional)
		{
			SetStringIfPresent(CVar.Name, CVar.Value);
		}
		else
		{
			bAllSet &= SetString(CVar.Name, CVar.Value);
		}
	}
	return bAllSet;
}

bool FScopedNetPhysicsSettings::SetInt(const TCHAR* Name, int32 Value)
{
	return Set(Name, *FString::FromInt(Value), EMissing::IsError);
}

bool FScopedNetPhysicsSettings::SetFloat(const TCHAR* Name, float Value)
{
	return Set(Name, *FString::Printf(TEXT("%.9g"), Value), EMissing::IsError);
}

bool FScopedNetPhysicsSettings::SetString(const TCHAR* Name, const TCHAR* Value)
{
	return Set(Name, Value, EMissing::IsError);
}

bool FScopedNetPhysicsSettings::SetStringIfPresent(const TCHAR* Name, const TCHAR* Value)
{
	return Set(Name, Value, EMissing::IsSkipped);
}

bool FScopedNetPhysicsSettings::Set(const TCHAR* Name, const TCHAR* Value, EMissing Missing)
{
	IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name, /*bTrackFrequentCalls*/ false);
	if (CVar == nullptr)
	{
		if (Missing == EMissing::IsSkipped)
		{
			UE_LOGF(LogNetPhysicsTests, Log, "Settings: console variable %ls is not registered, skipped", Name);
			return false;
		}
		Errors.Add(FString::Printf(TEXT("console variable %s does not exist"), Name));
		return false;
	}

	const FSavedCVar* Saved = SavedCVars.FindByPredicate([Name](const FSavedCVar& Entry) { return Entry.Name == Name; });
	if (Saved == nullptr)
	{
		TArray<FString>& OwnedNames = Private::GetOwnedCVarNames();
		if (OwnedNames.Contains(Name))
		{
			Errors.Add(FString::Printf(TEXT("console variable %s is already set by another live settings scope"), Name));
			return false;
		}
		OwnedNames.Add(Name);

		FSavedCVar NewEntry;
		NewEntry.Name = Name;
		NewEntry.Value = CVar->GetString();
		NewEntry.bIsFloat = CVar->IsVariableFloat();
		NewEntry.FloatValue = NewEntry.bIsFloat ? CVar->GetFloat() : 0.0f;
		NewEntry.Priority = static_cast<EConsoleVariableFlags>(static_cast<uint32>(CVar->GetFlags()) & ECVF_SetByMask);
		NewEntry.SetPriority = Private::GetSetPriority(*CVar);
		Saved = &SavedCVars.Add_GetRef(MoveTemp(NewEntry));
	}

	CVar->Set(Value, Saved->SetPriority);
	if (!Private::HasValue(*CVar, Value))
	{
		Errors.Add(FString::Printf(TEXT("console variable %s reads %s after it was set to %s"), Name, *CVar->GetString(), Value));
		return false;
	}
	return true;
}

void FScopedNetPhysicsSettings::RestoreAll()
{
	TArray<FString>& OwnedNames = Private::GetOwnedCVarNames();
	for (int32 Index = SavedCVars.Num() - 1; Index >= 0; --Index)
	{
		const FSavedCVar& Entry = SavedCVars[Index];
		OwnedNames.RemoveSingleSwap(Entry.Name);
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*Entry.Name, /*bTrackFrequentCalls*/ false);
		if (CVar == nullptr)
		{
			continue;
		}
		/** The set raised the priority: removing its entry lets the value and priority underneath apply again. */
		if (static_cast<uint32>(Entry.SetPriority) > static_cast<uint32>(Entry.Priority))
		{
			CVar->Unset(Entry.SetPriority);
			continue;
		}
		CVar->Set(Entry.bIsFloat ? *FString::Printf(TEXT("%.9g"), Entry.FloatValue) : *Entry.Value, Entry.SetPriority);
	}
	SavedCVars.Reset();

	if (SavedFrameRatio.IsSet())
	{
		UE::NetworkPhysicsUtils::SetNetworkPhysicsFrameRatio(SavedFrameRatio.GetValue());
		SavedFrameRatio.Reset();
	}
	if (SavedServerDeltaTime.IsSet())
	{
		UE::NetworkPhysicsUtils::SetNetworkPhysicsServerDeltaTime(SavedServerDeltaTime.GetValue());
		SavedServerDeltaTime.Reset();
	}
	if (SavedPhysicsSettings.IsSet())
	{
		Private::WritePhysicsSettings(*UPhysicsSettings::Get(), SavedPhysicsSettings.GetValue());
		SavedPhysicsSettings.Reset();
	}
	Errors.Reset();
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
