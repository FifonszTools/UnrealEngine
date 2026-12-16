// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Internationalization/Text.h"
#include "Math/Color.h"
#include "ProfilingDebugging/MiscTrace.h" // for ETraceFrameType

namespace UE::Insights::TimingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

/** One frame type: its name, its texts and its color. The list is fixed. */
struct FFrameTypeViewModel
{
	/** The trace frame type. */
	ETraceFrameType FrameType = TraceFrameType_Game;

	/** The name of the frame type, such as "Game". */
	const TCHAR* Name = TEXT("");

	/** The name in the frame type dropdown, such as "Game Frames". */
	FText DisplayName;

	/** The whole tooltip sentence of the dropdown entry, such as "Shows the Game Frames in the graph.". */
	FText MenuToolTip;

	/** The whole message of a graph that has no frame of this type, such as "No Game frames in this session". */
	FText NoFramesMessage;

	/** The color of the dropdown dot. */
	FLinearColor Color;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

/** The fixed list of frame types. */
class FFrameTypeCollectionViewModel
{
public:
	/** @return every view model, the default frame type first. */
	static TConstArrayView<FFrameTypeViewModel> GetAll();

	/** @return the view model of the default frame type (Game). */
	static const FFrameTypeViewModel& GetDefault();

	/** @return the view model of a trace frame type, or null if none has it. */
	static const FFrameTypeViewModel* Find(ETraceFrameType FrameType);

	/** @return the view model with this name, ignoring case, or null. */
	static const FFrameTypeViewModel* FindByName(FStringView Name);
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler
