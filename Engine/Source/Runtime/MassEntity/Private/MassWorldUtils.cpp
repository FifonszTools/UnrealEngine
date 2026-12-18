// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassWorldUtils.h"
#include "MassEntityHooks.h"
#include "Mass/EntityUtils.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityTrace.h"
#include "MassEntitySubsystem.h"
#include "Mass/TypeManager.h"
#include "CoreGlobals.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/World.h"
#include "Internationalization/Text.h"
#include "ObjectTraceDefines.h"
#include "ObjectTrace.h"
#if OBJECT_TRACE_ENABLED && UE_MASS_TRACE_ENABLED
#include "Trace/Trace.h"
#endif // OBJECT_TRACE_ENABLED && UE_MASS_TRACE_ENABLED
#include "UObject/Class.h"
#if WITH_EDITOR
#include "Editor.h"
#endif // WITH_EDITOR

namespace UE::Mass::Utils
{
EProcessorExecutionFlags GetProcessorExecutionFlagsForWorld(const UWorld& World)
{
#if WITH_EDITOR
	if (World.IsEditorWorld() && !World.IsGameWorld())
	{
		return EProcessorExecutionFlags::EditorWorld;
	}
#endif // WITH_EDITOR

	switch (const ENetMode NetMode = World.GetNetMode())
	{
	case NM_ListenServer:
		return EProcessorExecutionFlags::Client | EProcessorExecutionFlags::Server;
	case NM_DedicatedServer:
		return EProcessorExecutionFlags::Server;
	case NM_Client:
		return EProcessorExecutionFlags::Client;
	case NM_Standalone:
		return EProcessorExecutionFlags::Standalone;
	default:
		checkf(false, TEXT("Unsupported ENetMode type (%i) found while determining MASS processor execution flags."), NetMode);
		return EProcessorExecutionFlags::None;
	}
}

ENetMode GetNetModeForExecutionFlags(const EProcessorExecutionFlags ExecutionFlags)
{
	switch (ExecutionFlags)
	{
	case EProcessorExecutionFlags::Standalone:
		return NM_Standalone;
	case EProcessorExecutionFlags::Server:
		return NM_DedicatedServer;
	case EProcessorExecutionFlags::Client:
		return NM_Client;
	case EProcessorExecutionFlags::Client | EProcessorExecutionFlags::Server:
		return NM_ListenServer;
	default:
		checkf(false, TEXT("Execution flags %i do not describe a single world's net mode."), static_cast<int32>(ExecutionFlags));
		break;
	}
	return NM_Standalone;
}

FText GetExecutionTargetDisplayName(const EProcessorExecutionFlags ExecutionFlags)
{
	return UEnum::GetDisplayValueAsText(GetNetModeForExecutionFlags(ExecutionFlags));
}

EProcessorExecutionFlags DetermineProcessorExecutionFlags(const UWorld* World, EProcessorExecutionFlags ExecutionFlagsOverride)
{
	if (ExecutionFlagsOverride != EProcessorExecutionFlags::None)
	{
		return ExecutionFlagsOverride;
	}
	if (World)
	{
		return GetProcessorExecutionFlagsForWorld(*World);
	}

#if WITH_EDITOR
	if (GEditor)
	{
		return EProcessorExecutionFlags::Editor;
	}
#endif // WITH_EDITOR
	return EProcessorExecutionFlags::All;
}

uint8 DetermineProcessorSupportedTickTypes(const UWorld* World)
{
#if WITH_EDITOR
	if (World != nullptr && GetProcessorExecutionFlagsForWorld(*World) == EProcessorExecutionFlags::EditorWorld)
	{
		return MAX_uint8;
	}
#endif // WITH_EDITOR
	return (1 << LEVELTICK_All) | (1 << LEVELTICK_TimeOnly);
}

FMassEntityManager* GetEntityManager(const UObject* WorldContextObject)
{
	return WorldContextObject
		? GetEntityManager(WorldContextObject->GetWorld())
		: nullptr;
}

FMassEntityManager* GetEntityManager(const UWorld* World)
{
	UMassEntitySubsystem* EntityManager = UWorld::GetSubsystem<UMassEntitySubsystem>(World);
	return EntityManager
		? &EntityManager->GetMutableEntityManager()
		: nullptr;
}

FMassEntityManager& GetEntityManagerChecked(const UWorld& World)
{
	UMassEntitySubsystem* EntityManager = UWorld::GetSubsystem<UMassEntitySubsystem>(&World);
	check(EntityManager);
	return EntityManager->GetMutableEntityManager();
}

bool IsGameThreadOnlySubsystem(const TSubclassOf<USubsystem> SubsystemClass, const TSharedRef<FMassEntityManager>& EntityManager)
{
	const UE::Mass::FTypeInfo* TypeInfo = EntityManager->GetTypeManager().GetTypeInfo(SubsystemClass);
	if (ensureMsgf(TypeInfo, TEXT("Failed to find type information for %s"), *GetNameSafe(SubsystemClass)))
	{
		const UE::Mass::FSystemTypeTraits* SystemTraits = TypeInfo->GetAsSystemTraits();
		if (ensureMsgf(SystemTraits, TEXT("Type information for %s doesn't represent subsystem traits"), *GetNameSafe(SubsystemClass)))
		{
			return SystemTraits->bGameThreadOnly;
		}
	}
	// using `true` as default as the safer one of the options
	// since it's safer to run everything on GT rather than on an arbitrary thread
	return true;
}

namespace Private
{
	EProcessorExecutionFlags DetermineOwnerExecutionFlags(const UObject* Owner, const EProcessorExecutionFlags ExecutionFlagsOverride)
	{
		return DetermineProcessorExecutionFlags(Owner ? Owner->GetWorld() : nullptr, ExecutionFlagsOverride);
	}

#if WITH_MASSENTITY_DEBUG
	FString DebugGetOwnerNetModeDescription(const UObject* Owner)
	{
		const UWorld* World = Owner ? Owner->GetWorld() : nullptr;
		return World ? ToString(World->GetNetMode()) : FString(TEXT("None"));
	}
#endif // WITH_MASSENTITY_DEBUG

#if UE_MASS_TRACE_ENABLED
	// Game-thread negative cache for ObjectChannel so -trace=default,mass (MassChannel on, ObjectChannel off)
	// pays at most one EnumerateChannels scan per frame instead of one per entity event.
	uint64 GLastObjectChannelDisabledFrame = MAX_uint64;

	bool IsObjectTraceChannelEnabled()
	{
#if OBJECT_TRACE_ENABLED
		if (GLastObjectChannelDisabledFrame == GFrameCounter)
		{
			return false;
		}
		bool bEnabled = false;
		UE::Trace::EnumerateChannels(
			[](const UE::Trace::FChannelInfo& Info, void* User) -> bool
			{
				if (Info.Name != nullptr
					&& (FCStringAnsi::Stricmp(Info.Name, "Object") == 0
						|| FCStringAnsi::Stricmp(Info.Name, "ObjectChannel") == 0))
				{
					*static_cast<bool*>(User) = Info.bIsEnabled;
					return false;
				}
				return true;
			}
			, &bEnabled);
		if (!bEnabled)
		{
			GLastObjectChannelDisabledFrame = GFrameCounter;
		}
		return bEnabled;
#else
		return false;
#endif // OBJECT_TRACE_ENABLED
	}

	uint64 GetOwnerTraceId(const UObject* Owner, const bool bEmitTraceObject, bool& bOutDidEmitTraceObject, bool& bOutIsFilteredOut)
	{
		bOutDidEmitTraceObject = false;
		bOutIsFilteredOut = false;
#if OBJECT_TRACE_ENABLED
		if (Owner != nullptr)
		{
			bOutIsFilteredOut = CANNOT_TRACE_OBJECT(Owner->GetWorld());
			if (bEmitTraceObject && !bOutIsFilteredOut)
			{
				const bool bEmittedNow = FObjectTrace::OutputObject(Owner);
				if (bEmittedNow)
				{
					GLastObjectChannelDisabledFrame = MAX_uint64;
					bOutDidEmitTraceObject = true;
				}
				else
				{
					// OutputObject returns false both when tracing is suppressed and when Owner was already traced in this session.
					// Stamp the generation when Owner is known to be recorded in ObjectTrace, and retry later if suppressed.
					// @todo Expose a query on FObjectTrace (e.g. IsObjectTraced / IsTracingEnabledForObject) so this does not
					// mirror OutputObject's CDO gating or fall back to EnumerateChannels.
					bOutDidEmitTraceObject = !Owner->HasAnyFlags(RF_ClassDefaultObject)
						&& IsObjectTraceChannelEnabled();
				}
			}
			return FObjectTrace::GetObjectId(Owner);
		}
#endif // OBJECT_TRACE_ENABLED
		return 0;
	}
#endif // UE_MASS_TRACE_ENABLED
} // namespace Private

void BindWorldUtilsHooks()
{
	DetermineOwnerExecutionFlagsHook.store(&UE::Mass::Utils::Private::DetermineOwnerExecutionFlags, std::memory_order_release);
#if WITH_MASSENTITY_DEBUG
	DebugGetOwnerNetModeDescriptionHook.store(&UE::Mass::Utils::Private::DebugGetOwnerNetModeDescription, std::memory_order_release);
#endif // WITH_MASSENTITY_DEBUG
#if UE_MASS_TRACE_ENABLED
	UE::Mass::Trace::GetOwnerTraceIdHook.store(&UE::Mass::Utils::Private::GetOwnerTraceId, std::memory_order_release);
#endif // UE_MASS_TRACE_ENABLED
}

void UnbindWorldUtilsHooks()
{
	DetermineOwnerExecutionFlagsHook.store(nullptr, std::memory_order_release);
#if WITH_MASSENTITY_DEBUG
	DebugGetOwnerNetModeDescriptionHook.store(nullptr, std::memory_order_release);
#endif // WITH_MASSENTITY_DEBUG
#if UE_MASS_TRACE_ENABLED
	UE::Mass::Trace::GetOwnerTraceIdHook.store(nullptr, std::memory_order_release);
#endif // UE_MASS_TRACE_ENABLED
}

} // namespace UE::Mass::Utils
