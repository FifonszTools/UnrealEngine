// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HarmonixMetasound/MidiOps/PulseGenerator.h"

namespace Harmonix::Midi::Ops
{
	void FPulseGenerator::Enable(const bool bEnable)
	{
		Enabled = bEnable;
	}

	void FPulseGenerator::SetInterval(const FMusicTimeInterval& NewInterval)
	{
		Interval = NewInterval;

		Interval.IntervalMultiplier = FMath::Clamp(Interval.IntervalMultiplier, FMusicTimeInterval::MinIntervalMultiplier, FMusicTimeInterval::MaxIntervalMultiplier);
		Interval.OffsetMultiplier = FMath::Clamp(Interval.OffsetMultiplier, FMusicTimeInterval::MinOffsetMultiplier, FMusicTimeInterval::MaxOffsetMultiplier);
	}

	void FPulseGenerator::SetDutyCycle(float InDutyCycle)
	{
		DutyCycle = FMath::Clamp(InDutyCycle, 0.0f, 1.0f);
	}

	void FPulseGenerator::Reset()
	{
		NextPulses.Reset();
	}

	void FPulseGenerator::Process(
		const HarmonixMetasound::FMidiClock& MidiClock,
		const TFunctionRef<void(const FPulseInfo&)>& TriggerPulseOn,
		const TFunctionRef<void(const FPulseInfo&)>& TriggerPulseOff)
	{
		const bool bIntervalIsValid = Interval.Interval != EMidiClockSubdivisionQuantization::None;

		// ensure the pulse generator is lined up with the current clock phase
		if (NextPulses.IsEmpty())
		{
			const TOptional<FMusicTimestamp> FirstPulse = MusicSubdivisionGrid::FirstGridPositionAtOrAfter(MidiClock.GetSongMapEvaluator(), Interval, MidiClock.GetNextTickToProcessAtBlockFrame(0));
			if (!FirstPulse)
			{
				return;
			}
			NextPulses.Add(FPulse::On(*FirstPulse));
		}

		using namespace HarmonixMetasound;
		using namespace HarmonixMetasound::MidiClockMessageTypes;

		for (const FMidiClockEvent& ClockEvent : MidiClock.GetMidiClockEventsInBlock())
		{
			if (const FAdvance* AsAdvance = ClockEvent.TryGet<FAdvance>())
			{
				if (NextPulses.IsEmpty())
				{
					return;
				}

				// copy the value of the next pulse
				FPulse Pulse = NextPulses[0];
				int32 PulseTick = MidiClock.GetSongMapEvaluator().MusicTimestampToTick(Pulse.Timestamp);

				while (bIntervalIsValid && AsAdvance->LastTickToProcess() >= PulseTick)
				{
					if (Pulse.Type == FPulse::EType::On)
					{
						const ISongMapEvaluator& SongMaps = MidiClock.GetSongMapEvaluator();
						const TOptional<FMusicTimestamp> NextPulseOnTimestamp = MusicSubdivisionGrid::NextGridPositionAfter(SongMaps, Interval, Pulse.Timestamp);
						if (!NextPulseOnTimestamp)
						{
							break;
						}
						const FPulse NextPulseOn = FPulse::On(*NextPulseOnTimestamp);
						const float NextPulseOnTick = SongMaps.MusicTimestampToTick(NextPulseOn.Timestamp);
						const float DutyCycleClamped = FMath::Clamp(DutyCycle, 0.0f, 1.0f);
						const FPulse NextPulseOff = FPulse::Off(SongMaps.TickToMusicTimestamp(FMath::Lerp(static_cast<float>(PulseTick), NextPulseOnTick, DutyCycleClamped)));
						const int32 NextPulseOffTick = SongMaps.MusicTimestampToTick(NextPulseOff.Timestamp);

						// only send the Pulse if the PulseOff happens in the future
						if (NextPulseOffTick > PulseTick)
						{
							TriggerPulseOn({ ClockEvent.BlockFrameIndex, PulseTick });
							NextPulses.Add(NextPulseOff);
						}

						NextPulses.Add(NextPulseOn);

						NextPulses.RemoveAt(0);
					}
					else
					{
						TriggerPulseOff({ ClockEvent.BlockFrameIndex, PulseTick });
						NextPulses.RemoveAt(0);
					}

					if (NextPulses.IsEmpty())
					{
						break;
					}
					
					Pulse = NextPulses[0];
					PulseTick = MidiClock.GetSongMapEvaluator().MusicTimestampToTick(Pulse.Timestamp);
				}
			}
			else if (const FTimeSignatureChange* AsTimeSigChange = ClockEvent.TryGet<FTimeSignatureChange>())
			{
				AlignSubdivisionGrid(MidiClock.GetSongMapEvaluator(), AsTimeSigChange->Tick);
			}
			else if (const FLoop* AsLoop = ClockEvent.TryGet<FLoop>())
			{
				AlignSubdivisionGrid(MidiClock.GetSongMapEvaluator(), AsLoop->FirstTickInLoop);
			}
			else if (const FSeek* AsSeek = ClockEvent.TryGet<FSeek>())
			{
				AlignSubdivisionGrid(MidiClock.GetSongMapEvaluator(), AsSeek->NewNextTick);
			}
		}
	}

	void FPulseGenerator::AlignSubdivisionGrid(const ISongMapEvaluator& SongMaps, const int32 Tick)
	{
		const TOptional<FMusicTimestamp> NextPulseOn = MusicSubdivisionGrid::FirstGridPositionAtOrAfter(SongMaps, Interval, Tick);
		if (!NextPulseOn)
		{
			NextPulses.Reset();
			return;
		}

		// A sounding pulse ends where the clock lands rather than on the grid, which a loop might never reach.
		const FMusicTimestamp ClockTimestamp = SongMaps.TickToMusicTimestamp(static_cast<float>(Tick));
		for (FPulse& Pulse : NextPulses)
		{
			Pulse.Timestamp = Pulse.Type == FPulse::EType::Off ? ClockTimestamp : *NextPulseOn;
		}
	}

	void FMidiPulseGenerator::Reset()
	{
		FPulseGenerator::Reset();

		LastNoteOn.Reset();
	}

	void FMidiPulseGenerator::Process(const HarmonixMetasound::FMidiClock& MidiClock, HarmonixMetasound::FMidiStream& OutStream)
	{
		OutStream.PrepareBlock();

		// kill any notes if the interval becomes invalid
		if (GetInterval().Interval == EMidiClockSubdivisionQuantization::None && LastNoteOn.IsSet())
		{
			check(LastNoteOn->MidiMessage.IsNoteOn());
			const int32 NoteOffSample = 0;

			// Trigger the note off one tick before the note on
			const int32 NoteOffTick = MidiClock.GetNextTickToProcessAtBlockFrame(0);

			FMidiMsg Msg{ FMidiMsg::CreateAllNotesOff() };
			HarmonixMetasound::FMidiStreamEvent Event{ &VoiceGenerator, Msg };
			Event.BlockSampleFrameIndex = NoteOffSample;
			Event.AuthoredMidiTick = NoteOffTick;
			Event.CurrentMidiTick = NoteOffTick;
			Event.TrackIndex = 1;
			OutStream.InsertMidiEvent(Event);

			LastNoteOn.Reset();	
		}

		FPulseGenerator::Process(MidiClock,
			[this, &OutStream](const FPulseInfo& Pulse)
			{
				PulseNoteOn(Pulse.BlockFrameIndex, Pulse.Tick, OutStream);
			},
			[this, &OutStream](const FPulseInfo& Pulse)
			{
				PulseNoteOff(Pulse.BlockFrameIndex, Pulse.Tick, OutStream);
			});
	}

	void FMidiPulseGenerator::PulseNoteOn(const int32 BlockFrameIndex, const int32 PulseTick, HarmonixMetasound::FMidiStream& OutStream)
	{
		if (Enabled)
		{
			FMidiMsg Msg{ FMidiMsg::CreateNoteOn(Channel - 1, NoteNumber, Velocity) };
			HarmonixMetasound::FMidiStreamEvent Event{ &VoiceGenerator, Msg };
			Event.BlockSampleFrameIndex = BlockFrameIndex;
			Event.AuthoredMidiTick = PulseTick;
			Event.CurrentMidiTick = PulseTick;
			Event.TrackIndex = Track;
			OutStream.InsertMidiEvent(Event);

			LastNoteOn.Emplace(MoveTemp(Event));
		}
	}

	void FMidiPulseGenerator::PulseNoteOff(const int32 BlockFrameIndex, const int32 PulseTick, HarmonixMetasound::FMidiStream& OutStream)
	{
		// Note off if there was a previous note on
		if (LastNoteOn.IsSet())
		{
			check(LastNoteOn->MidiMessage.IsNoteOn());
			// Trigger the note off one tick before the note on
			const int32 NoteOffTick = PulseTick;

			FMidiMsg Msg{ FMidiMsg::CreateNoteOff(LastNoteOn->MidiMessage.GetStdChannel(), LastNoteOn->MidiMessage.GetStdData1()) };
			HarmonixMetasound::FMidiStreamEvent Event{ &VoiceGenerator, Msg };
			Event.BlockSampleFrameIndex = BlockFrameIndex;
			Event.AuthoredMidiTick = PulseTick;
			Event.CurrentMidiTick = PulseTick;
			Event.TrackIndex = LastNoteOn->TrackIndex;
			OutStream.InsertMidiEvent(Event);

			LastNoteOn.Reset();
		}
	}

}
