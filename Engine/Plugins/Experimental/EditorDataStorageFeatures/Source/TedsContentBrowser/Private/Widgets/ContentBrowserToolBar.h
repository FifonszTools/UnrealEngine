// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Styling/AppStyle.h"
#include "ToolMenu.h"
#include "ToolMenus.h"

namespace TedsContentBrowser::Private
{
	/** The wrapping toolbar of SContentBrowser, with its style. Only UToolMenus makes this toolbar type */
	class FContentBrowserToolBarBuilder final : public FToolBarBuilder
	{
	public:
		FContentBrowserToolBarBuilder()
			: FToolBarBuilder(EMultiBoxType::SlimWrappingToolBar, nullptr, FMultiBoxCustomization::None)
		{
			const UToolMenu* ContentBrowserToolBar = UToolMenus::Get()->FindMenu(TEXT("ContentBrowser.ToolBar"));
			if (ContentBrowserToolBar && ContentBrowserToolBar->GetStyleSet())
			{
				SetStyle(ContentBrowserToolBar->GetStyleSet(), ContentBrowserToolBar->StyleName);
			}
			else
			{
				SetStyle(&FAppStyle::Get(), "SlimToolBar");
			}
		}

		/** The resize parameters of a section of the toolbar of SContentBrowser */
		static FMenuEntryResizeParams MakeSectionResizeParams(int32 Priority, bool bWrapsWithParent, bool bExpandsVertically = false)
		{
			FMenuEntryResizeParams ResizeParams;
			ResizeParams.Wrapping.Allow = true;
			ResizeParams.Wrapping.Priority = Priority;
			if (bWrapsWithParent)
			{
				ResizeParams.Wrapping.Mode = UE::Slate::PrioritizedWrapBox::EWrapMode::Parent;
			}
			if (bExpandsVertically)
			{
				ResizeParams.Wrapping.VerticalOverflowBehavior = UE::Slate::PrioritizedWrapBox::EVerticalOverflowBehavior::ExpandProportional;
			}
			return ResizeParams;
		}
	};
} // namespace TedsContentBrowser::Private
