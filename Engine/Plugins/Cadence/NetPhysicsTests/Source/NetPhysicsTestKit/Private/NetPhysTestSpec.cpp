// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "HAL/PlatformTime.h"
#include "NetPhysTestDriver.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestLog.h"

namespace UE::NetPhysics::Tests
{

FNetPhysSpecBase::FNetPhysSpecBase(const FString& InName, ENetPhysRoot InRoot, const TCHAR* InPath)
	: FAutomationSpecBase(InName, false)
	, Root(InRoot)
	, Path(InPath)
{
}

FString FNetPhysSpecBase::GetBeautifiedTestName() const
{
	return FString::Printf(TEXT("%s.%s"), LexToString(Root), *Path);
}

void FNetPhysSpecBase::RedefineIfRegistriesChanged()
{
	/** Definitions are latched on first use; a driver or host registered or removed since then is not in them. */
	const uint32 Generation = FNetPhysDriverRegistry::Get().GetGeneration() + FNetPhysHostRegistry::Get().GetGeneration();
	if (bHasDefinedGeneration && DefinedGeneration != Generation)
	{
		Redefine();
	}
	DefinedGeneration = Generation;
	bHasDefinedGeneration = true;
}

void FNetPhysSpecBase::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	const_cast<FNetPhysSpecBase*>(this)->RedefineIfRegistriesChanged();
	FAutomationSpecBase::GetTests(OutBeautifiedNames, OutTestCommands);
}

bool FNetPhysSpecBase::RunTest(const FString& InParameters)
{
	RedefineIfRegistriesChanged();
	return FAutomationSpecBase::RunTest(InParameters);
}

bool FNetPhysSpecBase::Check(const TCHAR* Id, bool bCondition, const FString& Message)
{
	EvaluatedCheckIds.AddUnique(Id);
	if (bCondition)
	{
		return true;
	}
	if (NumUnjudgedScopes > 0)
	{
		UE_LOGF(LogNetPhysicsTests, Display, "UnjudgedCheckFailed Id=%ls Message=%ls", Id, *Message);
		return false;
	}
	if (!bRunningControl)
	{
		AddError(FString::Printf(TEXT("[%s] %s"), Id, *Message));
		return false;
	}
	if (!FailedChecks.ContainsByPredicate([Id](const FFailedCheck& Failed) { return Failed.Id == Id; }))
	{
		FailedChecks.Add({ Id, Message });
	}
	UE_LOGF(LogNetPhysicsTests, Log, "ControlCheckFailed Id=%ls Message=%ls", Id, *Message);
	return false;
}

void FNetPhysSpecBase::ForEachDriver(TFunction<void(const FNetPhysCaseContext&)> InnerTests)
{
	ForEachDriverOf(FNetPhysDriverRegistry::Get().GetNames(), MoveTemp(InnerTests));
}

void FNetPhysSpecBase::ForEachDriverOf(TConstArrayView<FName> DriverNames, TFunction<void(const FNetPhysCaseContext&)> InnerTests)
{
	for (int32 DriverIndex = 0; DriverIndex < DriverNames.Num(); ++DriverIndex)
	{
		const FName DriverName = DriverNames[DriverIndex];
		if (!FNetPhysDriverRegistry::Get().IsRegistered(DriverName))
		{
			continue;
		}
		Describe(DriverName.ToString(), [this, DriverName, InnerTests]()
		{
			DefiningContext = FNetPhysCaseContext{ DriverName, NAME_None };
			AfterEach([this]()
			{
				Fixture.TearDown();
			});
			InnerTests(DefiningContext);
			DefiningContext = FNetPhysCaseContext();
		});
	}
}

void FNetPhysSpecBase::It(const FString& InDescription, TFunction<void()> Body, UE::FSourceLocation Location)
{
	if (Root == ENetPhysRoot::Main)
	{
		FAutomationSpecBase::It(InDescription, MoveTemp(Body), Location);
	}
}

void FNetPhysSpecBase::ForEachHostAndDriver(TFunction<void(const FNetPhysCaseContext&)> InnerTests)
{
	ForEachHostAndDriverOf(FNetPhysDriverRegistry::Get().GetNames(), MoveTemp(InnerTests));
}

void FNetPhysSpecBase::ForEachHostAndDriverOf(TConstArrayView<FName> DriverNameView, TFunction<void(const FNetPhysCaseContext&)> InnerTests)
{
	const TArray<FName> HostNames = FNetPhysHostRegistry::Get().GetNames();
	const TArray<FName> DriverNames = TArray<FName>(DriverNameView).FilterByPredicate([](FName DriverName) { return FNetPhysDriverRegistry::Get().IsRegistered(DriverName); });
	for (int32 HostIndex = 0; HostIndex < HostNames.Num(); ++HostIndex)
	{
		const FName HostName = HostNames[HostIndex];
		Describe(HostName.ToString(), [this, HostName, DriverNames, InnerTests]()
		{
			for (int32 DriverIndex = 0; DriverIndex < DriverNames.Num(); ++DriverIndex)
			{
				const FName DriverName = DriverNames[DriverIndex];
				Describe(DriverName.ToString(), [this, HostName, DriverName, InnerTests]()
				{
					DefiningContext = FNetPhysCaseContext{ DriverName, HostName };
					DefiningHostCapabilities = FNetPhysHostRegistry::Get().GetCapabilities(HostName);
					AfterEach([this]()
					{
						Fixture.TearDown();
					});
					InnerTests(DefiningContext);
					DefiningContext = FNetPhysCaseContext();
					DefiningHostCapabilities = ENetPhysHostCapability::None;
				});
			}
		});
	}
}

void FNetPhysSpecBase::DefineRouted(const FString& CaseId, const FString& Name, ENetPhysHostCapability Needs, TFunction<void()> RunBody, UE::FSourceLocation Location)
{
	const FNetPhysRouting Routing = SelectRoot(CaseId, DefiningContext.Host, DefiningContext.Driver, Needs, DefiningHostCapabilities, GetPendingList());
	if (Routing.Root != Root)
	{
		return;
	}
	if (Routing.MissingCapabilities != ENetPhysHostCapability::None)
	{
		const FString HostName = DefiningContext.Host.ToString();
		const uint32 MissingFlags = static_cast<uint32>(Routing.MissingCapabilities);
		FAutomationSpecBase::It(Name, [this, HostName, MissingFlags]()
		{
			AddError(FString::Printf(TEXT("the %s host lacks a capability this case needs (ENetPhysHostCapability flags 0x%x)"), *HostName, MissingFlags));
		}, Location);
		return;
	}
	FString PendingNote;
	if (Routing.Entry != nullptr)
	{
		PendingNote = FString::Printf(TEXT("Kind=%s Side=%s Reason=%s"), Routing.Entry->Kind == ENetPhysPendingKind::EntityGap ? TEXT("EntityGap") : TEXT("KnownGap"), LexToString(Routing.Entry->Side), Routing.Entry->Reason ? Routing.Entry->Reason : TEXT(""));
	}
	FAutomationSpecBase::It(Name, [this, PendingNote, RunBody]()
	{
		if (!PendingNote.IsEmpty())
		{
			UE_LOGF(LogNetPhysicsTests, Display, "PendingCase Path=%ls %ls", *GetTestFullName(), *PendingNote);
		}
		RunBody();
	}, Location);
}

void FNetPhysSpecBase::Case(const FString& Name, TFunction<void()> Body, ENetPhysHostCapability Needs, UE::FSourceLocation Location)
{
	DefineRouted(FString(GetCaseId(Name)), Name, Needs, [this, Body]()
	{
		BeginCase(/*bIsControl*/ false);
		Body();
		EndCase(/*bWasControl*/ false);
	}, Location);
}

void FNetPhysSpecBase::Control(const FString& CaseId, std::initializer_list<const TCHAR*> ExpectedFailures, TFunction<void()> Body, ENetPhysHostCapability Needs, UE::FSourceLocation Location)
{
	TArray<FString> Expected;
	Expected.Reserve(static_cast<int32>(ExpectedFailures.size()));
	for (const TCHAR* ExpectedId : ExpectedFailures)
	{
		Expected.Add(ExpectedId);
	}
	DefineRouted(CaseId, CaseId + TEXT(" Control"), Needs, [this, Expected, Body]()
	{
		BeginCase(/*bIsControl*/ true);
		Body();
		EndControl(Expected);
		EndCase(/*bWasControl*/ true);
	}, Location);
}

FNetPhysFixtureOptions FNetPhysSpecBase::MakeFixtureOptions(const FNetPhysCaseContext& Context) const
{
	FNetPhysFixtureOptions Options;
	Options.Driver = Context.Driver;
	Options.Host = Context.Host;
	Options.Worlds.Description = GetTestFullName();
	return Options;
}

void FNetPhysSpecBase::LogValue(const TCHAR* Key, double Value)
{
	UE_LOGF(LogNetPhysicsTests, Display, "Value Path=%ls %ls=%.9g", *RunningCasePath, Key, Value);
}

void FNetPhysSpecBase::BeginCase(bool bIsControl)
{
	RunningCasePath = GetTestFullName();
	RunningCaseStartSeconds = FPlatformTime::Seconds();
	bRunningControl = bIsControl;
	RecorderHash = FNetPhysRecorderHash();
	EvaluatedCheckIds.Reset();
	FailedChecks.Reset();
}

void FNetPhysSpecBase::EndCase(bool bWasControl)
{
	bRunningControl = false;
	if (bWasControl)
	{
		/** A control runs with a mechanism off, often in a state the engine does not repeat bit for bit, so its hash is not held against other runs. */
		UE_LOGF(LogNetPhysicsTests, Display, "ControlRecorderHash Path=%ls Hash=%016llx Rows=%d", *RunningCasePath, RecorderHash.GetValue(), RecorderHash.GetNumRows());
	}
	else
	{
		UE_LOGF(LogNetPhysicsTests, Display, "RecorderHash Path=%ls Hash=%016llx Rows=%d", *RunningCasePath, RecorderHash.GetValue(), RecorderHash.GetNumRows());
	}
	UE_LOGF(LogNetPhysicsTests, Display, "CaseSeconds Path=%ls Seconds=%.3f", *RunningCasePath, FPlatformTime::Seconds() - RunningCaseStartSeconds);
}

void FNetPhysSpecBase::EndControl(const TArray<FString>& ExpectedFailures)
{
	TArray<FString> Differences;
	for (const FString& ExpectedId : ExpectedFailures)
	{
		if (!FailedChecks.ContainsByPredicate([&ExpectedId](const FFailedCheck& Failed) { return Failed.Id == ExpectedId; }))
		{
			Differences.Add(FString::Printf(TEXT("%s had to fail and %s"), *ExpectedId, EvaluatedCheckIds.Contains(ExpectedId) ? TEXT("passed") : TEXT("was not evaluated")));
		}
	}
	for (const FFailedCheck& Failed : FailedChecks)
	{
		if (!ExpectedFailures.Contains(Failed.Id))
		{
			Differences.Add(FString::Printf(TEXT("%s failed and was not named: %s"), *Failed.Id, *Failed.Message));
		}
	}
	/** From here an error is the control's own. */
	bRunningControl = false;
	if (Differences.IsEmpty())
	{
		UE_LOGF(LogNetPhysicsTests, Display, "ControlPassed Path=%ls Failed=%ls", *RunningCasePath, *FString::Join(ExpectedFailures, TEXT(",")));
		return;
	}
	AddError(FString::Printf(TEXT("Control: %s"), *FString::Join(Differences, TEXT("; "))));
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
