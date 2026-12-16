// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityContentScopeGuard.h"
#include "Engine/World.h"
#include "EntityWorldHelpers.h"
#include "SceneGraphContext.h"
#include "SceneGraphScope.h"
#include "TransformEntityComponent.h"
#include "SimulationEntity.h"

const verse::entity* FEntityContentScopeUtils::FindSafeContentScopeOwner(UContentScopeRepository* InRepository, const verse::entity* Entity)
{
	if (!InRepository)
	{
		return nullptr;
	}

	const verse::entity* ScopeOwner = Entity;

	// Walk the ancestry to find an entity that can serve as the basis for the content scope
	while(ScopeOwner)
	{
		// If the entity has an active content scope, then they're a safe choice
		TSharedRef<verse::FContentScope>* FoundContentScope = InRepository->Repository.Find(ScopeOwner);
		if (FoundContentScope && FoundContentScope->Get().ShouldExecuteCodeWithThisScope())
		{
			return ScopeOwner;
		}

		// No content scope is active, so next see if they have a content scope component
		if (const verse::content_scope_component* ContentScopeComponent = ScopeOwner->GetComponentByType<verse::content_scope_component>())
		{
			// The component was found, so this entity would serve as a safe scope owner
			return ScopeOwner;
		}

		ScopeOwner = ScopeOwner->GetParentNative();
	}

	// No entity in the ancestor chain is registered as a content scope owner. The entity likely isn't part of the Scene Graph yet
	// Try to find a likely simulation entity
	if (UWorld* World = UE::EntityWorldHelpers::GetWorldFromEntity(Entity))
	{
		// If the Entity hasn't been added to the Simulation Entity yet, try resolving it from the World itself.
		if (Entity && World->IsGameWorld())
		{
			FVector Location = FVector::ZeroVector;
			if (const verse::transform_component* EntityTransformComponent = Entity->GetComponentByType<verse::transform_component>())
			{
				Location = EntityTransformComponent->GetGlobalFTransform().GetLocation();
			}

			if (verse::simulation_entity* SimulationEntityForLocation = ASimulationEntity::GetSimulationEntity(World, Location))
			{
				return SimulationEntityForLocation;
			}
		}
	}

	UE_LOGF(LogEntity, Warning, "Found no content scope owner in %ls's ancestry, and no logical simulation owner.", Entity ? *(Entity->GetName()) : TEXT("Unknown Entity"));
	return Entity;
}

verse::content_scope_component* FEntityContentScopeUtils::FindContentScopeComponent(const verse::entity* Entity)
{
	if (!GIsReinstancing)
	{
		return Entity->GetComponentByType<verse::content_scope_component>();
	}
	else
	{
		// When recompiling/reinstancing if the content_scope_component class itself is being replaced casts on the dead components will fail
		// If this is a dead component check to see if it's new class is a content_scope_component, then static_cast
		TArray<TNonNullPtr<verse::component>> EntityComponents;
		Entity->GetComponents(EntityComponents, EEntityIterationFlags::SkipValidCheck);
		for (TNonNullPtr<verse::component>& Component : EntityComponents)
		{
#if WITH_EDITOR
			if (Component->GetClass()->HasAnyClassFlags(CLASS_NewerVersionExists))
			{
				FTopLevelAssetPath NewPath = Component->GetClass()->GetReinstancedClassPathName();
				UClass* NewClass = !NewPath.IsNull() ? FindObject<UClass>(NewPath) : nullptr;
				if (NewClass == verse::content_scope_component::StaticClass())
				{
					return static_cast<verse::content_scope_component*>(Component.Get());
				}
			}
			else
#endif
			if (verse::content_scope_component* ContentScopeComponent = Cast<verse::content_scope_component>(Component.Get()))
			{
				return ContentScopeComponent;
			}
		}
		return nullptr;
	}
}

TContentScopeGuard<verse::entity>::TContentScopeGuard(UE::SceneGraphAPI::FSceneGraphContext& Context)
{
	TSharedPtr<verse::FContentScope> ContentScope = Context.GetContentScope();
	const verse::entity* ContentScopeOwner = Context.GetContentScopeOwner();
	bool bWasResolved = false;

	if (!ContentScope.IsValid() || !ContentScope->ShouldExecuteCodeWithThisScope())
	{
		TPair<const verse::entity*, TSharedPtr<verse::FContentScope>> ScopeOwnerAndContentScope = ResolveScopeOwnerAndContentScope(Context.GetContentScopeRepository(), Context.GetLastProcessedEntity());

		ContentScopeOwner = ScopeOwnerAndContentScope.Key;
		ContentScope = ScopeOwnerAndContentScope.Value;
		bWasResolved = true;
	}

	if (bWasResolved)
	{
		Context.SetScopeOwnerAndContentScope(ContentScopeOwner, ContentScope.ToWeakPtr());
	}

	if (ContentScope.IsValid())
	{
		OwnerRef = ContentScopeOwner;
		Repository = Context.GetContentScopeRepository();
		Push(ContentScope.ToSharedRef());
	}

	if (UE::SceneGraphAPI::FSceneGraphScope::IsVerifyingCachedValues())
	{
		UContentScopeRepository* ResolvedContentScopeRepository = UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository();
		const verse::entity* ResolvedContentScopeOwner = FEntityContentScopeUtils::FindSafeContentScopeOwner(ResolvedContentScopeRepository, Context.GetLastProcessedEntity());
		Context.CompareContentScopeOwnerValues(ResolvedContentScopeOwner);
	}
}

TPair<const verse::entity*, TSharedPtr<verse::FContentScope>> TContentScopeGuard<verse::entity>::ResolveScopeOwnerAndContentScope(UContentScopeRepository* InRepository, const verse::entity* Owner)
{
	if (InRepository != nullptr && ensureAlwaysMsgf(Owner != nullptr, TEXT("Content Scope must have a valid Owner.")))
	{
		TSharedPtr<verse::FContentScope> ContentScope = nullptr;

		const verse::entity* ScopeOwner = Owner;
		// Walk the entity's ancestry to find the first entity eligible to serve as the owner of a content scope
		while (ScopeOwner)
		{
			// First check to see if there's an active content scope for the entity
			TSharedRef<verse::FContentScope>* FoundContentScope = InRepository->Repository.Find(ScopeOwner);
			if (FoundContentScope && FoundContentScope->Get().ShouldExecuteCodeWithThisScope())
			{
				ContentScope = FoundContentScope->ToSharedPtr();
				break;
			}

			// No content scope is active, so next see if they have a content scope component
			if (verse::content_scope_component* ContentScopeComponent = FEntityContentScopeUtils::FindContentScopeComponent(ScopeOwner))
			{
				// The component was found, so request a new content scope
				ContentScope = ContentScopeComponent->StartContentScope();
				check(ContentScope && ContentScope->ShouldExecuteCodeWithThisScope());
				break;
			}

			ScopeOwner = ScopeOwner->GetParentNative();
		}

		if (!ContentScope.IsValid())
		{
			// No valid content scope in the entity's ancestry. To avoid an unrecoverable error, create a temporary scope and report this as an error
			UE_LOGF(LogEntity, Error, "Found no content scope in %ls's ancestry. Creating a content scope for the entity as a last resort.", *(Owner->GetName()));

			ScopeOwner = Owner;
			ContentScope = verse::MakeContentScope(ScopeOwner);

			// We regrettably have to set the owner here so that creative devices are able to find an appropriate playspace. We don't want to do this going forward however. See e.g. https://jira.it.epicgames.com/browse/FORT-710083
			// Fortunately this should resolve itself once we subtype creative devices to entity/prefab and integrate them more tightly with SceneGraph.
			ContentScope->SetOwner(ScopeOwner);

			InRepository->Repository.Add(ScopeOwner, ContentScope.ToSharedRef());
		}

		return {ScopeOwner, ContentScope};
	}

	return { nullptr, nullptr };
}

TSharedPtr<verse::FContentScope> TContentScopeGuard<verse::entity>::GetCallerScope()
{
	if (!verse::FContentScopeGuard::IsActive())
	{
		return nullptr;
	}

	const TSharedRef<verse::FContentScope>& ActiveScope = verse::FContentScopeGuard::GetActiveScope();
	const TContentScopeGuard* Innermost = GetInnermostPushedGuard();
	if (Innermost && Innermost->PushedScope == &ActiveScope.Get())
	{
		return Innermost->CallerScope.Pin();
	}

	return ActiveScope;
}

void TContentScopeGuard<verse::entity>::Push(const TSharedRef<verse::FContentScope>& ContentScope)
{
	if (verse::FContentScopeGuard::IsActive())
	{
		CallerScope = verse::FContentScopeGuard::GetActiveScope();
	}
	PushedScope = &ContentScope.Get();
	ScopeGuard = MakeUnique<verse::FContentScopeGuard>(ContentScope);

	TContentScopeGuard*& Innermost = GetInnermostPushedGuard();
	Parent = Innermost;
	Innermost = this;
	IsPushed = true;
}

void TContentScopeGuard<verse::entity>::Pop()
{
	TContentScopeGuard*& Innermost = GetInnermostPushedGuard();
	if (ensure(Innermost == this))
	{
		Innermost = Parent;
	}

	ScopeGuard.Reset();
}

TContentScopeGuard<verse::entity>*& TContentScopeGuard<verse::entity>::GetInnermostPushedGuard()
{
	thread_local TContentScopeGuard* InnermostPushedGuard = nullptr;
	return InnermostPushedGuard;
}

template<>
TContentScopeGuard<verse::entity> MakeContentScopeGuard<verse::entity>(UContentScopeRepository* InRepository, const verse::entity* Owner)
{
	return TContentScopeGuard<verse::entity>(InRepository, Owner);
}
