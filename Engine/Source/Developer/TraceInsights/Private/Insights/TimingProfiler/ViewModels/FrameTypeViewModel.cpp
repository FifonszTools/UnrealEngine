// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FrameTypeViewModel.h"

#include "Internationalization/Internationalization.h"

#define LOCTEXT_NAMESPACE "UE::Insights::TimingProfiler::FrameTypeViewModel"

namespace UE::Insights::TimingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

TConstArrayView<FFrameTypeViewModel> FFrameTypeCollectionViewModel::GetAll()
{
	// Built on first use, so the texts are made after localization starts.
	static const FFrameTypeViewModel ViewModels[] =
	{
		{
			TraceFrameType_Game, TEXT("Game"), LOCTEXT("GameFrames", "Game Frames"),
			LOCTEXT("GameMenuToolTip", "Shows the Game Frames in the graph."), LOCTEXT("GameNoFrames", "No Game frames in this session"),
			FLinearColor(0.3f, 0.3f, 0.7f, 1.0f)
		},
		{
			TraceFrameType_Rendering, TEXT("Rendering"), LOCTEXT("RenderingFrames", "Rendering Frames"),
			LOCTEXT("RenderingMenuToolTip", "Shows the Rendering Frames in the graph."), LOCTEXT("RenderingNoFrames", "No Rendering frames in this session"),
			FLinearColor(0.7f, 0.3f, 0.3f, 1.0f)
		},
	};
	return MakeArrayView(ViewModels);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FFrameTypeViewModel& FFrameTypeCollectionViewModel::GetDefault()
{
	return GetAll()[0];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FFrameTypeViewModel* FFrameTypeCollectionViewModel::Find(ETraceFrameType FrameType)
{
	for (const FFrameTypeViewModel& ViewModel : GetAll())
	{
		if (ViewModel.FrameType == FrameType)
		{
			return &ViewModel;
		}
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FFrameTypeViewModel* FFrameTypeCollectionViewModel::FindByName(FStringView Name)
{
	for (const FFrameTypeViewModel& ViewModel : GetAll())
	{
		if (Name.Equals(ViewModel.Name, ESearchCase::IgnoreCase))
		{
			return &ViewModel;
		}
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler

#undef LOCTEXT_NAMESPACE
