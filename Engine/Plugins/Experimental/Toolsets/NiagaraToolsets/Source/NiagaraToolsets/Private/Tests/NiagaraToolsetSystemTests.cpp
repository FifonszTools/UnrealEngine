// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/ScopeExit.h"
#include "NiagaraSystem.h"
#include "NiagaraToolset_System.h"
#include "RenderingThread.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::NiagaraToolsets::Private
{
	extern bool GForceRenderingBringUpForTest;
}

BEGIN_DEFINE_SPEC(FNiagaraToolsetSystemSpec, "Niagara.Toolsets.System", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FNiagaraToolsetSystemSpec)

void FNiagaraToolsetSystemSpec::Define()
{
	It("On-demand rendering bring-up failures and re-entrancy complete with error", [this]()
	{
		// In a cold Fuel boot this probe would start rendering bring-up; skip when a host callback is already bound.
		if (FCoreRenderDelegates::TryEnsureRendering() != FCoreRenderDelegates::ERenderingBringUpResult::NotSupported)
		{
			return;
		}
		ON_SCOPE_EXIT
		{
			FCoreRenderDelegates::SetRequestRenderingBringUp(FCoreRenderDelegates::FRequestRenderingBringUp());
		};
		TGuardValue<bool> ForceBringUp(UE::NiagaraToolsets::Private::GForceRenderingBringUpForTest, true);

		TStrongObjectPtr<UNiagaraSystem> System(NewObject<UNiagaraSystem>(GetTransientPackage()));

		FCoreRenderDelegates::SetRequestRenderingBringUp(
			FCoreRenderDelegates::FRequestRenderingBringUp::CreateLambda([](FString* OutError) -> bool
			{
				if (OutError != nullptr)
				{
					*OutError = TEXT("test host failure");
				}
				return false;
			}));

		UNiagaraToolset_AsyncSystemCompileState* CompileStateResult = UNiagaraToolset_System::GetSystemCompileState(System.Get());
		if (TestNotNull(TEXT("GetSystemCompileState returns a result"), CompileStateResult))
		{
			TestTrue(TEXT("GetSystemCompileState completes synchronously on failure"), CompileStateResult->bIsComplete);
			TestTrue(TEXT("GetSystemCompileState reports host failure"), CompileStateResult->Error.Contains(TEXT("test host failure")));
		}

		UNiagaraToolset_AsyncStackIssues* StackIssuesResult = UNiagaraToolset_System::GetStackIssues(System.Get());
		if (TestNotNull(TEXT("GetStackIssues returns a result"), StackIssuesResult))
		{
			TestTrue(TEXT("GetStackIssues completes synchronously on failure"), StackIssuesResult->bIsComplete);
			TestTrue(TEXT("GetStackIssues reports host failure"), StackIssuesResult->Error.Contains(TEXT("test host failure")));
		}

		bool bNestedComplete = false;
		FString NestedError;
		FCoreRenderDelegates::SetRequestRenderingBringUp(
			FCoreRenderDelegates::FRequestRenderingBringUp::CreateLambda([&System, &bNestedComplete, &NestedError](FString* OutError) -> bool
			{
				if (UNiagaraToolset_AsyncSystemCompileState* NestedResult = UNiagaraToolset_System::GetSystemCompileState(System.Get()))
				{
					bNestedComplete = NestedResult->bIsComplete;
					NestedError = NestedResult->Error;
				}
				if (OutError != nullptr)
				{
					*OutError = TEXT("outer bring-up aborted");
				}
				return false;
			}));

		UNiagaraToolset_AsyncSystemCompileState* OuterResult = UNiagaraToolset_System::GetSystemCompileState(System.Get());
		if (TestNotNull(TEXT("Outer GetSystemCompileState returns a result"), OuterResult))
		{
			TestTrue(TEXT("Outer GetSystemCompileState completes synchronously on failure"), OuterResult->bIsComplete);
			TestTrue(TEXT("Outer GetSystemCompileState reports outer failure"), OuterResult->Error.Contains(TEXT("outer bring-up aborted")));
		}
		TestTrue(TEXT("Re-entrant GetSystemCompileState completes synchronously"), bNestedComplete);
		TestTrue(TEXT("Re-entrant GetSystemCompileState reports bring-up still in progress"), NestedError.Contains(TEXT("still in progress")));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
