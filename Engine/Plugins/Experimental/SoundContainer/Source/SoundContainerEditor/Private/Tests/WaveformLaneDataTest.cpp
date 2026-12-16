// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "CQTest.h"
#include "DSP/Dsp.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "WaveformLaneData.h"


namespace UE::SoundContainer::Editor::Test
{
	namespace WaveformLaneDataTestPrivate
	{
		float ToLinear(int32 Sample)
		{
			return static_cast<float>(Sample) / 32767.0f;
		}
	} // namespace WaveformLaneDataTestPrivate

	TEST_CLASS_WITH_FLAGS(WaveformLaneDataTest, "Audio.SoundContainer.Editor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(StereoRampDeinterleavesPerChannelMinMax)
		{
			using namespace WaveformLaneDataTestPrivate;

			// Left rises and right falls at a different slope, so a swapped channel or a wrong stride
			// changes every expected peak. Eight frames into four bins puts frames 2k and 2k+1 in bin k.
			constexpr int32 NumFrames = 8;
			constexpr int32 NumBins = 4;
			constexpr uint32 SampleRate = 48000;

			TArray<int16> Pcm;
			for (int32 Frame = 0; Frame < NumFrames; ++Frame)
			{
				Pcm.Add(static_cast<int16>(Frame * 1000));
				Pcm.Add(static_cast<int16>(Frame * -2000));
			}

			const TSharedRef<FWaveformLaneData> Data = BuildWaveformLaneData(Pcm, 2, SampleRate, NumBins);
			ASSERT_THAT(AreEqual(2, Data->Channels.Num()));
			ASSERT_THAT(AreEqual(NumBins, Data->Channels[0].Maxs.Num()));
			ASSERT_THAT(AreEqual(NumBins, Data->Channels[1].Mins.Num()));
			ASSERT_THAT(AreEqual(SampleRate, Data->SampleRate));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(static_cast<float>(NumFrames) / SampleRate, Data->DurationSeconds)));
			ASSERT_THAT(IsFalse(Data->bHasClipping));

			for (int32 Bin = 0; Bin < NumBins; ++Bin)
			{
				const int32 FirstFrame = Bin * 2;
				const int32 SecondFrame = FirstFrame + 1;
				const FWaveformLanePeaks& Left = Data->Channels[0];
				const FWaveformLanePeaks& Right = Data->Channels[1];

				ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(ToLinear(FirstFrame * 1000), Left.Mins[Bin])));
				ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(ToLinear(SecondFrame * 1000), Left.Maxs[Bin])));
				ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(ToLinear(SecondFrame * -2000), Right.Mins[Bin])));
				ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(ToLinear(FirstFrame * -2000), Right.Maxs[Bin])));
			}
		}

		TEST_METHOD(FullScaleSampleSetsClippingFlag)
		{
			const TArray<int16> Quiet = { 0, 12000, -32000, 32000 };
			ASSERT_THAT(IsFalse(BuildWaveformLaneData(Quiet, 1, 48000, 4)->bHasClipping));

			const TArray<int16> PositiveClip = { 0, 32767, 0, 0 };
			ASSERT_THAT(IsTrue(BuildWaveformLaneData(PositiveClip, 1, 48000, 4)->bHasClipping));

			const TArray<int16> NegativeClip = { 0, 0, -32768, 0 };
			ASSERT_THAT(IsTrue(BuildWaveformLaneData(NegativeClip, 1, 48000, 4)->bHasClipping));
		}

		TEST_METHOD(FewerFramesThanBinsYieldsOneBinPerFrame)
		{
			using namespace WaveformLaneDataTestPrivate;

			const TArray<int16> Pcm = { 100, -200, 300, -400, 500 };
			const TSharedRef<FWaveformLaneData> Data = BuildWaveformLaneData(Pcm, 1, 48000);
			ASSERT_THAT(AreEqual(1, Data->Channels.Num()));
			ASSERT_THAT(AreEqual(Pcm.Num(), Data->Channels[0].Maxs.Num()));
			ASSERT_THAT(AreEqual(Pcm.Num(), Data->Channels[0].Mins.Num()));

			for (int32 Frame = 0; Frame < Pcm.Num(); ++Frame)
			{
				ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(ToLinear(Pcm[Frame]), Data->Channels[0].Mins[Frame])));
				ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(ToLinear(Pcm[Frame]), Data->Channels[0].Maxs[Frame])));
			}
		}

		TEST_METHOD(TrailingPartialFrameIsIgnored)
		{
			using namespace WaveformLaneDataTestPrivate;

			// Five samples in two channels are two whole frames and a stray sample, which the bins and the duration leave out.
			const TArray<int16> Pcm = { 100, -200, 300, -400, 500 };
			const TSharedRef<FWaveformLaneData> Data = BuildWaveformLaneData(Pcm, 2, 48000);
			ASSERT_THAT(AreEqual(2, Data->Channels.Num()));
			ASSERT_THAT(AreEqual(2, Data->Channels[0].Maxs.Num()));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(2.0f / 48000.0f, Data->DurationSeconds)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(ToLinear(300), Data->Channels[0].Maxs[1])));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(ToLinear(-400), Data->Channels[1].Mins[1])));
		}

		TEST_METHOD(DegenerateInputYieldsEmptyData)
		{
			const TArray<int16> Pcm = { 100, -200, 300, -400 };
			ASSERT_THAT(IsTrue(BuildWaveformLaneData(Pcm, 0, 48000)->Channels.IsEmpty()));
			ASSERT_THAT(IsTrue(BuildWaveformLaneData(Pcm, 2, 48000, 0)->Channels.IsEmpty()));
			ASSERT_THAT(IsTrue(BuildWaveformLaneData(TConstArrayView<int16>(Pcm.GetData(), 1), 2, 48000)->Channels.IsEmpty()));
			ASSERT_THAT(IsTrue(BuildWaveformLaneData(TConstArrayView<int16>(), 1, 48000)->Channels.IsEmpty()));
		}

		TEST_METHOD(EnvelopeGainHoldsLevelAcrossFullDuration)
		{
			FWaveformLaneEnvelope Envelope;
			Envelope.LevelLinear = 0.5f;

			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, Envelope.EvaluateGain(0.0f, 2.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, Envelope.EvaluateGain(1.0f, 2.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, Envelope.EvaluateGain(2.0f, 2.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, Envelope.EvaluateGain(-0.01f, 2.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, Envelope.EvaluateGain(2.01f, 2.0f))));
		}

		TEST_METHOD(EnvelopeGainRampsLinearly)
		{
			FWaveformLaneEnvelope Envelope;
			Envelope.FadeInSeconds = 1.0f;
			Envelope.FadeOutSeconds = 0.5f;

			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, Envelope.EvaluateGain(0.0f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, Envelope.EvaluateGain(0.5f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.0f, Envelope.EvaluateGain(1.0f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.0f, Envelope.EvaluateGain(3.5f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, Envelope.EvaluateGain(3.75f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, Envelope.EvaluateGain(4.0f, 4.0f))));
		}

		TEST_METHOD(EnvelopeGainIsZeroOutsideWindow)
		{
			FWaveformLaneEnvelope Envelope;
			Envelope.StartSeconds = 1.0f;
			Envelope.EndSeconds = 3.0f;
			Envelope.FadeInSeconds = 0.5f;

			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, Envelope.EvaluateGain(0.99f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, Envelope.EvaluateGain(1.0f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, Envelope.EvaluateGain(1.25f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.0f, Envelope.EvaluateGain(3.0f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, Envelope.EvaluateGain(3.01f, 4.0f))));

			// A window end past the wave's end ramps the bars down by the wave's end, as the outline and the engine do.
			Envelope.EndSeconds = 6.0f;
			Envelope.FadeOutSeconds = 1.0f;
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, Envelope.EvaluateGain(3.5f, 4.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, Envelope.EvaluateGain(4.0f, 4.0f))));
		}

		TEST_METHOD(ALoopsLaterPassesPlayTheWaveBeforeItsStart)
		{
			// A loop of the whole wave plays it from its top on its later passes, so the wave before the start holds the level,
			// while the window from the start still fades in.
			FWaveformLaneEnvelope Envelope;
			Envelope.StartSeconds = 1.0f;
			Envelope.FadeInSeconds = 1.0f;
			Envelope.LevelLinear = 0.5f;
			ASSERT_THAT(IsNear(0.0f, Envelope.EvaluateGain(0.5f, 4.0f), UE_KINDA_SMALL_NUMBER));
			Envelope.bPlaysBeforeStart = true;
			ASSERT_THAT(IsNear(0.5f, Envelope.EvaluateGain(0.5f, 4.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.25f, Envelope.EvaluateGain(1.5f, 4.0f), UE_KINDA_SMALL_NUMBER));
		}

		TEST_METHOD(ALaneWithoutAFadeOutHasNoFadeOutBox)
		{
			// The fade out's box sits where its ramp starts, a second before the end of a 4 second wave 400 pixels wide.
			const FVector2f WaveSize(400.0f, 100.0f);
			const FVector2f FadeOutBox(300.0f, GetWaveformLaneEnvelopeY(1.0f) * WaveSize.Y);
			FWaveformLaneEnvelope Envelope;
			Envelope.FadeOutSeconds = 1.0f;
			ASSERT_THAT(IsTrue(GetWaveformLaneBoxCenter(EWaveformLaneHandle::FadeOut, Envelope, 4.0f, WaveSize).IsSet()));
			const TOptional<EWaveformLaneHandle> PressedWithFadeOut = FindWaveformLaneHandleAt(Envelope, 4.0f, FadeOutBox, WaveSize, 5.0f);
			ASSERT_THAT(IsTrue(PressedWithFadeOut.IsSet() && PressedWithFadeOut.GetValue() == EWaveformLaneHandle::FadeOut));

			// A loop never reaches its window's end, so its lane offers no fade out to grab.
			Envelope.bHasFadeOut = false;
			ASSERT_THAT(IsFalse(GetWaveformLaneBoxCenter(EWaveformLaneHandle::FadeOut, Envelope, 4.0f, WaveSize).IsSet()));
			ASSERT_THAT(IsTrue(GetWaveformLaneBoxCenter(EWaveformLaneHandle::Level, Envelope, 4.0f, WaveSize).IsSet()));
			const TOptional<EWaveformLaneHandle> Pressed = FindWaveformLaneHandleAt(Envelope, 4.0f, FadeOutBox, WaveSize, 5.0f);
			ASSERT_THAT(IsFalse(Pressed.IsSet() && Pressed.GetValue() == EWaveformLaneHandle::FadeOut));
		}

		TEST_METHOD(WindowBoundsStayWithinTheWave)
		{
			FWaveformLaneEnvelope Envelope;
			float StartSeconds = -1.0f;
			float EndSeconds = -1.0f;

			// A negative end is the wave's end.
			GetWaveformLaneWindowBounds(Envelope, 4.0f, StartSeconds, EndSeconds);
			ASSERT_THAT(IsTrue(StartSeconds == 0.0f && EndSeconds == 4.0f));

			// A start past the wave's end pins there, and the end never comes before the start.
			Envelope.StartSeconds = 6.0f;
			Envelope.EndSeconds = 5.0f;
			GetWaveformLaneWindowBounds(Envelope, 4.0f, StartSeconds, EndSeconds);
			ASSERT_THAT(IsTrue(StartSeconds == 4.0f && EndSeconds == 4.0f));

			Envelope.StartSeconds = -1.0f;
			Envelope.EndSeconds = 0.0f;
			GetWaveformLaneWindowBounds(Envelope, 4.0f, StartSeconds, EndSeconds);
			ASSERT_THAT(IsTrue(StartSeconds == 0.0f && EndSeconds == 0.0f));
		}

		TEST_METHOD(ClipRuleAtPlusTwelveDecibels)
		{
			const float PlusTwelveDecibels = ::Audio::ConvertToLinear(12.0f);

			// +12 dB is a gain of about 3.98, so full scale is reached between 0.25 and 0.26.
			ASSERT_THAT(IsFalse(IsWaveformBinClipped(0.25f, -0.25f, PlusTwelveDecibels)));
			ASSERT_THAT(IsTrue(IsWaveformBinClipped(0.26f, 0.0f, PlusTwelveDecibels)));
			ASSERT_THAT(IsTrue(IsWaveformBinClipped(0.0f, -0.26f, PlusTwelveDecibels)));

			// A bin that clipped in the source stays flagged even when the envelope attenuates it.
			ASSERT_THAT(IsFalse(IsWaveformBinClipped(0.998f, -0.5f, 1.0f)));
			ASSERT_THAT(IsTrue(IsWaveformBinClipped(0.999f, -0.5f, 0.25f)));
		}

		// Whether Actual holds Expected's lines, point for point.
		static bool OutlinesMatch(const TArray<TArray<FVector2f>>& Expected, const TArray<TArray<FVector2f>>& Actual)
		{
			if (Expected.Num() != Actual.Num())
			{
				return false;
			}

			for (int32 Line = 0; Line < Expected.Num(); ++Line)
			{
				if (Expected[Line].Num() != Actual[Line].Num())
				{
					return false;
				}

				for (int32 Point = 0; Point < Expected[Line].Num(); ++Point)
				{
					if (!Actual[Line][Point].Equals(Expected[Line][Point], UE_KINDA_SMALL_NUMBER))
					{
						return false;
					}
				}
			}
			return true;
		}

		TEST_METHOD(EnvelopeOutlineRampsBetweenFloorAndLevel)
		{
			FWaveformLaneEnvelope Envelope;
			Envelope.LevelLinear = 0.8f;
			Envelope.FadeInSeconds = 0.5f;
			Envelope.FadeOutSeconds = 1.0f;

			// The fade in, the level and the fade out, each its own line.
			const TArray<TArray<FVector2f>> Expected =
			{
				{ { 0.0f, 0.0f }, { 0.5f, 0.8f } },
				{ { 0.5f, 0.8f }, { 3.0f, 0.8f } },
				{ { 3.0f, 0.8f }, { 4.0f, 0.0f } }
			};
			ASSERT_THAT(IsTrue(OutlinesMatch(Expected, BuildWaveformEnvelopeOutline(Envelope, 4.0f))));

			// Without fades, a window over the whole wave draws only the level, with no edge down to the floor at the wave's
			// own start or end.
			Envelope.FadeInSeconds = 0.0f;
			Envelope.FadeOutSeconds = 0.0f;
			const TArray<TArray<FVector2f>> Level = { { { 0.0f, 0.8f }, { 4.0f, 0.8f } } };
			ASSERT_THAT(IsTrue(OutlinesMatch(Level, BuildWaveformEnvelopeOutline(Envelope, 4.0f))));

			// A window that starts and ends inside the wave draws only its level too: its bars mark its ends.
			Envelope.StartSeconds = 1.0f;
			Envelope.EndSeconds = 3.0f;
			ASSERT_THAT(IsTrue(OutlinesMatch({ { { 1.0f, 0.8f }, { 3.0f, 0.8f } } }, BuildWaveformEnvelopeOutline(Envelope, 4.0f))));

			ASSERT_THAT(IsTrue(BuildWaveformEnvelopeOutline(Envelope, 0.0f).IsEmpty()));
		}

		TEST_METHOD(EnvelopeOutlineMapsGainToHeight)
		{
			// Zero gain just above the bottom, unity on the centre line once the floor is allowed for, gain 2 near the top.
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.93f, GetWaveformLaneEnvelopeY(0.0f), 0.0001f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.505f, GetWaveformLaneEnvelopeY(1.0f), 0.0001f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.08f, GetWaveformLaneEnvelopeY(2.0f), 0.0001f)));

			// A gain past the ceiling pins to it, and the inverse round-trips within range and pins outside it.
			ASSERT_THAT(IsTrue(GetWaveformLaneEnvelopeY(4.0f) == GetWaveformLaneEnvelopeY(2.0f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, GetWaveformLaneEnvelopeLevel(GetWaveformLaneEnvelopeY(0.5f)), 0.0001f)));
			ASSERT_THAT(IsTrue(GetWaveformLaneEnvelopeLevel(1.0f) == 0.0f));
			ASSERT_THAT(IsTrue(GetWaveformLaneEnvelopeLevel(0.0f) == 2.0f));
		}

		TEST_METHOD(LaneBoxesSitAtTheFadeEndsAndMidwayAtTheLevel)
		{
			// A 4 s wave drawn 400 px wide and 100 px high, played from 1 s to 3 s, with a 0.5 s fade-in and a 0.25 s fade-out.
			FWaveformLaneEnvelope Envelope;
			Envelope.StartSeconds = 1.0f;
			Envelope.EndSeconds = 3.0f;
			Envelope.FadeInSeconds = 0.5f;
			Envelope.FadeOutSeconds = 0.25f;
			Envelope.LevelLinear = 0.5f;
			const FVector2f WaveSize(400.0f, 100.0f);
			const float LevelY = GetWaveformLaneEnvelopeY(0.5f) * WaveSize.Y;

			// Each fade's box ends its ramp and the level's sits midway between them, all at the level's height.
			const TOptional<FVector2f> FadeIn = GetWaveformLaneBoxCenter(EWaveformLaneHandle::FadeIn, Envelope, 4.0f, WaveSize);
			const TOptional<FVector2f> Level = GetWaveformLaneBoxCenter(EWaveformLaneHandle::Level, Envelope, 4.0f, WaveSize);
			const TOptional<FVector2f> FadeOut = GetWaveformLaneBoxCenter(EWaveformLaneHandle::FadeOut, Envelope, 4.0f, WaveSize);
			ASSERT_THAT(IsTrue(FadeIn.IsSet() && Level.IsSet() && FadeOut.IsSet()));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(150.0f, FadeIn->X) && FMath::IsNearlyEqual(LevelY, FadeIn->Y)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(275.0f, FadeOut->X) && FMath::IsNearlyEqual(LevelY, FadeOut->Y)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(212.5f, Level->X) && FMath::IsNearlyEqual(LevelY, Level->Y)));

			// A zero fade's box sits on its bar, and a fade longer than the window ends at the far bound, as the outline
			// draws it.
			Envelope.FadeInSeconds = 0.0f;
			Envelope.FadeOutSeconds = 5.0f;
			const TOptional<FVector2f> ZeroFadeIn = GetWaveformLaneBoxCenter(EWaveformLaneHandle::FadeIn, Envelope, 4.0f, WaveSize);
			const TOptional<FVector2f> LongFadeOut = GetWaveformLaneBoxCenter(EWaveformLaneHandle::FadeOut, Envelope, 4.0f, WaveSize);
			ASSERT_THAT(IsTrue(ZeroFadeIn.IsSet() && LongFadeOut.IsSet()));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(100.0f, ZeroFadeIn->X)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(100.0f, LongFadeOut->X)));

			// The window's bounds have bars rather than boxes, and a wave without a duration has neither.
			ASSERT_THAT(IsFalse(GetWaveformLaneBoxCenter(EWaveformLaneHandle::WindowStart, Envelope, 4.0f, WaveSize).IsSet()));
			ASSERT_THAT(IsFalse(GetWaveformLaneBoxCenter(EWaveformLaneHandle::WindowEnd, Envelope, 4.0f, WaveSize).IsSet()));
			ASSERT_THAT(IsFalse(GetWaveformLaneBoxCenter(EWaveformLaneHandle::Level, Envelope, 0.0f, WaveSize).IsSet()));

			// An empty window has no room to fade, so it draws no boxes, only the bars that take its presses.
			Envelope.EndSeconds = Envelope.StartSeconds;
			ASSERT_THAT(IsFalse(GetWaveformLaneBoxCenter(EWaveformLaneHandle::FadeIn, Envelope, 4.0f, WaveSize).IsSet()));
			ASSERT_THAT(IsFalse(GetWaveformLaneBoxCenter(EWaveformLaneHandle::Level, Envelope, 4.0f, WaveSize).IsSet()));
			ASSERT_THAT(IsFalse(GetWaveformLaneBoxCenter(EWaveformLaneHandle::FadeOut, Envelope, 4.0f, WaveSize).IsSet()));
		}

		TEST_METHOD(LanePressTakesABoxBeforeABar)
		{
			// The same 4 s wave, 400 px by 100 px, played from 1 s to 3 s; a press reaches 6 px.
			FWaveformLaneEnvelope Envelope;
			Envelope.StartSeconds = 1.0f;
			Envelope.EndSeconds = 3.0f;
			Envelope.FadeInSeconds = 0.5f;
			Envelope.FadeOutSeconds = 0.25f;
			const FVector2f WaveSize(400.0f, 100.0f);
			const float LevelY = GetWaveformLaneEnvelopeY(1.0f) * WaveSize.Y;
			auto PressAt = [&Envelope, WaveSize](float X, float Y)
			{
				return FindWaveformLaneHandleAt(Envelope, 4.0f, FVector2f(X, Y), WaveSize, 6.0f);
			};
			auto Takes = [](const TOptional<EWaveformLaneHandle>& Pressed, EWaveformLaneHandle Handle)
			{
				return Pressed.IsSet() && *Pressed == Handle;
			};

			// A box takes a press within reach across each axis.
			ASSERT_THAT(IsTrue(Takes(PressAt(152.0f, LevelY + 4.0f), EWaveformLaneHandle::FadeIn)));
			ASSERT_THAT(IsTrue(Takes(PressAt(212.5f, LevelY - 5.0f), EWaveformLaneHandle::Level)));
			ASSERT_THAT(IsTrue(Takes(PressAt(273.0f, LevelY), EWaveformLaneHandle::FadeOut)));

			// The ramps and the level away from the boxes drag nothing, while a bar moves its bound at any height. Outside
			// the window beyond the bars, nothing drags.
			ASSERT_THAT(IsFalse(PressAt(125.0f, LevelY).IsSet()));
			ASSERT_THAT(IsFalse(PressAt(212.5f, LevelY - 20.0f).IsSet()));
			ASSERT_THAT(IsTrue(Takes(PressAt(104.0f, 5.0f), EWaveformLaneHandle::WindowStart)));
			ASSERT_THAT(IsTrue(Takes(PressAt(296.0f, 95.0f), EWaveformLaneHandle::WindowEnd)));
			ASSERT_THAT(IsFalse(PressAt(50.0f, LevelY).IsSet()));
			ASSERT_THAT(IsFalse(PressAt(350.0f, LevelY).IsSet()));

			// A zero fade's box sits on its bar: a press on the box draws the fade out, and one elsewhere on the bar moves the
			// bound.
			Envelope.FadeInSeconds = 0.0f;
			ASSERT_THAT(IsTrue(Takes(PressAt(101.0f, LevelY), EWaveformLaneHandle::FadeIn)));
			ASSERT_THAT(IsTrue(Takes(PressAt(101.0f, LevelY - 20.0f), EWaveformLaneHandle::WindowStart)));

			// Where boxes crowd, the nearest takes the press.
			Envelope.FadeInSeconds = 0.9f;
			Envelope.FadeOutSeconds = 0.9f;
			ASSERT_THAT(IsTrue(Takes(PressAt(194.0f, LevelY), EWaveformLaneHandle::FadeIn)));
			ASSERT_THAT(IsTrue(Takes(PressAt(199.0f, LevelY), EWaveformLaneHandle::Level)));
			ASSERT_THAT(IsTrue(Takes(PressAt(207.0f, LevelY), EWaveformLaneHandle::FadeOut)));

			// Where both bars are within reach, the nearer one takes the press.
			Envelope.EndSeconds = 1.04f;
			Envelope.FadeInSeconds = 0.0f;
			Envelope.FadeOutSeconds = 0.0f;
			ASSERT_THAT(IsTrue(Takes(PressAt(101.0f, LevelY - 20.0f), EWaveformLaneHandle::WindowStart)));
			ASSERT_THAT(IsTrue(Takes(PressAt(103.5f, LevelY - 20.0f), EWaveformLaneHandle::WindowEnd)));

			// An empty window leaves nothing to fade over, so its bars take every press, by the side it falls on, and a drag
			// opens it again.
			Envelope.EndSeconds = 1.0f;
			ASSERT_THAT(IsTrue(Takes(PressAt(98.0f, LevelY), EWaveformLaneHandle::WindowStart)));
			ASSERT_THAT(IsTrue(Takes(PressAt(102.0f, LevelY), EWaveformLaneHandle::WindowEnd)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.5f, DragWaveformLaneHandle(EWaveformLaneHandle::WindowEnd, Envelope, 4.0f, 0.5f, 0.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, DragWaveformLaneHandle(EWaveformLaneHandle::WindowStart, Envelope, 4.0f, -0.5f, 0.0f))));
		}

		TEST_METHOD(LaneDragMovesItsHandleWithinTheWindow)
		{
			FWaveformLaneEnvelope Envelope;
			Envelope.StartSeconds = 1.0f;
			Envelope.EndSeconds = 3.0f;
			Envelope.FadeInSeconds = 0.5f;
			Envelope.FadeOutSeconds = 0.5f;

			// Dragging right lengthens a fade-in and shortens a fade-out, each within the window.
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.75f, DragWaveformLaneHandle(EWaveformLaneHandle::FadeIn, Envelope, 4.0f, 0.25f, 0.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.25f, DragWaveformLaneHandle(EWaveformLaneHandle::FadeOut, Envelope, 4.0f, 0.25f, 0.0f))));
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::FadeIn, Envelope, 4.0f, -1.0f, 0.0f) == 0.0f));
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::FadeOut, Envelope, 4.0f, -5.0f, 0.0f) == 2.0f));

			// A bound moves between the wave's start or end and the other bound, never closer to it than the minimum
			// window, so a drag never empties the window.
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.75f, DragWaveformLaneHandle(EWaveformLaneHandle::WindowStart, Envelope, 4.0f, -0.25f, 0.0f))));
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::WindowStart, Envelope, 4.0f, -5.0f, 0.0f) == 0.0f));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(3.0f - WaveformLaneMinWindowSeconds, DragWaveformLaneHandle(EWaveformLaneHandle::WindowStart, Envelope, 4.0f, 5.0f, 0.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(3.5f, DragWaveformLaneHandle(EWaveformLaneHandle::WindowEnd, Envelope, 4.0f, 0.5f, 0.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.0f + WaveformLaneMinWindowSeconds, DragWaveformLaneHandle(EWaveformLaneHandle::WindowEnd, Envelope, 4.0f, -5.0f, 0.0f))));

			FWaveformLaneEnvelope FromWaveStart = Envelope;
			FromWaveStart.StartSeconds = 0.0f;
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::WindowEnd, FromWaveStart, 4.0f, -5.0f, 0.0f) > 0.0f));

			// An end reaching the wave's end reads -1, and one already there moves back from it.
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::WindowEnd, Envelope, 4.0f, 5.0f, 0.0f) == -1.0f));
			Envelope.EndSeconds = -1.0f;
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::WindowEnd, Envelope, 4.0f, 0.0f, 0.0f) == -1.0f));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(3.5f, DragWaveformLaneHandle(EWaveformLaneHandle::WindowEnd, Envelope, 4.0f, -0.5f, 0.0f))));

			// A stored fade longer than the window is measured from the window's length, so a drag shortens it from there.
			FWaveformLaneEnvelope LongFadeEnvelope;
			LongFadeEnvelope.StartSeconds = 1.0f;
			LongFadeEnvelope.EndSeconds = 3.0f;
			LongFadeEnvelope.FadeInSeconds = 5.0f;
			LongFadeEnvelope.FadeOutSeconds = 5.0f;
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.5f, DragWaveformLaneHandle(EWaveformLaneHandle::FadeIn, LongFadeEnvelope, 4.0f, -0.5f, 0.0f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.5f, DragWaveformLaneHandle(EWaveformLaneHandle::FadeOut, LongFadeEnvelope, 4.0f, 0.5f, 0.0f))));

			// The level follows the vertical travel alone, its outline moving with the pointer, between 0 and gain 2.
			Envelope.LevelLinear = 1.0f;
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.5f, DragWaveformLaneHandle(EWaveformLaneHandle::Level, Envelope, 4.0f, 0.0f, -0.2125f), 0.001f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.0f, DragWaveformLaneHandle(EWaveformLaneHandle::Level, Envelope, 4.0f, 1.0f, 0.0f), 0.001f)));
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::Level, Envelope, 4.0f, 0.0f, 1.0f) == 0.0f));
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::Level, Envelope, 4.0f, 0.0f, -1.0f) == 2.0f));

			// A level above gain 2 (+12 dB here), as a selector wave's own level stacked on the shared one can reach, is drawn
			// pinned at 2. It holds under a press or an upward drag, and falls in proportion to the drawn level as the pointer
			// moves down: halving the drawn level halves it, rather than jumping to the pointer.
			Envelope.LevelLinear = 4.0f;
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::Level, Envelope, 4.0f, 0.0f, 0.0f) == 4.0f));
			ASSERT_THAT(IsTrue(DragWaveformLaneHandle(EWaveformLaneHandle::Level, Envelope, 4.0f, 0.0f, -0.1f) == 4.0f));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(2.0f, DragWaveformLaneHandle(EWaveformLaneHandle::Level, Envelope, 4.0f, 0.0f, 0.425f), 0.001f)));

			// A silent level, which no proportion moves, rises with the pointer from 0.
			Envelope.LevelLinear = 0.0f;
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, DragWaveformLaneHandle(EWaveformLaneHandle::Level, Envelope, 4.0f, 0.0f, -0.2125f), 0.001f)));
		}

		TEST_METHOD(OverlappingFadesCrossInAnX)
		{
			// The fades overlap across the middle second: each runs its whole length, crossing the other at 2 s, and no level
			// line fits between them.
			FWaveformLaneEnvelope Envelope;
			Envelope.LevelLinear = 1.0f;
			Envelope.FadeInSeconds = 2.5f;
			Envelope.FadeOutSeconds = 2.5f;
			const TArray<TArray<FVector2f>> Crossed =
			{
				{ { 0.0f, 0.0f }, { 2.5f, 1.0f } },
				{ { 1.5f, 1.0f }, { 4.0f, 0.0f } }
			};
			ASSERT_THAT(IsTrue(OutlinesMatch(Crossed, BuildWaveformEnvelopeOutline(Envelope, 4.0f))));

			// A fade longer than the window stops at its far end, at the gain it reaches there; the other fade, of no length,
			// draws nothing, wherever the window ends.
			Envelope.FadeInSeconds = 5.0f;
			Envelope.FadeOutSeconds = 0.0f;
			ASSERT_THAT(IsTrue(OutlinesMatch({ { { 0.0f, 0.0f }, { 4.0f, 0.8f } } }, BuildWaveformEnvelopeOutline(Envelope, 4.0f))));
			Envelope.EndSeconds = 3.0f;
			ASSERT_THAT(IsTrue(OutlinesMatch({ { { 0.0f, 0.0f }, { 3.0f, 0.6f } } }, BuildWaveformEnvelopeOutline(Envelope, 4.0f))));

			Envelope.EndSeconds = -1.0f;
			Envelope.FadeInSeconds = 0.0f;
			Envelope.FadeOutSeconds = 5.0f;
			ASSERT_THAT(IsTrue(OutlinesMatch({ { { 0.0f, 0.8f }, { 4.0f, 0.0f } } }, BuildWaveformEnvelopeOutline(Envelope, 4.0f))));
			Envelope.StartSeconds = 1.0f;
			ASSERT_THAT(IsTrue(OutlinesMatch({ { { 1.0f, 0.6f }, { 4.0f, 0.0f } } }, BuildWaveformEnvelopeOutline(Envelope, 4.0f))));
		}
	};
} // namespace UE::SoundContainer::Editor::Test
