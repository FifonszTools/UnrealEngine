// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "SA2UISurfacePanel.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "WritableSignal.h"

class FJsonObject;
class FJsonValue;

namespace UE::A2UIFeatures
{

/**
 * One feature, as its file was last read. Its factory and every tab it draws share it, and it is updated in place when the
 * file changes, so what is open follows. As a component source, it is what the feature's panels draw from.
 */
class FFeatureDocument final : public UE::A2UI::IA2UIComponentSource
{
public:
	FFeatureDocument(FName InSurfaceId, FName InFeatureId);

	FName GetSurfaceId() const { return SurfaceId; }
	FName GetFeatureId() const { return FeatureId; }

	/** The whole definition, as its file holds it. */
	const TSharedRef<FJsonObject>& GetDefinition() const { return Definition; }

	/** The file it was read from: a published one under Saved, or the shipped one. */
	const FString& GetFilename() const { return Filename; }
	bool IsPublished() const { return bPublished; }

	/** Whether its file is gone. Its factory is then never available. */
	bool IsRemoved() const { return bRemoved; }

	/** Takes up a new definition, telling everything drawn from it. @returns whether it changed. */
	bool Update(const TSharedRef<FJsonObject>& InDefinition, const FString& InText, const FString& InFilename, bool bInPublished);

	void MarkRemoved();

	// IA2UIComponentSource Interface
	virtual FString GetVersion() const override;
	virtual void GetComponents(TArray<TSharedPtr<FJsonValue>>& OutComponents) const override;
	virtual FSimpleMulticastDelegate& OnChanged() override { return Changed; }
	// ~IA2UIComponentSource Interface

private:
	FName SurfaceId;
	FName FeatureId;
	TSharedRef<FJsonObject> Definition;
	FString Text;
	FString Filename;
	bool bPublished = false;
	bool bRemoved = false;
	int32 Serial = 0;
	FSimpleMulticastDelegate Changed;
};

/** The surfaces registered, by id. */
TArray<FName> GetSurfaceIds();

bool IsSurfaceRegistered(FName SurfaceId);

/** The surface's features, in id order. */
TArray<TSharedRef<FFeatureDocument>> GetFeatures(FName SurfaceId);

TSharedPtr<FFeatureDocument> FindFeature(FName SurfaceId, FName FeatureId);

/** The folder of the surface's space files; empty when it isn't registered. */
FString GetSpacesDirectory(FName SurfaceId);

/** Where features published for the surface are kept: under the project's Saved directory. */
FString GetPublishedFeaturesDirectory(FName SurfaceId);

/**
 * Keeps a definition as the surface's published feature with its id, which replaces the shipped one, or, given none,
 * deletes the published one so the shipped one is back. Reloads the surface's features. @returns the problems, empty when done.
 */
FString PublishFeature(FName SurfaceId, FName FeatureId, const TSharedPtr<FJsonObject>& Definition);

/** Moves whenever any surface's data or features change: availability reads it, so the orchestrator evaluates it again. */
UE::Signals::TWritableSignal<uint64>::FPtr GetRevision();

/** Broadcast when a surface's space files change. */
FSimpleMulticastDelegate& OnSpacesChanged();

/** Takes every surface down: unregisters the factories and stops following the files. */
void ShutdownRegistry();

}
