// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UISurfaceWidget.h"

#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "SA2UISurfacePanel.h"

namespace UE::A2UI
{

TSharedPtr<IA2UISurfaceWidget> MakeSurfaceWidget(const FA2UISurfaceWidgetArgs& Args)
{
	const TSharedPtr<IA2UISurfaceProvider> Provider = FindSurfaceProvider(Args.SurfaceId);
	if (!Provider.IsValid())
	{
		return nullptr;
	}

	const TSharedRef<SA2UISurfacePanel> Panel = SNew(SA2UISurfacePanel)
		.Provider(Provider)
		.Key(Args.Key)
		.RootComponentId(Args.RootComponentId)
		.bShowWithoutKey(true)
		.bShowActionHandledByHost(Args.OnKeyPicked.IsBound())
		.OnKeyPicked(Args.OnKeyPicked)
		.OnCloseRequested(Args.OnCloseRequested);
	return Panel;
}

} // namespace UE::A2UI
