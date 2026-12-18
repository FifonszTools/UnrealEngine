// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mesh/MassRenderStateHelper.h"

#include "Decal/MassEngineDecalFragments.h"
#include "Engine/World.h"
#include "Light/MassEngineLightFragments.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityManager.h"
#include "MassEngineRenderPoseUtils.h"
#include "MassEngineTypes.h"
#include "MassRenderStateCreatedTagCommands.h"
#include "Mesh/MassEngineMeshFragments.h"

// ----------------------------------------------------------------------//
// FMassRenderStateFragmentBase
//----------------------------------------------------------------------//
TSharedPtr<FMassRenderStateHelper> FMassRenderStateFragmentBase::ReleaseRenderStateHelper()
{
	if (RenderStateHelper)
	{
		RenderStateHelper->OnReleased();
	}
	return MoveTemp(RenderStateHelper);
}

// ----------------------------------------------------------------------//
// FMassRenderStateHelper
//----------------------------------------------------------------------//
FMassRenderStateHelper::FMassRenderStateHelper(const FMassEntityHandle InEntityHandle, const TNotNull<FMassEntityManager*> InEntityManager)
	: EntityHandle(InEntityHandle)
	, EntityManager(InEntityManager->AsShared())
{
}

EMassRenderStateCreateResult FMassRenderStateHelper::TryCreateRenderState(FMassCreateRenderStateContext& Context)
{
	switch (PreCreateRenderState())
	{
	case EMassRenderStatePreCreateResult::Pending:
		return EMassRenderStateCreateResult::Pending;
	case EMassRenderStatePreCreateResult::NothingToPresent:
		return EMassRenderStateCreateResult::DestroyEntity;
	case EMassRenderStatePreCreateResult::Ready:
		break;
	}

	if (IsRenderStateCreated())
	{
		return EMassRenderStateCreateResult::Done;
	}
	if (!ShouldCreateRenderState())
	{
		// Done, so the entity is tagged and leaves the create query: only an invalidation or a rebuild runs the gate again.
		OnCreateGatedOut();
		return EMassRenderStateCreateResult::Done;
	}
	return CreateRenderStateAfterGate(Context);
}

EMassRenderStateApplyResult FMassRenderStateHelper::ApplyChanges(const EMassRenderStateChange Changes, FMassUpdateRenderStateContext& Context)
{
	const EMassRenderStateApplyResult Result = ApplyChangesInPlace(Changes, Context);
	// The gate is read after the kind took the change, which may have moved it.
	if (Result == EMassRenderStateApplyResult::RebuildProxy && !IsRenderStateCreated() && !ShouldCreateRenderState())
	{
		return EMassRenderStateApplyResult::Applied;
	}
	return Result;
}

void FMassRenderStateHelper::DestroyRenderState(FMassDestroyRenderStateContext* Context)
{
	ReleaseRenderState(Context);
}

void FMassRenderStateHelper::InvalidateRenderState(FMassDestroyRenderStateContext* Context)
{
	if (ReleaseRenderStateForRecreate(Context))
	{
		PostInvalidateRenderState();
	}
}

bool FMassRenderStateHelper::ReleaseRenderStateForRecreate(FMassDestroyRenderStateContext* Context)
{
	if (!PreInvalidateRenderState())
	{
		return false;
	}

	ReleaseRenderState(Context);
	RemoveSceneProxyCreatedTag();
	return true;
}

EMassRenderStatePreCreateResult FMassRenderStateHelper::PreCreateRenderState()
{
	return EMassRenderStatePreCreateResult::Ready;
}

void FMassRenderStateHelper::OnCreateGatedOut()
{
}

bool FMassRenderStateHelper::PreInvalidateRenderState()
{
	return true;
}

void FMassRenderStateHelper::PostInvalidateRenderState()
{
}

UWorld* FMassRenderStateHelper::GetWorld() const
{
	return GetEntityManager().GetWorld();
}

void FMassRenderStateHelper::OnReleased()
{
}

#if WITH_EDITOR
void FMassRenderStateHelper::OnRenderingAvailable()
{
	if (!IsRenderStateCreated())
	{
		RemoveSceneProxyCreatedTag();
	}
}
#endif // WITH_EDITOR

FSceneInterface* FMassRenderStateHelper::GetScene() const
{
	if (const UWorld* World = GetWorld())
	{
		return World->Scene;
	}
	return nullptr;
}

FMassEntityManager& FMassRenderStateHelper::GetEntityManager() const
{
	return EntityManager.Get();
}

void FMassRenderStateHelper::RemoveSceneProxyCreatedTag()
{
	const TNotNull<const UScriptStruct*> TagType = GetSceneProxyCreatedTagType();
	FMassEntityManager& Manager = GetEntityManager();
	if (Manager.IsProcessing())
	{
		Manager.Defer().PushCommand<UE::MassEngine::RenderState::Private::FMassCommandRemoveCreatedTags>(EntityHandle, TagType);
	}
	else
	{
		Manager.RemoveTagFromEntity(EntityHandle, TagType);
	}
}

// ----------------------------------------------------------------------//
// UE::MassEngine::RenderState
//----------------------------------------------------------------------//
namespace UE::MassEngine::RenderState
{
	namespace Private
	{
		struct FSignalChange
		{
			FName Signal;
			EMassRenderStateChange Change;
		};

		// One entry per subscribed signal.
		// GetSubscribedSignals and GetChangeForSignal are two views of this one table.
		static TConstArrayView<FSignalChange> GetSignalChanges()
		{
			static const TArray<FSignalChange> Table = []()
			{
				TArray<FSignalChange> Result;
				// Every render pose signal moves the render state.
				for (const FName RenderPoseSignal : UE::MassEngine::RenderPose::GetSignals())
				{
					Result.Add({ RenderPoseSignal, EMassRenderStateChange::Transform });
				}
				Result.Append({
					{ UE::Mass::Signals::MeshChanged, EMassRenderStateChange::Mesh },
					{ UE::Mass::Signals::MeshVisualPropertyChanged, EMassRenderStateChange::MeshVisualProperty },
#if WITH_EDITOR
					{ UE::Mass::Signals::SelectionChanged, EMassRenderStateChange::Selection },
					{ UE::Mass::Signals::LevelEditingStateChanged, EMassRenderStateChange::LevelEditingState },
#endif // WITH_EDITOR
					{ UE::Mass::Signals::RenderStateDirty, EMassRenderStateChange::RenderStateDirty },
					{ UE::Mass::Signals::LightDynamicPropertyChanged, EMassRenderStateChange::LightDynamicProperty },
					{ UE::Mass::Signals::LightRenderStateInvalidated, EMassRenderStateChange::LightRenderStateInvalidated },
					{ UE::Mass::Signals::DecalVisualPropertyChanged, EMassRenderStateChange::DecalVisualProperty },
					{ UE::Mass::Signals::DecalRenderStateInvalidated, EMassRenderStateChange::DecalRenderStateInvalidated },
				});
				return Result;
			}();
			return Table;
		}
	}

	TConstArrayView<FName> GetSubscribedSignals()
	{
		static const TArray<FName> Signals = []()
			{
				TArray<FName> Result;
				for (const Private::FSignalChange& Entry : Private::GetSignalChanges())
				{
					Result.Add(Entry.Signal);
				}
				return Result;
			}();
		return Signals;
	}

	EMassRenderStateChange GetChangeForSignal(const FName SignalName)
	{
		for (const Private::FSignalChange& Entry : Private::GetSignalChanges())
		{
			if (Entry.Signal == SignalName)
			{
				return Entry.Change;
			}
		}
		return EMassRenderStateChange::None;
	}
}
