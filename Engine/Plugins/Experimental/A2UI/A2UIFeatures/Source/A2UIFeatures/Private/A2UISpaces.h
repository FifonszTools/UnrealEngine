// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Handles.h"
#include "Delegates/IDelegateInstance.h"
#include "Framework/Docking/TabManager.h"
#include "Misc/Optional.h"
#include "TedsFeatureOrchestrator.h"
#include "Templates/SharedPointer.h"

class FJsonObject;

namespace UE::A2UIFeatures
{

/** A space's layout and the tabs it doesn't require, as a space file holds them. */
struct FSpaceLayout
{
	TSharedRef<FTabManager::FLayout> Layout;
	TSet<FName> OptionalTabs;
	TSet<FName> ContextualTabs;
};

/** One space as a file holds it, with where it came from. */
struct FSpaceEntry
{
	UE::Editor::DataStorage::FeatureOrchestrator::FFeatureSpaceDefinition Definition;
	/** The file it was read from. */
	FString Source;
};

/** The layout a space object holds: its "layout", the tab manager's JSON or the shorthand, and its optional and contextual tabs. */
TOptional<FSpaceLayout> ReadSpaceLayout(const FJsonObject& Space);

/** The space a space file holds, as a built-in; nothing when it has no id or layout. */
TOptional<UE::Editor::DataStorage::FeatureOrchestrator::FFeatureSpaceDefinition> ReadSpaceFile(const FJsonObject& Space);

/** A space as a space file holds it, with the layout in the tab manager's own form. */
TSharedRef<FJsonObject> WriteSpace(const UE::Editor::DataStorage::FeatureOrchestrator::FFeatureSpaceDefinition& Space);

/** The surface's built-in spaces, read from its space files. */
TArray<FSpaceEntry> GetBuiltInSpaces(FName SurfaceId);

/** The surface's built-in spaces, then its user-saved spaces. Read from disk. */
TArray<FSpaceEntry> GetSpaces(FName SurfaceId);

/** "builtIn", "user", "projectLocal" or "projectShared". */
FString LocationToString(UE::Editor::DataStorage::FeatureOrchestrator::EFeatureSpaceLocation Location);
TOptional<UE::Editor::DataStorage::FeatureOrchestrator::EFeatureSpaceLocation> LocationFromString(const FString& Location);

/** Saves a user space of the surface. Fails for BuiltIn. @returns the problems, empty on success. */
FString SaveSpace(FName SurfaceId, const UE::Editor::DataStorage::FeatureOrchestrator::FFeatureSpaceDefinition& Space);

/** Removes a user space of the surface. @returns the problems, empty on success or when there was none. */
FString RemoveSpace(FName SurfaceId, FName SpaceId, UE::Editor::DataStorage::FeatureOrchestrator::EFeatureSpaceLocation Location);

/** Offers a surface's built-in spaces to panes under an FA2UIFeatureHostScope for it, and refreshes them when its space files change. */
class FA2UISpacesFeature final : public UE::Editor::DataStorage::FeatureOrchestrator::IFeatureFactory
{
public:
	virtual ~FA2UISpacesFeature() override;

	// IFeatureFactory Interface
	virtual FText GetDisplayName() const override;
	virtual bool IsAvailable(const UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context) const override;
	virtual void MakeAvailable(UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context) const override;
	virtual void RemoveAvailability(UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext& Context) const override;
	// ~IFeatureFactory Interface

private:
	struct FInstance
	{
		UE::Editor::DataStorage::FeatureOrchestrator::IFeatureContext* Context = nullptr;
		FName SurfaceId;
		TArray<UE::Editor::DataStorage::FeatureOrchestrator::FFeatureSpaceRef> Registered;
	};

	void Refresh(FInstance& Instance) const;
	void RefreshAll() const;
	void Subscribe() const;
	void Unsubscribe() const;

	mutable TMap<UE::Editor::DataStorage::RowHandle, FInstance> Instances;
	mutable FDelegateHandle SpacesChangedHandle;
};

}
