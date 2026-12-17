// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityDetailsFilter.h"

#include "ClassViewerFilter.h"
#include "ClassViewerModule.h"
#include "DataStorage/Features.h"
#include "DataStorage/MapKey.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "EntityProxyActor.h"
#include "AccessSpecifier/VerseAccessPreview.h"
#include "AccessSpecifier/VerseAccessUtil.h"
#include "SceneGraphEditorUtil.h"
#include "IVerseAccessSpecifierProvider.h"
#include "UObject/Class.h"

FEntityDetailsViewObjectFilter::FEntityDetailsViewObjectFilter(EComponentRedirection InComponentRedirection)
: ComponentRedirection(InComponentRedirection)
{
	EntityDisplayManager = MakeShared<FEntityDetailsDisplayManager>();
	DisplayManager = EntityDisplayManager;
}

TArray<FDetailsViewObjectRoot> FEntityDetailsViewObjectFilter::FilterObjects(const TArray<UObject*>& SourceObjects)
{
	// this should always be valid while running, ensuring no crash during shutdown
	if (!EntityDisplayManager.IsValid())
	{
		return {};
	}
	FMemMark MemMark(FMemStack::Get());

	// Helper that gets the entity even if the EntityProxyActor is passed in
	auto ResolveEntity = [](UObject* Object) -> verse::entity*
	{
		verse::entity* Entity = Cast<verse::entity>(Object);
		if (Entity)
		{
			return Entity;
		}

		if (const AEntityProxyActor* Proxy = Cast<AEntityProxyActor>(Object))
		{
			return Proxy->GetEntity();
		}

		// Not an entity
		return nullptr;
	};
	
	TArray<FDetailsViewObjectRoot> Roots;
	if (SourceObjects.IsEmpty())
	{
		return Roots;
	}

	// Check if all objects are entities or not entities.  Heterogenous types not allowed
	TArray<verse::entity*> Entities;
	Entities.Reserve(SourceObjects.Num());
	for (UObject* SourceObject : SourceObjects)
	{
		verse::entity* Entity = ResolveEntity(SourceObject);
		if (Entity)
		{
			Entities.Add(Entity);
		}
	}
	
	if (Entities.IsEmpty() || /*None Are Entities*/
		Entities.Num() == SourceObjects.Num() /* All are entities */ )
	{
		FDetailsViewObjectRoot& Root = Roots.Emplace_GetRef();
		Root.Objects.SetNumUninitialized(SourceObjects.Num());
		for (int32 Index = 0, End = Root.Objects.Num(); Index < End; ++Index)
		{
			Root.Objects[Index] = SourceObjects[Index];
		}

		using namespace UE::Editor::DataStorage;
		using namespace UE::EntityEditor::AccessSpecifier;
		ICoreProvider* CoreProvider = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		const RowHandle EditingScopeRow = Scope::GetCurrentScope();
		const FVerseAccessPreviewColumn AccessPreview = CoreProvider
			? GetAccessPreview(*CoreProvider, EditingScopeRow).GetValueOr(FVerseAccessPreviewColumn())
			: FVerseAccessPreviewColumn();

		// Show entities and components as the nearest class that can be read, so only that class's fields are listed.
		if (CoreProvider && AreAccessSpecifiersEnforced(*CoreProvider, EditingScopeRow))
		{
			TArray<FTedsRowHandle, TInlineAllocator<8>> EntityOrComponentRows;
			EntityOrComponentRows.Reserve(Root.Objects.Num());
			UClass* CommonOwnClass = nullptr;
			bool bAllEntitiesOrComponents = true;
			for (UObject* Object : Root.Objects)
			{
				UObject* EntityOrComponent = ResolveEntity(Object);
				if (EntityOrComponent == nullptr)
				{
					EntityOrComponent = Cast<verse::component>(Object);
				}
				if (EntityOrComponent == nullptr)
				{
					bAllEntitiesOrComponents = false;
					break;
				}
				EntityOrComponentRows.Add(CoreProvider->LookupMappedRow(ICompatibilityProvider::ObjectMappingDomain, FMapKey(EntityOrComponent)));
				CommonOwnClass = CommonOwnClass ? UClass::FindCommonBase(CommonOwnClass, EntityOrComponent->GetClass()) : EntityOrComponent->GetClass();
			}

			const UClass* CommonReadableClass = bAllEntitiesOrComponents
				? FindCommonReadableClass(*CoreProvider, EditingScopeRow, EntityOrComponentRows, AccessPreview)
				: nullptr;
			if (CommonReadableClass != nullptr && CommonReadableClass != CommonOwnClass)
			{
				Root.DisplayClassOverride = CommonReadableClass;
			}
		}

		if (SourceObjects.Num() == 1)
		{
			if (verse::entity* const Entity = ResolveEntity(SourceObjects[0]))
			{
				FClassViewerModule& ClassViewerModule = FModuleManager::LoadModuleChecked<FClassViewerModule>("ClassViewer");
				const TSharedPtr<IClassViewerFilter>& GlobalClassFilter = ClassViewerModule.GetGlobalClassViewerFilter();
				TSharedRef<FClassViewerFilterFuncs> ClassFilterFuncs = ClassViewerModule.CreateFilterFuncs();

				EntityDisplayManager->ClearDisplayedComponents();

				FForEachEntityComponentHelper::ForEachComponent(Entity,
					[EntityDisplayManager = EntityDisplayManager, &GlobalClassFilter, &ClassFilterFuncs, CoreProvider, EditingScopeRow, &AccessPreview](TNotNull<verse::component*> Component)
					{
						const UClass* ComponentClass = Component->GetClass();
						const bool bIsHidden = ComponentClass->HasAnyClassFlags(CLASS_Hidden);

						FClassViewerInitializationOptions ClassViewerOptions = {};
						const bool bPassesClassViewerFilter = !GlobalClassFilter.IsValid() || GlobalClassFilter->IsClassAllowed(ClassViewerOptions, ComponentClass, ClassFilterFuncs);

						bool bIsVerseAccessible = true;
						if (CoreProvider != nullptr)
						{
							const UE::Editor::DataStorage::RowHandle ComponentRow = CoreProvider->LookupMappedRow(
								ICompatibilityProvider::ObjectMappingDomain,
								UE::Editor::DataStorage::FMapKey(static_cast<verse::component*>(Component)));
							const UE::Editor::DataStorage::RowHandle ScopeVerseRow = UE::SceneGraphEditorUtil::ResolveEditingScopeVerseRow(*CoreProvider, EditingScopeRow, ComponentRow);
							bIsVerseAccessible = UE::EntityEditor::AccessSpecifier::CanReadValueFieldFromScope(
								*CoreProvider, ScopeVerseRow, ComponentRow, UE::EntityEditor::AccessSpecifier::EVisibleAs::Supertype).bAllowed;

							// A labeling preview keeps the component, and its customization labels the properties.
							if (bIsVerseAccessible && AccessPreview.HidesInaccessibleContent())
							{
								bIsVerseAccessible = UE::EntityEditor::AccessSpecifier::GetAccessPreviewDecision(
									*CoreProvider, EditingScopeRow, ComponentRow, AccessPreview).bAllowed;
							}
						}

						if (!bIsHidden && bPassesClassViewerFilter && bIsVerseAccessible)
						{
							EntityDisplayManager->AddComponentToDisplay(Component);
						}

						return true;
					});
			}
		}

	}

	return Roots;
}



