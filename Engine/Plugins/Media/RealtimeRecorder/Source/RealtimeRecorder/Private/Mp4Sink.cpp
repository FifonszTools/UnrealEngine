// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "MP4Utilities.h"
#include "RealtimeRecorderLog.h"
#include "RecorderMp4Writer.h"
#include "RecorderOutputReservation.h"
#include "RecorderSink.h"

#include <atomic>

namespace UE::RealtimeRecorder
{
	using Private::FOutputReservation;

	FRecordedFile::FRecordedFile(const FString& InPath)
		: Path(FPaths::ConvertRelativePathToFull(InPath))
	{
		FScopeLock Lock(&FOutputReservation::Mutex);
		FOutputReservation::Owners.Add(FOutputReservation::Canonicalize(Path), this);
	}

	FRecordedFile::~FRecordedFile()
	{
		FScopeLock Lock(&FOutputReservation::Mutex);
		const FString Key = FOutputReservation::Canonicalize(Path);
		if (FOutputReservation::Owners.FindRef(Key) == this)
		{
			FOutputReservation::Owners.Remove(Key);
		}
	}

	bool FRecordedFile::DeleteIfOwned() const
	{
		const FString Key = FOutputReservation::Canonicalize(Path);
		FScopeLock Lock(&FOutputReservation::Mutex);
		if (FOutputReservation::Owners.FindRef(Key) != this || FOutputReservation::Active.Contains(Key))
		{
			return true;
		}
		if (!IFileManager::Get().Delete(*Path, false, true, true))
		{
			return false;
		}
		FOutputReservation::Owners.Remove(Key);
		return true;
	}

	namespace Private
	{
		constexpr double MuxerFinishTimeoutSeconds = 10.0;
		const TCHAR* const PartialSuffix = TEXT(".partial");

		class FMp4Sink : public ISink
		{
		public:
			FMp4Sink(const FString& InFilePath, const FMp4SinkOptions& InOptions)
				: FilePath(InFilePath)
				, Options(InOptions)
			{
			}

			virtual FString GetDescription() const override
			{
				return FString::Printf(TEXT("fragmented MP4 \"%s\""), *FilePath);
			}

			virtual bool Begin(const FVideoStreamInfo& InVideoInfo, FString& OutError) override
			{
#if UE_BUILD_SHIPPING
				if (InVideoInfo.Codec != EVideoCodec::VP9)
				{
					OutError = TEXT("only VP9 video is supported in Shipping builds");
					return false;
				}
#endif
				VideoInfo = InVideoInfo;
				WritingPath = Options.bWritePartialFile ? FilePath + PartialSuffix : FilePath;
				if (!Reservation.TryReserve(FilePath, WritingPath, OutError))
				{
					return false;
				}
				if (Options.bWritePartialFile && IFileManager::Get().FileExists(*WritingPath))
				{
					Reservation.Release();
					OutError = FString::Printf(TEXT("a partial recording already exists at '%s'; recover or remove it first"), *WritingPath);
					return false;
				}
				if (!IFileManager::Get().MakeDirectory(*FPaths::GetPath(FilePath), true))
				{
					Reservation.Release();
					OutError = FString::Printf(TEXT("could not create the folder of \"%s\""), *FilePath);
					return false;
				}
				return true;
			}

			virtual bool WantsEncodedAudio() const override
			{
				return true;
			}

			virtual bool BeginAudio(const FAudioStreamInfo& InAudioInfo, FString& OutError) override
			{
#if UE_BUILD_SHIPPING
				if (InAudioInfo.Codec != EAudioCodec::Opus)
				{
					OutError = TEXT("only Opus audio is supported in Shipping builds");
					return false;
				}
#endif
				AudioInfo = InAudioInfo;
				bHasAudio = true;
				return true;
			}

			virtual void OnAudioPacket(const FEncodedAudioPacket& Packet) override
			{
				if (Writer.IsValid())
				{
					Writer->AddSample(AudioTrack, Packet.Data, Packet.PresentationTime - AudioStartOffsetTicks, true);
				}
				else if (!bOpenFailed && AudioBeforeOpen.Num() >= MaxAudioPacketsBeforeOpen)
				{
					bAudioOverflow.store(true);
				}
				else if (!bOpenFailed)
				{
					// The file opens with the first video keyframe, which carries the video codec configuration.
					AudioBeforeOpen.Add(Packet);
				}
			}

			virtual bool WantsKeyframeAt(int64 PresentationTime) override
			{
				// Fragments start on keyframes, so each one decodes and seeks on its own; the first frame is always one.
				return !Writer.IsValid() || Writer->IsFragmentStart(VideoTrack, PresentationTime - VideoStartPresentationTime);
			}

			virtual void OnVideoPacket(const FEncodedVideoPacket& Packet) override
			{
				if (!Writer.IsValid())
				{
					if (bOpenFailed)
					{
						return;
					}
					if (Packet.CodecConfiguration.IsEmpty())
					{
						++PacketsBeforeConfiguration;
						return;
					}
					OpenWriter(Packet);
					if (!Writer.IsValid())
					{
						return;
					}
				}
				Writer->AddSample(VideoTrack, Packet.Data, Packet.Frame.PresentationTime - VideoStartPresentationTime, Packet.Frame.bKeyframe);
			}

			virtual bool Finish(bool bKeepOutput, FString& OutError) override
			{
				ON_SCOPE_EXIT
				{
					if (bKeepOutput && bOutputCreated)
					{
						RetainedFile = MakeShared<FRecordedFile>(bPublished ? FilePath : WritingPath);
					}
					Reservation.Release();
				};
				if (!Writer.IsValid())
				{
					if (!bKeepOutput)
					{
						return true;
					}
					OutError = bOpenFailed ? FString::Printf(TEXT("\"%s\" could not be opened for writing"), *WritingPath)
						: FString(TEXT("no frame was encoded, so no MP4 was written"));
					return false;
				}
				FString Ignored;
				const bool bFinished = Writer->Finish(1.0 / FMath::Max(1, VideoInfo.FrameRate), MuxerFinishTimeoutSeconds, bKeepOutput ? OutError : Ignored);
				{
					FScopeLock Lock(&WriterStateLock);
					bOutputCreated |= Writer->GetSamplesWritten() > 0;
					Writer.Reset();
				}
				if (!bKeepOutput)
				{
					if (bOutputCreated && !IFileManager::Get().Delete(*WritingPath, false, true, true))
					{
						OutError = FString::Printf(TEXT("could not delete '%s'"), *WritingPath);
						return false;
					}
					return true;
				}
				if (WritingPath != FilePath)
				{
					// An unfinished file keeps its .partial name; RecoverPartialMp4 trims it to its last complete fragment.
					if (bFinished && !IFileManager::Get().Move(*FilePath, *WritingPath, true, true))
					{
						OutError = FString::Printf(TEXT("could not rename \"%s\" to \"%s\""), *WritingPath, *FilePath);
						return false;
					}
				}
				bPublished = bFinished;
				if (PacketsBeforeConfiguration > 0)
				{
					UE_LOGF(LogRealtimeRecorder, Warning, "%lld packets arrived before the first codec configuration and were not written to \"%ls\"",
						PacketsBeforeConfiguration, *FilePath);
				}
				if (bFinished && bAudioOverflow.load())
				{
					OutError = TEXT("audio packets were lost before the first video keyframe");
					return false;
				}
				return bFinished;
			}

			virtual FString GetOutputPath() const override
			{
				return FilePath;
			}

			virtual void GetCreatedFiles(TArray<TSharedRef<FRecordedFile>>& OutFiles) const override
			{
				if (RetainedFile.IsValid())
				{
					OutFiles.Add(RetainedFile.ToSharedRef());
				}
			}

			virtual bool HasFailed(FString& OutError) const override
			{
				if (bAudioOverflow.load())
				{
					OutError = TEXT("audio queue filled before the first video keyframe");
					return true;
				}
				TSharedPtr<FRecorderMp4Writer, ESPMode::ThreadSafe> WriterSnapshot;
				{
					FScopeLock Lock(&WriterStateLock);
					if (bOpenFailed)
					{
						OutError = FString::Printf(TEXT("\"%s\" could not be opened for writing"), *WritingPath);
						return true;
					}
					WriterSnapshot = Writer;
				}
				return WriterSnapshot.IsValid() && WriterSnapshot->HasFailed(OutError);
			}

		private:
			void OpenWriter(const FEncodedVideoPacket& FirstPacket)
			{
				IMP4RawMuxer::FTrackSpec Spec;
				Spec.bIsAllKeyframes = false;
				Spec.Timescale = MediaTimescale;
				IMP4RawMuxer::FTrackSpec::FVideo VideoProperties;
				VideoProperties.DisplayWidth = static_cast<uint32>(VideoInfo.Size.X);
				VideoProperties.DisplayHeight = static_cast<uint32>(VideoInfo.Size.Y);
				switch (FirstPacket.Codec)
				{
#if !UE_BUILD_SHIPPING
				case EVideoCodec::H264:
					Spec.SampleEntryFormat = MP4Utilities::MakeBoxAtom('a', 'v', 'c', '1');
					Spec.SampleEntryBoxes.Add(IMP4RawMuxer::WrapDataInBox(MP4Utilities::MakeBoxAtom('a', 'v', 'c', 'C'), FirstPacket.CodecConfiguration));
					VideoProperties.CompressorName = TEXT("RealtimeRecorder H.264");
					break;
#endif
				case EVideoCodec::VP9:
					Spec.SampleEntryFormat = MP4Utilities::MakeBoxAtom('v', 'p', '0', '9');
					// vpcC is a full box, version 1 (VP Codec ISO Media File Format Binding 2.3).
					Spec.SampleEntryBoxes.Add(IMP4RawMuxer::WrapDataInBox(MP4Utilities::MakeBoxAtom('v', 'p', 'c', 'C'), 1, 0, FirstPacket.CodecConfiguration));
					VideoProperties.CompressorName = TEXT("RealtimeRecorder VP9");
					break;
#if UE_BUILD_SHIPPING
				default:
					UE_LOGF(LogRealtimeRecorder, Error, "Unsupported video codec %ls in Shipping build", LexToString(FirstPacket.Codec));
					{
						FScopeLock Lock(&WriterStateLock);
						bOpenFailed = true;
					}
					return;
#endif
				}
				Spec.Properties.Set<IMP4RawMuxer::FTrackSpec::FVideo>(MoveTemp(VideoProperties));
				// No Spec.Name: ffmpeg cannot parse the `udta`/`name` box the muxer writes for it and warns on every open.

				TSharedRef<FRecorderMp4Writer, ESPMode::ThreadSafe> NewWriter = MakeShared<FRecorderMp4Writer, ESPMode::ThreadSafe>();
				VideoTrack = NewWriter->AddTrack(Spec);
				if (bHasAudio)
				{
					AudioTrack = NewWriter->AddTrack(MakeAudioTrackSpec(), static_cast<uint32>(FMath::Max(1, AudioInfo.SamplesPerPacket)));
				}
				if (Options.bWritePartialFile && IFileManager::Get().FileExists(*WritingPath))
				{
					UE_LOGF(LogRealtimeRecorder, Error, "Refusing to overwrite existing partial recording \"%ls\"", *WritingPath);
					FScopeLock Lock(&WriterStateLock);
					bOpenFailed = true;
					return;
				}
				FString Error;
				const bool bExisted = IFileManager::Get().FileExists(*WritingPath);
				if (!NewWriter->Open(WritingPath, Options.FragmentSeconds, Error))
				{
					UE_LOGF(LogRealtimeRecorder, Error, "Could not open \"%ls\": %ls", *WritingPath, *Error);
					FScopeLock Lock(&WriterStateLock);
					bOpenFailed = true;
					return;
				}
				VideoStartPresentationTime = FirstPacket.Frame.PresentationTime;
				AudioStartOffsetTicks = bHasAudio && VideoStartPresentationTime != 0
					? FMath::RoundToInt64(static_cast<double>(VideoStartPresentationTime) * AudioInfo.SampleRate / MediaTimescale)
					: 0;
				{
					FScopeLock Lock(&WriterStateLock);
					Writer = NewWriter;
					bOutputCreated = !bExisted;
				}
				for (const FEncodedAudioPacket& Packet : AudioBeforeOpen)
				{
					Writer->AddSample(AudioTrack, Packet.Data, Packet.PresentationTime - AudioStartOffsetTicks, true);
				}
				AudioBeforeOpen.Empty();
			}

			IMP4RawMuxer::FTrackSpec MakeAudioTrackSpec() const
			{
				IMP4RawMuxer::FTrackSpec Spec;
				Spec.bIsAllKeyframes = true;
				Spec.Timescale = static_cast<uint32>(AudioInfo.SampleRate);
				IMP4RawMuxer::FTrackSpec::FAudio AudioProperties;
				AudioProperties.SamplingRate = static_cast<uint32>(AudioInfo.SampleRate);
				AudioProperties.NumberOfChannels = static_cast<uint16>(AudioInfo.NumChannels);
				Spec.Properties.Set<IMP4RawMuxer::FTrackSpec::FAudio>(AudioProperties);
				if (AudioInfo.Codec == EAudioCodec::Opus)
				{
					// OpusSpecificBox (Encapsulation of Opus in ISO Base Media File Format 4.3.2).
					const uint16 PreSkip = static_cast<uint16>(AudioInfo.PreSkip);
					const uint32 InputRate = static_cast<uint32>(AudioInfo.SampleRate);
					const TArray<uint8> OpusSpecific = {
						0, static_cast<uint8>(AudioInfo.NumChannels),
						static_cast<uint8>(PreSkip >> 8), static_cast<uint8>(PreSkip),
						static_cast<uint8>(InputRate >> 24), static_cast<uint8>(InputRate >> 16), static_cast<uint8>(InputRate >> 8), static_cast<uint8>(InputRate),
						0, 0,	// OutputGain
						0,		// ChannelMappingFamily: mono or stereo
					};
					Spec.SampleEntryFormat = MP4Utilities::MakeBoxAtom('O', 'p', 'u', 's');
					Spec.SampleEntryBoxes.Add(IMP4RawMuxer::WrapDataInBox(MP4Utilities::MakeBoxAtom('d', 'O', 'p', 's'), OpusSpecific));
				}
#if !UE_BUILD_SHIPPING
				else
				{
					// ES_Descriptor with a DecoderConfigDescriptor for AAC (ISO/IEC 14496-1 7.2.6, 14496-14 5.6).
					const TArray<uint8>& Asc = AudioInfo.CodecConfiguration;
					TArray<uint8> DecoderSpecific = { 0x05, static_cast<uint8>(Asc.Num()) };
					DecoderSpecific.Append(Asc);
					TArray<uint8> DecoderConfig = { 0x04, static_cast<uint8>(13 + DecoderSpecific.Num()), 0x40, 0x15, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
					DecoderConfig.Append(DecoderSpecific);
					TArray<uint8> Es = { 0x03, static_cast<uint8>(3 + DecoderConfig.Num() + 3), 0, 0, 0 };
					Es.Append(DecoderConfig);
					Es.Append({ 0x06, 0x01, 0x02 });
					Spec.SampleEntryFormat = MP4Utilities::MakeBoxAtom('m', 'p', '4', 'a');
					Spec.SampleEntryBoxes.Add(IMP4RawMuxer::WrapDataInBox(MP4Utilities::MakeBoxAtom('e', 's', 'd', 's'), 0, 0, Es));
				}
#endif
				return Spec;
			}

			FString FilePath;
			FString WritingPath;
			FOutputReservation Reservation;
			TSharedPtr<FRecordedFile> RetainedFile;
			FMp4SinkOptions Options;
			FVideoStreamInfo VideoInfo;
			mutable FCriticalSection WriterStateLock;
			TSharedPtr<FRecorderMp4Writer, ESPMode::ThreadSafe> Writer;
			int32 VideoTrack = INDEX_NONE;
			int32 AudioTrack = INDEX_NONE;
			bool bHasAudio = false;
			FAudioStreamInfo AudioInfo;
			TArray<FEncodedAudioPacket> AudioBeforeOpen;
			static constexpr int32 MaxAudioPacketsBeforeOpen = 1000;
			int64 PacketsBeforeConfiguration = 0;
			int64 VideoStartPresentationTime = 0;
			int64 AudioStartOffsetTicks = 0;
			std::atomic<bool> bAudioOverflow{ false };
			bool bOpenFailed = false;
			bool bOutputCreated = false;
			bool bPublished = false;
		};
	}

	TSharedRef<ISink, ESPMode::ThreadSafe> MakeMp4Sink(const FString& FilePath, const FMp4SinkOptions& Options)
	{
		return MakeShared<Private::FMp4Sink, ESPMode::ThreadSafe>(FilePath, Options);
	}
}
