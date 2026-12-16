// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Features/IModularFeature.h"
#include "UObject/NameTypes.h"

class ULevelSequence;

/**
 * Modular feature: post-processes the sequences of a runtime recording once its import has rebuilt them, before they are saved.
 *
 * Lets a game fix up what a recording captured from the recording player's point of view but shouldn't show in playback, with knowledge the generic
 * import doesn't have.
 *
 * Registered by editor modules and used by the runtime recording import in RuntimeRecordingEditor.
 */
class IRuntimeRecordingImportPostProcessor : public IModularFeature
{
public:
	virtual ~IRuntimeRecordingImportPostProcessor() = default;

	/** Stable name used to register and look up this modular feature. */
	static FName GetFeatureName()
	{
		static const FName Name("RuntimeRecordingImportPostProcessor");
		return Name;
	}

	/**
	 * Called once per import with every sequence it loaded, after the import's own passes have finalized their spawnable templates and tracks.
	 * The sequences are all handed over at once because related actors can be recorded in different sub-sequences.
	 *
	 * @param InRootSequence	The root sequence of the recording.
	 * @param InSequences		Every loaded sequence, the root and its sub-sequences.
	 */
	virtual void PostProcessImportedSequences(ULevelSequence& InRootSequence, TConstArrayView<ULevelSequence*> InSequences) const = 0;
};
