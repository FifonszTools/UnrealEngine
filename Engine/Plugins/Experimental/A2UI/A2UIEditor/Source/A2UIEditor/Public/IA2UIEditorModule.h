// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "A2UICatalog.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

namespace UE::A2UI
{
class IA2UISurfaceProvider;
}

/** Registry of the surfaces the A2UI editor shows, and the change counter every surface's data carries. */
class IA2UIEditorModule : public IModuleInterface
{
public:
	static IA2UIEditorModule& Get()
	{
		return FModuleManager::LoadModuleChecked<IA2UIEditorModule>("A2UIEditor");
	}

	static bool IsAvailable()
	{
		return FModuleManager::Get().IsModuleLoaded("A2UIEditor");
	}

	/** Adds a surface: its window, menu entry, MCP resources and layout watcher appear at once, or at PostEngineInit if earlier. */
	virtual void RegisterSurfaceProvider(const TSharedRef<UE::A2UI::IA2UISurfaceProvider>& Provider) = 0;

	virtual void UnregisterSurfaceProvider(FName SurfaceId) = 0;

	virtual TSharedPtr<UE::A2UI::IA2UISurfaceProvider> FindSurfaceProvider(FName SurfaceId) const = 0;

	virtual TArray<TSharedRef<UE::A2UI::IA2UISurfaceProvider>> GetSurfaceProviders() const = 0;

	/** Tells every open surface that any data model may have changed; moves the revision. */
	virtual void NotifySurfaceDataChanged() = 0;

	/** Tells the open surfaces that the data models built for or depending on Keys may have changed: UE::A2UI::NotifyKeysChanged. */
	virtual void NotifyKeysChanged(const TArray<FString>& Keys) = 0;

	/** Opens a window of the surface on Key, as an asset editor opens an asset, or brings the window already showing it to the front; without a key, the last window, or a new one showing nothing. */
	virtual void OpenSurface(FName SurfaceId, const FString& Key) = 0;

	/** Opens a surface's editor on a key, or on nothing when the key is empty. */
	using FSurfaceEditorOpener = TFunction<void(const FString& /*Key*/)>;

	/**
	 * Hands a surface's windows to an editor of the surface's own: OpenSurface, open_surface and the surface's menu entry
	 * call Opener in place of opening the A2UI window. The menu entry still runs the provider's open script first when it
	 * has one, and that script's pick reaches Opener. An unset Opener gives the windows back to the A2UI editor.
	 */
	virtual void SetSurfaceEditorOpener(FName SurfaceId, FSurfaceEditorOpener Opener) = 0;

	/**
	 * Adds a component type to the catalog of every surface, from any editor module. The last registration of a type
	 * wins, and a surface's provider or its own components (SetSurfaceComponents) can still replace it. A catalog is
	 * filled when its panel is built: a panel already open keeps the types it had.
	 */
	virtual void RegisterComponent(FName ComponentType, UE::A2UI::FA2UIComponentBuilder Builder) = 0;

	virtual void UnregisterComponent(FName ComponentType) = 0;

	/** Adds a surface's own component types to a catalog being filled for one of its panels. */
	using FSurfaceComponentRegistrar = TFunction<void(UE::A2UI::FA2UICatalog& /*Catalog*/)>;

	/**
	 * Gives one surface component types of its own, for a surface whose provider is not the caller's to write, such as
	 * one made from a manifest: Registrar runs last on each catalog filled for the surface, so its types replace any
	 * other of the same name. An unset Registrar takes them away; panels already open keep them.
	 */
	virtual void SetSurfaceComponents(FName SurfaceId, FSurfaceComponentRegistrar Registrar) = 0;

	/**
	 * Fills Catalog as a panel of the provider's surface does, each step replacing a type of the ones before: the basic
	 * and editor components, the ones of RegisterComponent, the provider's, then the surface's own. Without a provider,
	 * only the first three.
	 */
	virtual void BuildSurfaceCatalog(UE::A2UI::FA2UICatalog& Catalog, const UE::A2UI::IA2UISurfaceProvider* Provider) const = 0;

	/** The change counter carried as /revision; it moves on every data change and layout publish. */
	virtual uint64 GetRevision() const = 0;

	virtual FSimpleMulticastDelegate& OnSurfaceLayoutChanged() = 0;

	virtual FSimpleMulticastDelegate& OnSurfaceDataChanged() = 0;
};
