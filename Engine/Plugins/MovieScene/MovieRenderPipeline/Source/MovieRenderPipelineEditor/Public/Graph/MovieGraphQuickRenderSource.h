// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Features/IModularFeature.h"
#include "Math/Range.h"
#include "Misc/FrameNumber.h"
#include "Misc/Optional.h"
#include "UObject/NameTypes.h"

class FText;
class UMovieGraphDataSourceConfig;
class UObject;
enum class EMovieGraphQuickRenderMode : uint8;

/**
 * A sequence other than the level sequence open in Sequencer that Quick Render can render as "the current sequence", such as an asset open
 * in another editor. Register it with IModularFeatures under GetModularFeatureName().
 *
 * The Current Sequence, Use Viewport Camera and Current Viewport modes render the first registered source that is active and
 * gives a data source configuration (CreateDataSourceConfig), in play in the editor, unless the mode settings name a level sequence
 * (LevelSequenceOverride) or a level sequence is open in Sequencer. Quick Render makes the job, which renders with the graph data
 * source the configuration names; the viewport camera modes render the viewport's camera through a camera collection rather than a
 * level sequence.
 */
class IMovieGraphQuickRenderSource : public IModularFeature
{
public:
	static FName GetModularFeatureName()
	{
		static const FName FeatureName(TEXT("MovieGraphQuickRenderSource"));
		return FeatureName;
	}

	virtual ~IMovieGraphQuickRenderSource() = default;

	/** Whether Quick Render renders this source now, in place of the level sequence open in Sequencer. */
	virtual bool IsActive() const = 0;

	/**
	 * Makes the configuration, outered to InOuter, that describes what the source renders; Quick Render puts it on the job it makes
	 * (UMoviePipelineExecutorJob::DataSource). Returns null, with the reason in OutError, when the source has nothing to render.
	 */
	virtual UMovieGraphDataSourceConfig* CreateDataSourceConfig(UObject* InOuter, FText& OutError) const = 0;

	/** The frame a still renders: where the source's playhead is, in frames of the job's display rate. */
	virtual FFrameNumber GetCurrentFrame() const = 0;

	/**
	 * The range a Frame Range of Selection Range renders, in frames of the job's display rate with an exclusive end, or unset when the source
	 * has no selection range (the frames Playback Range renders are rendered then).
	 */
	virtual TOptional<TRange<FFrameNumber>> GetSelectionRange() const = 0;

	/**
	 * The name and tooltip that the menus and settings window opened for this source show for InMode, in place of the mode's own, which name
	 * Sequencer. Returns false to keep the mode's own. The level editor's menus keep theirs.
	 */
	virtual bool GetModeText(EMovieGraphQuickRenderMode InMode, FText& OutLabel, FText& OutToolTip) const
	{
		return false;
	}
};
