// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FExtender;
class FUICommandList;
struct FInsightsMajorTabConfig;

namespace UE::Insights::FrameInsights
{

////////////////////////////////////////////////////////////////////////////////////////////////////

/** The toolbar of a Frame Insights window. Built like the Timing Insights toolbar, with the command list of its own window. */
class SFrameInsightsToolbar : public SCompoundWidget
{
public:
	/** Default constructor. */
	SFrameInsightsToolbar();

	/** Virtual destructor. */
	virtual ~SFrameInsightsToolbar();

	SLATE_BEGIN_ARGS(SFrameInsightsToolbar) {}
	SLATE_ARGUMENT(TSharedPtr<FExtender>, ToolbarExtender);
	SLATE_END_ARGS()

	/**
	 * Construct this widget
	 *
	 * @param InArgs The declaration data for this widget
	 * @param InCommandList The command list of the window that owns the toolbar
	 * @param Config The config of the Frame Insights major tab
	 */
	void Construct(const FArguments& InArgs, TSharedPtr<FUICommandList> InCommandList, const FInsightsMajorTabConfig& Config);
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights
