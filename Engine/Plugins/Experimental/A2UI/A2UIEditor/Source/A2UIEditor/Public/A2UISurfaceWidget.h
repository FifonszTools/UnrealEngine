// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FJsonValue;
class SWidget;

namespace UE::A2UI
{

DECLARE_DELEGATE_OneParam(FOnA2UIKeyPicked, const FString& /*Key*/);

/** What a host other than the A2UI editor's own window draws a registered surface with. */
struct FA2UISurfaceWidgetArgs
{
	/** The surface, as its provider names it: IA2UISurfaceProvider::GetSurfaceId. */
	FName SurfaceId;

	/** The subject shown first; empty draws the layout over no data, as a window opened without a key does. */
	FString Key;

	/** The component of the layout drawn. Empty, or an id the layout lacks, draws `root`. */
	FString RootComponentId;

	/**
	 * Called by a show action with the key it picks. A host that binds it takes the action over: the widget stays on its
	 * key and the host shows the picked key its own way, or not at all. Unbound, the widget moves to the picked key itself.
	 */
	FOnA2UIKeyPicked OnKeyPicked;

	/** Called by the close action. Unbound means the action does nothing: the widget has no window of its own to close. */
	FSimpleDelegate OnCloseRequested;
};

/** A surface drawn for a host, and what the host can ask of it once it is made. */
class IA2UISurfaceWidget
{
public:
	virtual ~IA2UISurfaceWidget() = default;

	/** The widget to lay out; it keeps this object alive. */
	virtual TSharedRef<SWidget> AsWidget() = 0;

	/** The key drawn now: the one the widget was made with, until a show action the host did not take over picks another. */
	virtual const FString& GetShownKey() const = 0;

	/** The value at an absolute path of the data model drawn, such as /states or /ui/filter; null when a segment is missing. */
	virtual TSharedPtr<const FJsonValue> FindModelValue(const FString& AbsolutePath) const = 0;

	/**
	 * Writes a value of the widget's own state, a selection or a filter: an absolute path under /ui of the data model
	 * drawn. It is kept across data refreshes, until the widget moves to another key. The rest of the model is the
	 * provider's and is not written.
	 *
	 * @return False when nothing was written: a path outside /ui, or one the model cannot hold, because it indexes
	 *         an array item the model lacks or passes through a value that is neither an object nor an array.
	 */
	virtual bool SetModelValue(const FString& AbsolutePath, const TSharedPtr<FJsonValue>& Value) = 0;
};

/**
 * Makes the widget drawing a registered surface for a key. It refreshes itself and runs the layout's actions as a
 * panel of the surface's window does.
 *
 * @return Null when no provider is registered for Args.SurfaceId. A key the provider cannot show still gives a widget:
 *         its data model is the key and the provider's error as /message, which a layout's message line draws.
 */
[[nodiscard]] A2UIEDITOR_API TSharedPtr<IA2UISurfaceWidget> MakeSurfaceWidget(const FA2UISurfaceWidgetArgs& Args);

} // namespace UE::A2UI
