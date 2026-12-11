// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Toolkit/GaussianSplatEditorModeUILayer.h"

#include "Framework/Docking/WorkspaceItem.h"
#include "Toolkits/IToolkit.h"
#include "Toolkits/IToolkitHost.h"

FGaussianSplatEditorModeUILayer::FGaussianSplatEditorModeUILayer(const IToolkitHost* InToolkitHost, const TSharedRef<FWorkspaceItem>& InMenuCategory)
	: FAssetEditorModeUILayer(InToolkitHost)
	, MenuCategory(InMenuCategory)
{
}

void FGaussianSplatEditorModeUILayer::OnToolkitHostingStarted(const TSharedRef<IToolkit>& Toolkit)
{
	if (Toolkit->IsAssetEditor())
	{
		return;
	}

	FAssetEditorModeUILayer::OnToolkitHostingStarted(Toolkit);
	HostedToolkit = Toolkit;
	Toolkit->SetModeUILayer(SharedThis(this));

	// The host registered the toolkit's tab spawners before the layer was set; registering again now requests the mode tabs
	Toolkit->RegisterTabSpawners(ToolkitHost->GetTabManager().ToSharedRef());
	RegisterModeTabSpawners();
	OnToolkitHostReadyForUI.ExecuteIfBound();
}

void FGaussianSplatEditorModeUILayer::OnToolkitHostingFinished(const TSharedRef<IToolkit>& Toolkit)
{
	if (HostedToolkit.IsValid() && HostedToolkit.Pin() == Toolkit)
	{
		FAssetEditorModeUILayer::OnToolkitHostingFinished(Toolkit);
	}
}

TSharedPtr<FWorkspaceItem> FGaussianSplatEditorModeUILayer::GetModeMenuCategory() const
{
	return MenuCategory;
}
