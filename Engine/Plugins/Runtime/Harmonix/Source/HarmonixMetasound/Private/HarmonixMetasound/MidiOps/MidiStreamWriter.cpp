// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HarmonixMetasound/MidiOps/MidiStreamWriter.h"
#include "HarmonixMetasound/DataTypes/MidiStream.h"
#include "HarmonixMidi/MidiWriter.h"

namespace Harmonix::Midi::Ops
{
	using namespace HarmonixMetasound;
	FMidiStreamWriter::FMidiStreamWriter(TUniquePtr<FArchive>&& InArchive)
		: Archive(MoveTemp(InArchive))
	{}

	void FMidiStreamWriter::Process(const FMidiStream& InStream)
	{
		ensureMsgf(InStream.GetClock(), TEXT("Midi stream must have a midi clock for the MidiStreamWriter to process it"));
		if (TSharedPtr<const FMidiClock> MidiClock = InStream.GetClock())
		{
			using namespace MidiClockMessageTypes;
			for (const FMidiClockEvent& ClockEvent : MidiClock->GetMidiClockEventsInBlock())
			{
				if (const FAdvance* AsAdvance = ClockEvent.TryGet<MidiClockMessageTypes::FAdvance>())
				{
					Process(InStream, AsAdvance->FirstTickToProcess, AsAdvance->LastTickToProcess());
				}
			}
		}
	}

	void FMidiStreamWriter::Process(const FMidiStream& InStream, int32 FirstTickToProcess, int32 LastTickToProcess)
	{
		bool AddedEvents = false;
		for (const FMidiStreamEvent& MidiEvent : InStream.GetEventsInBlock())
		{
			if (FirstTickToProcess <= MidiEvent.CurrentMidiTick && MidiEvent.CurrentMidiTick <= LastTickToProcess)
			{
				const int32 OffsetTick = MidiEvent.CurrentMidiTick - FirstTickToProcess;
				const int32 MidiTick = NextWriteTick + OffsetTick;
				FMidiTrack& MidiTrack = MidiTracks.FindOrAdd(MidiEvent.TrackIndex);
				if (MidiEvent.MidiMessage.IsText())
				{
					const FString* EventText = InStream.GetMidiTrackText(MidiEvent.TrackIndex, MidiEvent.MidiMessage.GetTextIndex());
					if (EventText == nullptr)
					{
						continue;
					}

					AddedEvents |= MidiTrack.AddTextEvent(MidiTick, *EventText, MidiEvent.MidiMessage.GetTextType());
				}
				else
				{
					MidiTrack.AddEvent(FMidiEvent(MidiTick, MidiEvent.MidiMessage));
					AddedEvents = true;						
				}

			}
		}
		NextWriteTick += LastTickToProcess - FirstTickToProcess + 1;

		if (AddedEvents)
		{
			Archive->Seek(0);
			FMidiWriter MidiWriter = FMidiWriter(*Archive);
			for (TPair<int32, const FMidiTrack&> Pair : MidiTracks)
			{
				Pair.Value.WriteStdMidi(MidiWriter);
			}
		}
	}
};