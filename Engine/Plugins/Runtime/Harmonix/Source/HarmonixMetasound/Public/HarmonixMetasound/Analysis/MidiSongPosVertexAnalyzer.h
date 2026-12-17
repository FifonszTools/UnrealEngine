// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Analysis/MetasoundFrontendAnalyzerFactory.h"
#include "Analysis/MetasoundFrontendVertexAnalyzer.h"
#include "MetasoundSampleCounter.h"

#include "SpmcAnalysisResultQueue.h"
#include "MidiClockSongPos.h"
#include "HarmonixMidi/MidiSongPos.h"
#include "HarmonixMetasound/DataTypes/MusicTransport.h"
#include "HarmonixMetasound/Subsystems/MidiClockUpdateSubsystem.h"

#include <memory>

#define UE_API HARMONIXMETASOUND_API

namespace HarmonixMetasound
{
	struct FMidiClockEvent;

	namespace MidiClockMessageTypes
	{
		struct FAdvance;
		struct FTempoChange;
		struct FTimeSignatureChange;
		struct FSpeedChange;
		struct FTransportChange;
		struct FLoop;
		struct FSeek;
	}
}

namespace HarmonixMetasound::Analysis
{
	class FMidiSongPosVertexAnalyzer final : public Metasound::Frontend::FVertexAnalyzerBase
	{
	public:
		static UE_API const Metasound::Frontend::FAnalyzerOutput SongPosition;

 		class FFactory final : public Metasound::Frontend::TVertexAnalyzerFactory<FMidiSongPosVertexAnalyzer>
		{
		public:
			UE_API virtual const TArray<Metasound::Frontend::FAnalyzerOutput>& GetAnalyzerOutputs() const override;
		};

		static UE_API const FName& GetAnalyzerName();
		static UE_API const FName& GetDataType();

		UE_API explicit FMidiSongPosVertexAnalyzer(const Metasound::Frontend::FCreateAnalyzerParams& InParams);
		UE_API virtual ~FMidiSongPosVertexAnalyzer();

		UE_API virtual void Execute() override;

	private:
		TWeakPtr<const FMidiClock> LastClock;
		FMidiClockSongPositionWriteRef LastMidiClockSongPos;
		TSharedPtr<FMidiClockSongPositionHistory> History;
		float SampleRate {0.0f};
		int32 BlockSize {0};
		Metasound::FSampleCount SampleCount {0};
		int32 LastTickProcessed {-1};
		int32 LastTempoMapTickProcessed {-1};
		int32 LastAdvanceUpToTick {-1};
		float CurrentFramesPerTick {0.0f};
		// Position of our last end-of-block write, for the residue chain.
		// Serial validation catches both ring wrap and history reset.
		FBufferPosition PreviousEndBlockPos;
		// That entry's block-corrected stamp. Kept here rather than read back off the entry,
		// whose PlatformTime is deliberately the uncorrected block stamp.
		double PreviousEndBlockStamp{0.0};

		// The first end-of-block of each 50ms window becomes the anchor at once, seeded from the previous anchor;
		// the window's best lands on it once, at close.
		static constexpr double AnchorWindowSeconds = 0.050;
		// How far the seed may disagree with the entry's observed time before the observation wins. Asymmetric:
		// delay only pushes later, so a late seed means a jump.
		static constexpr double MaxSeedAfterStampSeconds = 0.005;
		static constexpr double MaxSeedBeforeStampSeconds = 0.060;
		double LastAnchorPlatformTime{-1.0};   // window start; -1 = no anchor yet
		FBufferPosition CurrentAnchorPos;      // the anchor the current window is gathering for
		double LastEndBlockResidue{0.0};       // running drift, end of block to end of block
		bool bNextAnchorDiscontinuous{true};   // the first anchor has nothing before it
		FJumpCounts JumpCounts;                // stamped on every position, bumped per seek or loop
		bool bForceAnchorHere{false};          // set by a speed or transport change, consumed at the write
		bool bEndsTimeline{false};             // set by a seek or loop on its pre-jump position, consumed at the write
		EMusicPlayerTransportState LastTransportState{EMusicPlayerTransportState::Invalid};

		// The least delayed end-of-block of the current window,
		// held here rather than written through so the anchor's time stays put until the window closes.
		Metasound::FSampleCount BestObservationSampleCount{0};
		double BestObservationStamp{0.0};
		double BestObservationResidue{0.0};
		bool bHaveBestObservation{false};

		const ISongMapEvaluator* CurrentSongMapEvaluator {nullptr};

		// Makes the entry about to be written the anchor for a fresh window.
		void BeginAnchor(const FBufferPosition& Position, double EntryStamp, double InitialAnchorTime);

		// The time to start a new anchor at: extrapolated from the previous anchor where that can be trusted,
		// otherwise the entry's own observed time.
		double SeedAnchorTime(Metasound::FSampleCount AnchorSampleCount, double EntryStamp) const;

		// Keeps an end-of-block as the current window's best, if it beats what is already there.
		void OfferObservation(Metasound::FSampleCount InSampleCount, double EntryStamp, double Residue);

		// Lands the current window's best observation on the anchor it was gathered for.
		void FinishCurrentAnchor();

		// Each returns true when it has staged a position that the caller should write into the history. One per variant.
		bool ProcessAdvance(const MidiClockMessageTypes::FAdvance& Msg, const HarmonixMetasound::FMidiClockEvent& Event, int32& InOutBlockFrameAdvance);
		bool ProcessTempoChange(const MidiClockMessageTypes::FTempoChange& Msg, const HarmonixMetasound::FMidiClockEvent& Event, int32 BlockFrameAdvance);
		bool ProcessTimeSignatureChange(const MidiClockMessageTypes::FTimeSignatureChange& Msg, const HarmonixMetasound::FMidiClockEvent& Event, int32 BlockFrameAdvance);
		bool ProcessSpeedChange(const MidiClockMessageTypes::FSpeedChange& Msg, const HarmonixMetasound::FMidiClockEvent& Event, int32 BlockFrameAdvance);
		bool ProcessTransportChange(const MidiClockMessageTypes::FTransportChange& Msg, const HarmonixMetasound::FMidiClockEvent& Event, int32 BlockFrameAdvance);
		bool ProcessLoop(const MidiClockMessageTypes::FLoop& Msg, const HarmonixMetasound::FMidiClockEvent& Event, int32 BlockFrameAdvance);
		bool ProcessSeek(const MidiClockMessageTypes::FSeek& Msg, const HarmonixMetasound::FMidiClockEvent& Event, int32 BlockFrameAdvance);

		// A seek and a loop differ only in where they land, so they stage the same entry.
		bool ProcessSeekOrLoop(int32 DestinationTempoMapTick, const HarmonixMetasound::FMidiClockEvent& Event, int32 BlockFrameAdvance);

		// Pairs the entry's ticks with its sample position, which already counts the last advance.
		void StampTicksAfterAdvance();
	};
}

#undef UE_API
