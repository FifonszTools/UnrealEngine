// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SceneGraphScope.h"

#include "Entity.h"
#include "EntityRegistryBase.h"
#include "HAL/IConsoleManager.h"

namespace UE::SceneGraphAPI
{
	enum class ECacheMode : int32
	{
		NoCaching = 0,
		CachingEnabled,
		CachingAndVerification,
		CachingAndVerificationVerbose,
		MaxCacheModes
	};

	static bool IsValidCacheMode(int32 CacheMode)
	{
		return ((ECacheMode)CacheMode >= ECacheMode::NoCaching) && ((ECacheMode)CacheMode < ECacheMode::MaxCacheModes);
	}

	thread_local FSceneGraphContext* GActiveSceneGraphContext = nullptr;

	// Keep track of the changes and revert back if the user tries to change the value of the cvar when the context is active.

	int32 GSceneGraphScopeCachingMode = 0;
	int32 GPrevSceneGraphScopeCachingMode = GSceneGraphScopeCachingMode;

	FAutoConsoleVariableRef CVarSceneGraphScopeCachingMode(
		TEXT("SceneGraphScope.CachingMode"),
		GSceneGraphScopeCachingMode,
		TEXT("Scene Graph Scope uses Scene Graph Context for Caching common subsystems and content scope owners/components: 0 = No Caching, 1 = Enable Caching, 2 = Verify Cached and Resolved members, 3 = Verification with Logging"),
		FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* CVarEnableCachingPtr)
		{
			const int32 CurrentValue = CVarEnableCachingPtr->GetInt();
			bool bResetCVar = false;
			if (!IsValidCacheMode(CurrentValue))
			{
				UE_LOGF(LogEntity, Error, "Can't change the value of Cvar: SceneGraphScope.CachingMode. Provided Invalid Value [%d]", CurrentValue);
				bResetCVar = true;
			}
			else if (GActiveSceneGraphContext != nullptr)
			{
				UE_LOGF(LogEntity, Error, "Can't change the value of Cvar: SceneGraphScope.CachingMode. A SceneGraphContext is already active.");
				bResetCVar = true;
			}

			if (bResetCVar)
			{
				// Using ECVF_Set_SetOnly_Unsafe otherwise this will keep calling itself recursively alternating between the values of the variable.
				const EConsoleVariableFlags CurrentSetBy = (EConsoleVariableFlags)(CVarEnableCachingPtr->GetFlags() & ECVF_SetByMask);
				CVarEnableCachingPtr->Set<int32>(GPrevSceneGraphScopeCachingMode, (EConsoleVariableFlags)(CurrentSetBy | ECVF_Set_SetOnly_Unsafe));
				return;
			}

			GPrevSceneGraphScopeCachingMode = CurrentValue;
		}),
		ECVF_Default);

	bool FSceneGraphScope::IsCachingEnabled()
	{
		return (ECacheMode)GSceneGraphScopeCachingMode >= ECacheMode::CachingEnabled;
	}

	bool FSceneGraphScope::IsVerifyingCachedValues()
	{
		return (ECacheMode)GSceneGraphScopeCachingMode > ECacheMode::CachingEnabled;
	}

	bool FSceneGraphScope::IsVerifyingWithLogs()
	{
		return (ECacheMode)GSceneGraphScopeCachingMode > ECacheMode::CachingAndVerification;
	}

	enum class EContextReuseResult : uint8
	{
		CanReuse,
		NoPreviousContext,
		WorldChanged,
		EntityChanged,
	};

	static constexpr const TCHAR* LexToString(EContextReuseResult ContextReuseResult)
	{
		switch (ContextReuseResult)
		{
		case EContextReuseResult::CanReuse: return TEXT("CanReuse");
		case EContextReuseResult::NoPreviousContext: return TEXT("NoPreviousContext");
		case EContextReuseResult::WorldChanged: return TEXT("WorldChanged");
		case EContextReuseResult::EntityChanged: return TEXT("EntityChanged");
		default: return TEXT("Unknown Value");
		}
	}

	FSceneGraphScope::FSceneGraphScope(
		const TCHAR* ScopeNameString,
		TNotNull<const verse::entity*> Entity,
		const UWorld* World /*= nullptr*/)
		: PreviousActiveContext(GActiveSceneGraphContext)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FSceneGraphScope::FSceneGraphScope);
		const UWorld* CurrentWorld = (World ? World : Entity->GetWorld());

		if (!IsCachingEnabled())
		{
			Context.Emplace(/*IsCachingEnabled*/ false);
			Context->LastProcessedEntity = Entity;
			Context->CurrentWorld = CurrentWorld;
		}
		else
		{
			EContextReuseResult ContextReuseResult = CanReusePreviousContext(Entity, CurrentWorld);
			if (ContextReuseResult != EContextReuseResult::CanReuse)
			{
				if (ContextReuseResult == EContextReuseResult::NoPreviousContext || ContextReuseResult == EContextReuseResult::WorldChanged)
				{
					Context.Emplace(/*IsCachingEnabled*/ true);
				}
				else
				{
					Context = *PreviousActiveContext;
				}

				switch (ContextReuseResult)
				{
				case EContextReuseResult::NoPreviousContext:
					[[fallthrough]];
				case EContextReuseResult::WorldChanged:
				{
					Context->CurrentWorld = CurrentWorld;
					Context->CachedEntityRegistry = CurrentWorld ? UEntityRegistryBase::GetFromWorld(CurrentWorld) : nullptr;

					[[fallthrough]];
				}
				case EContextReuseResult::EntityChanged:
				{
					Context->LastProcessedEntity = Entity;

					// Clear the leftover content scope values copied from the previous context. TContentScopeGuard will be assigning resolved values
					// later.
					Context->CachedContentScopeOwner = nullptr;
					Context->CachedContentScope.Reset();
					break;
				}
				default:
					ensure(false);
				}
			}

			if (IsVerifyingCachedValues())
			{
				const FSceneGraphContext& ResolvedContext = GetContext();
				if (IsVerifyingWithLogs())
				{
					UE_LOGF(LogEntity, Display, "%ls(%p)[%ls]: ContextReuseResult [%ls] PreviousActiveContext [%p] Context {%ls}",
						*GetNameSafe(Entity), NotNullGet(Entity), (ScopeNameString ? ScopeNameString : TEXT("<unnamed>")),
						LexToString(ContextReuseResult), PreviousActiveContext,
						*ResolvedContext.ToString());
				}

				ResolvedContext.ResolveAndCompareValues(Entity, World);
			}
		}

		if (Context.IsSet())
		{
			GActiveSceneGraphContext = &Context.GetValue();
		}
	}

	FSceneGraphScope::~FSceneGraphScope()
	{
		GActiveSceneGraphContext = PreviousActiveContext;
	}

	EContextReuseResult FSceneGraphScope::CanReusePreviousContext(TNotNull<const verse::entity*> Entity, const UWorld* World) const
	{
		if (!PreviousActiveContext)
		{
			return EContextReuseResult::NoPreviousContext;
		}

		if (World != PreviousActiveContext->CurrentWorld)
		{
			return EContextReuseResult::WorldChanged;
		}

		if (Entity != PreviousActiveContext->LastProcessedEntity)
		{
			return EContextReuseResult::EntityChanged;
		}

		return EContextReuseResult::CanReuse;
	}

	const FSceneGraphContext& FSceneGraphScope::GetContext() const
	{
		return Context.IsSet() ? Context.GetValue() : *PreviousActiveContext;
	}

	FSceneGraphContext& FSceneGraphScope::GetMutableContext()
	{
		return Context.IsSet() ? Context.GetValue() : *PreviousActiveContext;
	}
}
