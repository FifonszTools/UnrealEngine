// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/CoreMiscDefines.h"
#include "PreviewScene.h"
#include "SoundContainerEditorHooks.h"
#include "SubsonicSoundContainer.h"
#include "Templates/UniquePtr.h"
#include "UObject/GCObject.h"
#include "UObject/ObjectPtr.h"

class FReferenceCollector;

namespace UE::Subsonic
{
	class USubsonicEventCollection;
	class USubsonicEventCollectionExecutor;
}

namespace UE::Subsonic::Editor
{
	/**
	 * Plays one wave of a sound container as Play Sound plays it, with the container's values and the wave's own, so an editor
	 * can hear a container without a collection asset to play it from, such as a Blueprint variable's. A collection of the
	 * preview's own, which no asset holds, has a Play event of one Play Sound and a Stop event of one Stop Sound, on one sound;
	 * an executor plays them on the editor's audio device, in a preview world of the preview's own, with no position, so the
	 * sound is not attenuated. One preview plays at a time.
	 */
	class FSoundContainerPreview final : public FGCObject
	{
	public:
		FSoundContainerPreview() = default;
		virtual ~FSoundContainerPreview() override;

		UE_NONCOPYABLE(FSoundContainerPreview);

		/**
		 * Plays the entry at EntryIndex of Sounds alone, so a selector plays that wave each time, with the container's playback
		 * mode and values and the entry's own. A preview already playing stops at once. Returns the new preview's id, for
		 * IsPlaying and Update, or INDEX_NONE when nothing plays: no such entry, an entry with no sound, a sound that fails to
		 * load or that Play Sound does not play there, or no audio device.
		 */
		int32 Play(const FSoundContainer& Sounds, int32 EntryIndex);

		/**
		 * Stops the preview playing, fading it out over its entry's release time. Play Sound has no release of its own, so the
		 * Stop event's Stop Sound fades it, as Stop Source releases what Play Source plays.
		 */
		void Stop();

		/** Whether PreviewId is the last preview played, and it has not ended or been stopped. */
		bool IsPlaying(int32 PreviewId) const;

		/**
		 * Brings the preview PreviewId, while it plays, in line with the same entry of Sounds, as an audition hears a live edit
		 * (see FSoundContainerConsumer::PushAuditionValues): its level, pitch and filters, and where its window ends. Its start,
		 * its fade in, its playback mode and a change of its wave take effect when it plays again. Sends nothing while the entry
		 * is unchanged.
		 */
		void Update(int32 PreviewId, const FSoundContainer& Sounds);

		/** The collection the preview plays, which a test reads; null until the first play. */
		const USubsonicEventCollection* GetCollection() const;

		//~ Begin FGCObject interface
		virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
		virtual FString GetReferencerName() const override;
		//~ End FGCObject interface

	private:
		// Makes the collection, and an executor of it on the editor's audio device, again if that device has changed. Returns
		// whether the executor runs.
		bool PrepareExecutor();

		// Gives the Play event's Play Sound EntrySounds, a container of one entry, conformed under Play Sound's rules, and keeps
		// the entry's release for a stop. Returns whether the action took it.
		bool WritePlayedSounds(FSoundContainer EntrySounds);

		// Executes the Stop event, which fades the sound out over FadeOutTime; zero stops it at once.
		void ExecuteStop(float FadeOutTime);

		// The world the executor plays in, an editor preview world, so the engine plays its sound as a preview sound, as it plays
		// the Content Browser's: unpausable, and outside the level editor's real-time volume, which leaves a sound with no world
		// silent while real-time audio is off.
		TUniquePtr<FPreviewScene> PreviewScene;

		TObjectPtr<USubsonicEventCollection> Collection;
		TObjectPtr<USubsonicEventCollectionExecutor> Executor;

		// The entry the last Play or Update gave the Play Sound, as it stood before conforming, which Update compares an edit
		// against.
		FSoundContainer PlayedSounds;

		// The preview playing, the entry of the container it plays, and the id the last Play gave.
		int32 PlayingId = INDEX_NONE;
		int32 PlayingEntryIndex = INDEX_NONE;
		int32 LastId = INDEX_NONE;

		// The release time of the entry playing, which a stop fades it out over.
		float ReleaseTime = 0.0f;
	};

	/**
	 * The preview the SoundContainer editors' lanes play a wave through (see UE::SoundContainer::Editor::RegisterPreview):
	 * USubsonicEditorSubsystem's sound container preview, which plays it as Play Sound plays it. The editor module registers
	 * it at startup. Plays nothing once the editor shuts down.
	 */
	class FSubsystemSoundContainerPreview final : public UE::SoundContainer::Editor::ISoundContainerPreview
	{
	public:
		virtual int32 Play(const FSoundContainer& Sounds, int32 EntryIndex) override;
		virtual bool IsPlaying(int32 PreviewId) const override;
		virtual void Update(int32 PreviewId, const FSoundContainer& Sounds) override;
		virtual void Stop() override;
	};
} // namespace UE::Subsonic::Editor
