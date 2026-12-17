// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AVDevice.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Misc/ScopeExit.h"
#include "PixelCaptureBufferI420.h"
#include "PixelCaptureOutputFrameI420.h"
#include "RealtimeRecorderLog.h"
#include "RecorderVideoEncoder.h"
#include "Video/Encoders/Configs/VideoEncoderConfigVP9.h"
#include "Video/Resources/VideoResourceCPU.h"
#include "Video/VideoEncoder.h"

#if !UE_BUILD_SHIPPING
#include "AVInstance.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "PixelCaptureOutputFrameRHI.h"
#include "RecorderH264.h"
#include "RenderCommandFence.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "Video/Encoders/Configs/VideoEncoderConfigH264.h"
#include "Video/Resources/D3D/VideoResourceD3D.h"
#include "Video/Resources/VideoResourceRHI.h"
#include "Video/Resources/Vulkan/VideoResourceVulkan.h"

#include <atomic>
#endif

namespace UE::RealtimeRecorder
{
	namespace Private
	{
		TAutoConsoleVariable<int32> CVarForceEncoderUnavailable(
			TEXT("RealtimeRecorder.Debug.ForceEncoderUnavailable"),
			0,
			TEXT("1 makes every video encoder fail to open, to test the Unavailable path."));

#if !UE_BUILD_SHIPPING
		TAutoConsoleVariable<int32> CVarForceCpuVideoEncoder(
			TEXT("RealtimeRecorder.ForceCpuVideoEncoder"),
			0,
			TEXT("1 skips hardware H.264 and records VP9 with libvpx on the CPU, as on a machine without a hardware encoder."));

		TAutoConsoleVariable<int32> CVarMaxSharedContextHardwareSessions(
			TEXT("RealtimeRecorder.MaxSharedContextHardwareSessions"),
			0,
			TEXT("Optional recorder cap on concurrent hardware H.264 sessions on non-D3D RHIs. ")
			TEXT("0 leaves session admission to the encoder backend."));

		TAutoConsoleVariable<int32> CVarTreatRHIAsSharedContext(
			TEXT("RealtimeRecorder.Debug.TreatRHIAsSharedContext"),
			0,
			TEXT("1 applies RealtimeRecorder.MaxSharedContextHardwareSessions on D3D too, to test the limit where no Vulkan device is available."));

		/** Hardware sessions open on a shared-context RHI, and how many of them belong to recordings that are stopping. */
		std::atomic<int32> GSharedContextHardwareSessions{ 0 };
		std::atomic<int32> GSharedContextClosingSessions{ 0 };

		/** How long an open waits for a session that is closing (a recording started right after the previous one stopped). */
		constexpr double ClosingSessionWaitSeconds = 2.0;
		/** Above a stop's bounded finish (drain 2 s, join 5 s, teardown 3 s); a session closing longer than this is stuck. */
		constexpr double ClosingSessionMaxAgeSeconds = 15.0;
		/** When a session last began closing (FPlatformTime::Seconds). */
		std::atomic<double> GLastSessionClosingSeconds{ 0.0 };

		/** D3D11/D3D12 encoders get a native device per session; elsewhere AVCodecs routes every session through one context. */
		bool IsSharedContextRHI()
		{
			const ERHIInterfaceType InterfaceType = RHIGetInterfaceType();
			return (InterfaceType != ERHIInterfaceType::D3D11 && InterfaceType != ERHIInterfaceType::D3D12) || CVarTreatRHIAsSharedContext.GetValueOnAnyThread() != 0;
		}

		/** Hardware H.264 through AVCodecs on RHI textures (NVENC, AMF or VideoToolbox, whichever is registered). */
		class FAVCodecsH264Encoder : public IVideoEncoder
		{
		public:
			virtual ~FAVCodecsH264Encoder() override
			{
				Encoder.Reset();
				ReleaseSharedContextSession();
			}

			bool Open(const FVideoEncoderSettings& Settings, FString& OutError)
			{
				if (!FVideoEncoder::IsSupported<FVideoResourceRHI, FVideoEncoderConfigH264>())
				{
					OutError = TEXT("no AVCodecs H.264 encoder for RHI textures is registered; is a codec plugin such as NVCodecs enabled?");
					return false;
				}
				if (IsSharedContextRHI())
				{
					const int32 MaxSessions = CVarMaxSharedContextHardwareSessions.GetValueOnAnyThread();
					const double WaitStart = FPlatformTime::Seconds();
					bool bGotSession = false;
					for (;;)
					{
						// Counted even without a limit, so a limit set later at runtime still sees the sessions already open.
						if (GSharedContextHardwareSessions.fetch_add(1) < MaxSessions || MaxSessions <= 0)
						{
							bGotSession = true;
							break;
						}
						GSharedContextHardwareSessions.fetch_sub(1);
						// Only a session being torn down is worth waiting for (one still recording would not free up), and only one
						// that began closing recently: a teardown stuck past the stop's own bounds will not free it either.
						const double LastClosingSeconds = GLastSessionClosingSeconds.load();
						const bool bRecentlyClosing = GSharedContextClosingSessions.load() > 0 && FPlatformTime::Seconds() - LastClosingSeconds < ClosingSessionMaxAgeSeconds;
						if (!bRecentlyClosing || FPlatformTime::Seconds() - WaitStart > ClosingSessionWaitSeconds)
						{
							break;
						}
						FPlatformProcess::SleepNoStats(0.002f);
					}
					if (!bGotSession)
					{
						OutError = FString::Printf(TEXT("Hardware H.264 session cap (%d) reached on the %s RHI (RealtimeRecorder.MaxSharedContextHardwareSessions)"),
							MaxSessions, GDynamicRHI != nullptr ? GDynamicRHI->GetName() : TEXT("current"));
						return false;
					}
					bHoldsSharedContextSession = true;
				}

				FVideoEncoderConfigH264 Config(EAVPreset::Default);
				Config.Width = Settings.Size.X;
				Config.Height = Settings.Size.Y;
				Config.TargetFramerate = Settings.FrameRate;
				Config.TargetBitrate = Settings.BitrateKbps * 1000;
				Config.MaxBitrate = Settings.BitrateKbps * 1500;
				Config.RateControlMode = ERateControlMode::VBR;
				Config.MultipassMode = EMultipassMode::Quarter;
				Config.KeyframeInterval = Settings.KeyframeInterval;
				Config.Profile = EH264Profile::High;
				Config.RepeatSPSPPS = true;

				// The Default preset maps to low-latency tuning without B-frames, which the synchronous encode below needs.
				Encoder = FVideoEncoder::Create<FVideoResourceRHI>(FAVDevice::GetHardwareDevice(), Config);
				if (!Encoder.IsValid() || !Encoder->IsOpen())
				{
					Encoder.Reset();
					ReleaseSharedContextSession();
					OutError = FString::Printf(TEXT("no hardware H.264 encoder could open at %dx%d"), Settings.Size.X, Settings.Size.Y);
					return false;
				}
				if (!Probe(Settings.Size, OutError))
				{
					Encoder.Reset();
					ReleaseSharedContextSession();
					return false;
				}
				BackendName = Encoder->GetBackendName();
				return true;
			}

			virtual EEncoderInput GetInput() const override
			{
				return EEncoderInput::RHITexture;
			}

			virtual EVideoCodec GetCodec() const override
			{
				return EVideoCodec::H264;
			}

			virtual FString GetBackendName() const override
			{
				return BackendName;
			}

			virtual bool Encode(const IPixelCaptureOutputFrame& Frame, const FFrameRecord& FrameRecord, bool bForceKeyframe,
				TArray<FEncodedVideoPacket>& OutPackets, FString& OutError) override
			{
				const FTextureRHIRef Texture = static_cast<const FPixelCaptureOutputFrameRHI&>(Frame).GetFrameTexture();
				if (!Texture.IsValid())
				{
					OutError = TEXT("the captured frame has no texture");
					return false;
				}
				const TSharedPtr<FVideoResourceRHI> Resource = MakeShared<FVideoResourceRHI>(Encoder->GetDevice().ToSharedRef(), FVideoResourceRHI::FRawData{ Texture, nullptr, 0 });
				const bool bRequestKeyframe = bForceKeyframe || bNeedInitialKeyframe;
				FAVResult Result = Encoder->SendFrame(Resource, static_cast<uint32>(FrameRecord.FrameIndex), bRequestKeyframe);
				if (Result.IsNotSuccess())
				{
					Result.Handle();
					OutError = Result.ToString();
					return false;
				}
				bNeedInitialKeyframe = false;
				SubmittedRecords.Add(FrameRecord);
				DrainPackets(FrameRecord, OutPackets);
				return true;
			}

			virtual bool Flush(TArray<FEncodedVideoPacket>& OutPackets, FString& OutError) override
			{
				if (!Encoder.IsValid() || SubmittedRecords.IsEmpty())
				{
					return true;
				}
				// Only Metal/VideoToolbox encodes asynchronously and accepts a null resource to flush; D3D/Vulkan backends
				// emit synchronously per SendFrame and dereference Resource without a null check.
				if (RHIGetInterfaceType() == ERHIInterfaceType::Metal)
				{
					FAVResult Result = Encoder->SendFrame(nullptr, 0, false);
					const bool bFlushFailed = Result.IsNotSuccess();
					if (bFlushFailed)
					{
						Result.Handle();
						OutError = Result.ToString();
					}
					const FFrameRecord FallbackRecord = SubmittedRecords.Last();
					DrainPackets(FallbackRecord, OutPackets);
					if (bFlushFailed)
					{
						SubmittedRecords.Reset();
						return false;
					}
				}
				SubmittedRecords.Reset();
				return true;
			}

		private:
			void DrainPackets(const FFrameRecord& FallbackRecord, TArray<FEncodedVideoPacket>& OutPackets)
			{
				FVideoPacket Packet;
				for (;;)
				{
					FAVResult ReceiveResult = Encoder->ReceivePacket(Packet);
					if (ReceiveResult.IsNotSuccess())
					{
						ReceiveResult.Handle();
						break;
					}
					FFrameRecord MatchedRecord = FallbackRecord;
					const int32 MatchIndex = SubmittedRecords.IndexOfByPredicate(
						[Timestamp = Packet.Timestamp](const FFrameRecord& Record)
						{
							return static_cast<uint32>(Record.FrameIndex) == Timestamp;
						});
					if (MatchIndex != INDEX_NONE)
					{
						MatchedRecord = SubmittedRecords[MatchIndex];
						SubmittedRecords.RemoveAt(MatchIndex);
					}
					else if (!SubmittedRecords.IsEmpty())
					{
						MatchedRecord = SubmittedRecords[0];
						SubmittedRecords.RemoveAt(0);
					}
					H264::FAccessUnit AccessUnit = H264::ConvertAnnexBToSample(Packet.GetData());
					FEncodedVideoPacket& Out = OutPackets.AddDefaulted_GetRef();
					Out.Codec = EVideoCodec::H264;
					Out.Frame = MatchedRecord;
					Out.Frame.bKeyframe = Packet.bIsKeyframe || AccessUnit.bHasIdrSlice;
					if (!AccessUnit.Sps.IsEmpty() && !AccessUnit.Pps.IsEmpty() && (AccessUnit.Sps != LastSps || AccessUnit.Pps != LastPps))
					{
						Out.CodecConfiguration = H264::MakeAvcDecoderConfigurationRecord(AccessUnit.Sps, AccessUnit.Pps);
						LastSps = AccessUnit.Sps;
						LastPps = AccessUnit.Pps;
						ProbeCodecConfiguration.Reset();
					}
					else if (!ProbeCodecConfiguration.IsEmpty() && Out.Frame.bKeyframe)
					{
						Out.CodecConfiguration = MoveTemp(ProbeCodecConfiguration);
					}
					Out.Data = MoveTemp(AccessUnit.Sample);
				}
			}
			/**
			 * Hardware encoders create their session lazily on the first frame, so one throwaway frame is encoded here: a
			 * GPU without a free encoder session fails now, while the caller can still be told so, not on the first frame.
			 */
			bool Probe(FIntPoint Size, FString& OutError)
			{
				FAVResult ProbeResult = EAVResult::Success;
				ENQUEUE_RENDER_COMMAND(RealtimeRecorderProbeEncoder)(
					[this, Size, &ProbeResult](FRHICommandListImmediate& RHICmdList)
					{
						const TSharedRef<FAVDevice> Device = Encoder->GetDevice().ToSharedRef();
						const FVideoDescriptor Descriptor(EVideoFormat::BGRA, Size.X, Size.Y);
						const ERHIInterfaceType InterfaceType = RHIGetInterfaceType();
						// NVENC rejects the default sRGB pool texture (and, on D3D12, its render-target-only flags).
						const TSharedPtr<FVideoResourceRHI> Resource = InterfaceType == ERHIInterfaceType::D3D11 || InterfaceType == ERHIInterfaceType::D3D12
							? FVideoResourceRHI::Create(Device, Descriptor, ETextureCreateFlags::ShaderResource, false)
							: FVideoResourceRHI::Create(Device, Descriptor);
						if (!Resource.IsValid())
						{
							ProbeResult = FAVResult(EAVResult::ErrorCreating, TEXT("could not create a probe texture"));
							return;
						}
						// Initialize the probe texture with deterministic zeroed pixels before encoding (unwritten D3D12 textures can hang the GPU),
						// then put it in the state captured frames arrive in (CopyDest, after PixelCapture's copy) before the encoder reads it.
						TArray64<uint8> ZeroPixels;
						ZeroPixels.SetNumZeroed(static_cast<int64>(Size.X) * static_cast<int64>(Size.Y) * 4);
						RHICmdList.UpdateTexture2D(Resource->GetRaw().Texture, 0, FUpdateTextureRegion2D(0, 0, 0, 0, Size.X, Size.Y), static_cast<uint32>(Size.X) * 4, ZeroPixels.GetData());
						RHICmdList.Transition(FRHITransitionInfo(Resource->GetRaw().Texture, ERHIAccess::Unknown, ERHIAccess::CopyDest));
						// The encoder reads outside the RHI. Submit the upload before waiting, even when no present follows.
						const FGPUFenceRHIRef UploadFence = RHICreateGPUFence(TEXT("RealtimeRecorderProbeUpload"));
						if (!UploadFence.IsValid())
						{
							ProbeResult = FAVResult(EAVResult::ErrorCreating, TEXT("could not create the probe upload fence"));
							return;
						}
						RHICmdList.WriteGPUFence(UploadFence);
						RHICmdList.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::SubmitToGPU);
						UploadFence->Wait(RHICmdList, RHICmdList.GetGPUMask());
						ProbeResult = Encoder->SendFrame(Resource, 0, true);
						if (ProbeResult.IsSuccess() && InterfaceType == ERHIInterfaceType::Metal)
						{
							// Flush synchronously on Metal/VideoToolbox so the probe packet is delivered before real frames start.
							FAVResult FlushResult = Encoder->SendFrame(nullptr, 0, false);
							if (FlushResult.IsNotSuccess())
							{
								ProbeResult = MoveTemp(FlushResult);
								return;
							}
						}
						FVideoPacket Discarded;
						for (;;)
						{
							FAVResult ReceiveResult = Encoder->ReceivePacket(Discarded);
							if (ReceiveResult.IsNotSuccess())
							{
								ReceiveResult.Handle();
								break;
							}
							H264::FAccessUnit AccessUnit = H264::ConvertAnnexBToSample(Discarded.GetData());
							if (!AccessUnit.Sps.IsEmpty() && !AccessUnit.Pps.IsEmpty())
							{
								ProbeCodecConfiguration = H264::MakeAvcDecoderConfigurationRecord(AccessUnit.Sps, AccessUnit.Pps);
								LastSps = MoveTemp(AccessUnit.Sps);
								LastPps = MoveTemp(AccessUnit.Pps);
							}
						}
					});
				// Keep the probe result alive through every render-command exit, including failed opens.
				FRenderCommandFence ProbeComplete;
				ProbeComplete.BeginFence(FRenderCommandFence::ESyncDepth::RenderThread);
				ProbeComplete.Wait();
				if (ProbeResult.IsNotSuccess())
				{
					ProbeResult.Handle();
					OutError = FString::Printf(TEXT("the hardware H.264 encoder could not start a session (%s); the GPU may have no free encoder session"), *ProbeResult.ToString());
					return false;
				}
				return true;
			}

			virtual void BeginClosing() override
			{
				if (bHoldsSharedContextSession && !bClosing)
				{
					bClosing = true;
					GLastSessionClosingSeconds.store(FPlatformTime::Seconds());
					GSharedContextClosingSessions.fetch_add(1);
				}
			}

			void ReleaseSharedContextSession()
			{
				if (bHoldsSharedContextSession)
				{
					bHoldsSharedContextSession = false;
					GSharedContextHardwareSessions.fetch_sub(1);
				}
				if (bClosing)
				{
					bClosing = false;
					GSharedContextClosingSessions.fetch_sub(1);
				}
			}

			TSharedPtr<TVideoEncoder<FVideoResourceRHI>> Encoder;
			FString BackendName;
			TArray<uint8> LastSps;
			TArray<uint8> LastPps;
			TArray<uint8> ProbeCodecConfiguration;
			TArray<FFrameRecord> SubmittedRecords;
			/** Counted in GSharedContextHardwareSessions until the session is torn down; a teardown that never returns keeps it. */
			bool bHoldsSharedContextSession = false;
			/** BeginClosing ran: counted in GSharedContextClosingSessions until the session is released. */
			bool bClosing = false;
			/** Ensures the first real frame after the startup probe is always an independently decodable keyframe. */
			bool bNeedInitialKeyframe = true;
		};
#endif // !UE_BUILD_SHIPPING

		/** VP9 through AVCodecs' libvpx on the CPU, from I420 read back from the GPU; the fallback without a hardware encoder. */
		class FAVCodecsVP9Encoder : public IVideoEncoder
		{
		public:
			bool Open(const FVideoEncoderSettings& Settings, FString& OutError)
			{
				if (!FVideoEncoder::IsSupported<FVideoResourceCPU, FVideoEncoderConfigVP9>())
				{
					OutError = TEXT("no AVCodecs VP9 encoder is registered; is the LibVpxCodecs plugin enabled?");
					return false;
				}
				FVideoEncoderConfigVP9 Config(EAVPreset::Default);
				Config.Width = Settings.Size.X;
				Config.Height = Settings.Size.Y;
				Config.TargetFramerate = Settings.FrameRate;
				// FVideoBitrateAllocatorSVC multiplies Config.MaxBitrate and FSpatialLayer bitrates by 1000 (expecting kbps),
				// whereas VideoEncoderLibVpxVP9 passes Config.MinBitrate directly as TotalBitrateBps to InitAllocator.Allocate
				// (and Config.Bitrates[si][ti] is also in bps).
				const int32 MaxBitrateKbps = Settings.BitrateKbps + Settings.BitrateKbps / 2;
				const int32 TargetBitrateBps = static_cast<int32>(FMath::Min<int64>(static_cast<int64>(Settings.BitrateKbps) * 1000, MAX_int32));
				Config.TargetBitrate = Settings.BitrateKbps;
				Config.MaxBitrate = MaxBitrateKbps;
				Config.MinBitrate = TargetBitrateBps;
				Config.KeyframeInterval = Settings.KeyframeInterval;
				Config.NumberOfCores = FMath::Clamp(FPlatformMisc::NumberOfCores(), 1, 8);
				// libvpx encodes only active spatial layers, and FSpatialLayer defaults to inactive.
				Config.ScalabilityMode = EScalabilityMode::L1T1;
				Config.NumberOfSpatialLayers = 1;
				Config.NumberOfTemporalLayers = 1;
				FSpatialLayer& Layer = Config.SpatialLayers[0];
				Layer.Width = Settings.Size.X;
				Layer.Height = Settings.Size.Y;
				Layer.Framerate = Settings.FrameRate;
				Layer.NumberOfTemporalLayers = 1;
				Layer.TargetBitrate = Settings.BitrateKbps;
				Layer.MaxBitrate = MaxBitrateKbps;
				Layer.MinBitrate = Settings.BitrateKbps;
				Layer.bActive = true;
				Config.Bitrates[0][0] = static_cast<uint32>(Settings.BitrateKbps) * 1000u;
				Encoder = FVideoEncoder::Create<FVideoResourceCPU>(FAVDevice::GetHardwareDevice(), Config);
				if (!Encoder.IsValid() || !Encoder->IsOpen())
				{
					Encoder.Reset();
					OutError = FString::Printf(TEXT("the libvpx VP9 encoder could not open at %dx%d"), Settings.Size.X, Settings.Size.Y);
					return false;
				}
				FAVResult ConfigResult = Encoder->ApplyConfig();
				if (ConfigResult.IsNotSuccess())
				{
					ConfigResult.Handle();
					OutError = FString::Printf(TEXT("libvpx VP9 configuration failed (%s)"), *ConfigResult.ToString());
					Encoder.Reset();
					return false;
				}
				Size = Settings.Size;
				FrameRate = Settings.FrameRate;
				BackendName = Encoder->GetBackendName();
				return true;
			}

			virtual EEncoderInput GetInput() const override
			{
				return EEncoderInput::CpuI420;
			}

			virtual EVideoCodec GetCodec() const override
			{
				return EVideoCodec::VP9;
			}

			virtual FString GetBackendName() const override
			{
				return BackendName;
			}

			virtual bool Encode(const IPixelCaptureOutputFrame& Frame, const FFrameRecord& FrameRecord, bool bForceKeyframe,
				TArray<FEncodedVideoPacket>& OutPackets, FString& OutError) override
			{
				const TSharedPtr<FPixelCaptureBufferI420> I420 = static_cast<const FPixelCaptureOutputFrameI420&>(Frame).GetI420Buffer();
				if (!I420.IsValid())
				{
					OutError = TEXT("the captured frame has no I420 buffer");
					return false;
				}
				// libvpx reads tightly packed planes; PixelCapture's buffer is laid out that way, but it is reused, so copy it.
				const int64 NumBytes = I420->GetSize();
				TSharedPtr<uint8> Copy(new uint8[NumBytes], [](uint8* Pointer) { delete[] Pointer; });
				FMemory::Memcpy(Copy.Get(), I420->GetData(), NumBytes);
				const TSharedPtr<FVideoResourceCPU> Resource = MakeShared<FVideoResourceCPU>(Encoder->GetDevice().ToSharedRef(), Copy,
					FAVLayout(I420->GetStrideY(), 0, NumBytes), FVideoDescriptor(EVideoFormat::YUV420, I420->GetWidth(), I420->GetHeight()));
				FAVResult Result = Encoder->SendFrame(Resource, static_cast<uint32>(FrameRecord.FrameIndex), bForceKeyframe);
				if (Result.IsNotSuccess())
				{
					Result.Handle();
					OutError = Result.ToString();
					return false;
				}
				FVideoPacket Packet;
				for (;;)
				{
					FAVResult ReceiveResult = Encoder->ReceivePacket(Packet);
					if (ReceiveResult.IsNotSuccess())
					{
						ReceiveResult.Handle();
						break;
					}
					FEncodedVideoPacket& Out = OutPackets.AddDefaulted_GetRef();
					Out.Codec = EVideoCodec::VP9;
					Out.Frame = FrameRecord;
					Out.Frame.bKeyframe = Packet.bIsKeyframe;
					Out.Data = TArray<uint8>(Packet.DataPtr.Get(), static_cast<int32>(Packet.DataSize));
					if (!bSentConfiguration)
					{
						Out.CodecConfiguration = MakeVpcConfiguration();
						bSentConfiguration = true;
					}
				}
				return true;
			}

		private:
			TArray<uint8> MakeVpcConfiguration() const
			{
				// VPCodecConfigurationRecord (VP Codec ISO Media File Format Binding 2.2), after the full box header.
				const int64 Pixels = static_cast<int64>(Size.X) * Size.Y;
				const int64 SamplesPerSecond = Pixels * FrameRate;
				const int32 MaxDim = FMath::Max(Size.X, Size.Y);
				uint8 Level = 60;
				if (SamplesPerSecond <= 36864000 && Pixels <= 921600 && MaxDim <= 5120)
				{
					Level = 31;
				}
				else if (SamplesPerSecond <= 83558400 && Pixels <= 2228224 && MaxDim <= 8192)
				{
					Level = 40;
				}
				else if (SamplesPerSecond <= 160432128 && Pixels <= 2228224 && MaxDim <= 8192)
				{
					Level = 41;
				}
				else if (SamplesPerSecond <= 311951360 && Pixels <= 8912896 && MaxDim <= 16384)
				{
					Level = 50;
				}
				else if (SamplesPerSecond <= 588251136 && Pixels <= 8912896 && MaxDim <= 16384)
				{
					Level = 51;
				}
				else if (SamplesPerSecond <= 1176502272 && Pixels <= 8912896 && MaxDim <= 16384)
				{
					Level = 52;
				}
				return {
					0,				// profile 0: 8-bit 4:2:0
					Level,
					(8 << 4) | (1 << 1) | 0,	// bitDepth 8, chromaSubsampling 4:2:0 colocated, limited range
					1, 1, 6,		// BT.709 primaries and transfer, BT.601 matrix (matching libyuv::ARGBToI420)
					0, 0,			// no codec initialization data
				};
			}

			TSharedPtr<TVideoEncoder<FVideoResourceCPU>> Encoder;
			FIntPoint Size = FIntPoint::ZeroValue;
			int32 FrameRate = 30;
			FString BackendName;
			bool bSentConfiguration = false;
		};
	}

	bool HasHardwareH264Encoder()
	{
#if UE_BUILD_SHIPPING
		return false;
#else
		if (GDynamicRHI == nullptr)
		{
			return false;
		}
		const TSharedRef<FAVDevice> Device = FAVDevice::GetHardwareDevice();
		const TSharedRef<FAVInstance> Instance = MakeShared<FAVInstance>();
		FVideoEncoderConfigH264 Config(EAVPreset::Default);
		Config.Width = 1280;
		Config.Height = 720;
		Instance->Set(Config);
		// The platform resources TVideoEncoderRHI creates its child for, per RHI.
		switch (GDynamicRHI->GetInterfaceType())
		{
#if AVCODECS_USE_D3D
		case ERHIInterfaceType::D3D11:
			return FVideoEncoder::IsSupported<FVideoResourceD3D11, FVideoEncoderConfigH264>(Device, Instance);
		case ERHIInterfaceType::D3D12:
			return FVideoEncoder::IsSupported<FVideoResourceD3D12, FVideoEncoderConfigH264>(Device, Instance);
#endif
#if AVCODECS_USE_VULKAN
		case ERHIInterfaceType::Vulkan:
			return FVideoEncoder::IsSupported<FVideoResourceVulkan, FVideoEncoderConfigH264>(Device, Instance);
#endif
		default:
			// Metal's resource header needs Objective-C++; VideoToolbox is the only encoder registered there.
			return FVideoEncoder::IsSupported<FVideoResourceRHI, FVideoEncoderConfigH264>();
		}
#endif // UE_BUILD_SHIPPING
	}

	TSharedPtr<IVideoEncoder, ESPMode::ThreadSafe> CreateVideoEncoder(const FVideoEncoderSettings& Settings, FString& OutError, EVideoEncoderOpenFailure* OutFailure)
	{
		EVideoEncoderOpenFailure Failure = EVideoEncoderOpenFailure::Other;
		ON_SCOPE_EXIT
		{
			if (OutFailure != nullptr)
			{
				*OutFailure = Failure;
			}
		};
		if (Settings.Size.X < 2 || Settings.Size.Y < 2)
		{
			OutError = FString::Printf(TEXT("cannot encode %dx%d frames"), Settings.Size.X, Settings.Size.Y);
			return nullptr;
		}
		if (Private::CVarForceEncoderUnavailable.GetValueOnGameThread() != 0)
		{
			OutError = TEXT("every encoder is disabled by RealtimeRecorder.Debug.ForceEncoderUnavailable");
			return nullptr;
		}

#if UE_BUILD_SHIPPING
		if (Settings.Codec == EVideoCodec::H264)
		{
			Failure = EVideoEncoderOpenFailure::NoHardwareH264;
			OutError = TEXT("H.264 encoding is disabled in Shipping builds; request VP9 instead");
			return nullptr;
		}
#else
		// H.264 means hardware H.264: a missing encoder or an exhausted session pool is the caller's to handle (it can ask
		// for VP9), not something to hide behind a CPU encoder that may not keep up.
		if (Settings.Codec == EVideoCodec::H264 && Private::CVarForceCpuVideoEncoder.GetValueOnGameThread() == 0)
		{
			TSharedRef<Private::FAVCodecsH264Encoder, ESPMode::ThreadSafe> Encoder = MakeShared<Private::FAVCodecsH264Encoder, ESPMode::ThreadSafe>();
			FString H264Error;
			if (Encoder->Open(Settings, H264Error))
			{
				Failure = EVideoEncoderOpenFailure::None;
				return Encoder;
			}
			Failure = EVideoEncoderOpenFailure::NoHardwareH264;
			OutError = FString::Printf(TEXT("no hardware H.264 encoder could open (%s); request VP9 to encode on the CPU"), *H264Error);
			return nullptr;
		}
#endif // UE_BUILD_SHIPPING

		TSharedRef<Private::FAVCodecsVP9Encoder, ESPMode::ThreadSafe> Encoder = MakeShared<Private::FAVCodecsVP9Encoder, ESPMode::ThreadSafe>();
		if (Encoder->Open(Settings, OutError))
		{
			Failure = EVideoEncoderOpenFailure::None;
			return Encoder;
		}
		return nullptr;
	}
}
