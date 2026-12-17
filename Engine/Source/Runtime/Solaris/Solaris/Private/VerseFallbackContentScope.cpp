// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseFallbackContentScope.h"

#include "CoreGlobals.h"
#include "Templates/SharedPointer.h"
#include "UObject/Package.h"
#include "UObject/Stack.h"
#include "VerseBPVerseDialect.h"
#include "IBPVerseEngineHooks.h"
#include "ISolarisEngineHooks.h"
#include "VerseRenewableContentScope.h"
#include "VerseVM/VVMContentScope.h"

namespace Verse::FallbackContentScope
{
namespace
{
	FRenewableContentScope ProcessScope;

	// Why a fallback remains now that dialect classes carry an entry thunk and the Blueprint VM reaches it from
	// script-to-script calls as well: the thunk is only installed on dialect classes (by the UObject generator, or on
	// load by FVerseVMEngineEnvironment::PostLoadVerseClass), so a function of any other Verse class still arrives with
	// no guard. If such a function does `spawn{}`, USolarisCoroutineLibrary::TaskMake asks GetActiveOrFallbackScope()
	// and must get the scope of the object of the top script frame. Note the fallback is not consulted by
	// verse::FContentScopeGuard::IsActive(): Verse that requires an active guard (Sleep) needs the thunk's.
	const TSharedRef<verse::FContentScope>& Resolve()
	{
#if WITH_ENGINE
		if (IsInGameThread())
		{
			BPVerseInterop::IBPVerseEngineHooks& BPVerseEngineHooks = BPVerseInterop::IBPVerseEngineHooks::Get();
			ISolarisEngineHooks& SolarisEngineHooks = ISolarisEngineHooks::Get();
			if (const FFrame* Frame = FFrame::GetThreadLocalTopStackFrame(); Frame && Frame->Object)
			{
				UObject* FrameObject = Frame->Object;
				if (BPVerseDialect::AreActorScopesEnabled() && BPVerseDialect::IsBPVerseDialectClass(FrameObject->GetClass()))
				{
					if (const TSharedRef<verse::FContentScope>* ActorScope = BPVerseEngineHooks.FindScopeForObject(FrameObject))
					{
						return *ActorScope;
					}
				}
				else if (const TSharedRef<verse::FContentScope>* WorldScope = SolarisEngineHooks.FindWorldScope(FrameObject->GetWorld()))
				{
					return *WorldScope;
				}
			}

			// No script frame with a world: outside a tick the global world still names the right one, play-in-editor
			// switches it before BeginPlay.
			if (const TSharedRef<verse::FContentScope>* WorldScope = SolarisEngineHooks.FindWorldScope(SolarisEngineHooks.GetFallbackWorld()))
			{
				return *WorldScope;
			}
		}
#endif
		return ProcessScope.Get(GetTransientPackage());
	}

	// The Blueprint VM's inner entry for the dialect entry thunk: the script function's bytecode, through
	// UObject::ProcessInternal as UFunction::Bind left it. A Verse runtime error on the Blueprint VM
	// (Verse::RaiseVerseRuntimeError) terminates the active content scope and aborts the top script frame
	// (EBlueprintExceptionType::AbortExecution). The abort reaches this frame from any script frame it called
	// (ProcessScriptFunction passes it up), and ProcessInternal zeroes the return value of an aborted frame. It is an error
	// of this call only if the scope the call ran under was terminated: an abort for another reason (a Blueprint
	// exception), or from a nested entry under another actor's scope, is not.
	BPVerseDialect::EEntryResult RunScriptFunction(FNativeFuncPtr ProcessInternal, UObject* Context, FFrame& Stack, RESULT_DECL)
	{
		ProcessInternal(Context, Stack, RESULT_PARAM);
		const bool bError = Stack.bAbortingExecution && verse::FContentScopeGuard::IsActive() && verse::FContentScopeGuard::GetActiveScope()->WasTerminated();
		return bError ? BPVerseDialect::EEntryResult::Error : BPVerseDialect::EEntryResult::Completed;
	}
}

const TSharedRef<verse::FContentScope>& GetActiveOrFallbackScope()
{
	return verse::FContentScopeGuard::IsActive() ? verse::FContentScopeGuard::GetActiveScope() : Resolve();
}

const TSharedRef<verse::FContentScope>* TryGetEntryScope()
{
	return verse::FContentScopeGuard::IsActive() ? nullptr : &Resolve();
}

void Startup()
{
	// The dialect entry thunk resolves its scope here and runs the Blueprint VM's inner entry. Kept past Shutdown: a
	// thunk installed on a class that outlives the module still reaches the process scope, as it did when it called this
	// file directly.
	BPVerseDialect::SetEntryHooks({ &TryGetEntryScope, &RunScriptFunction });
}

void Shutdown()
{
	ProcessScope.Terminate();
}
}
