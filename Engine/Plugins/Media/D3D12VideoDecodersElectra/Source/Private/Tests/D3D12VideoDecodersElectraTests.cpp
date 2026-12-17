// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "CodecTypeFormat.h"
#include "Features/IModularFeatures.h"
#include "HAL/IConsoleManager.h"
#include "IElectraCodecFactory.h"
#include "IElectraCodecFactoryModule.h"
#include "IElectraCodecRegistry.h"
#include "Modules/ModuleManager.h"
#include "RHI.h"
#include "VideoDecoder_D3D12_Common.h"

namespace D3D12VideoDecodersElectraTests
{
constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

bool IsD3D12Rhi()
{
	return GDynamicRHI != nullptr && RHIGetInterfaceType() == ERHIInterfaceType::D3D12;
}

TArray<FString> GetProviderNames()
{
	TArray<FString> Names;
	IModularFeatures::FScopedLockModularFeatureList ScopedLock;
	TArray<IElectraCodecModularFeature*> Features = IModularFeatures::Get().GetModularFeatureImplementations<IElectraCodecModularFeature>(IElectraCodecFactoryModule::GetModularFeatureName());
	for (IElectraCodecModularFeature* Feature : Features)
	{
		TArray<TWeakPtr<IElectraCodecFactory, ESPMode::ThreadSafe>> Factories;
		Feature->GetListOfFactories(Factories);
		for (const TWeakPtr<IElectraCodecFactory, ESPMode::ThreadSafe>& WeakFactory : Factories)
		{
			if (TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = WeakFactory.Pin())
			{
				Names.Add(Factory->GetProviderInformation().GetName());
			}
		}
	}
	return Names;
}
}

using namespace D3D12VideoDecodersElectraTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FD3D12DecoderRegistrationTest, "Media.ElectraCodecs.Contract.D3D12Decoder.FactoryOnlyWithVideoCapableD3D12Device", D3D12VideoDecodersElectraTests::TestFlags)
bool FD3D12DecoderRegistrationTest::RunTest(const FString& Parameters)
{
	TestTrue(TEXT("Module is loaded"), FModuleManager::Get().IsModuleLoaded(TEXT("D3D12VideoDecodersElectra")));
	TestTrue(TEXT("Codec factory module is loaded by the plugin"), FModuleManager::Get().IsModuleLoaded(TEXT("ElectraCodecFactory")));
	const bool bHasFactory = GetProviderNames().Contains(TEXT("D3D12 Video"));
	if (!IsD3D12Rhi())
	{
		TestFalse(TEXT("Without a D3D12 RHI no D3D12 factory is registered"), bHasFactory);
	}
	else
	{
		ElectraVideoDecodersD3D12Video::FCodecFormatHelper Helper;
		TestTrue(TEXT("A factory is registered exactly when the RHI device can decode a supported format"), bHasFactory == (Helper.FindSupportedFormats(nullptr) != 0));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FD3D12DecoderFormatHelperTest, "Media.ElectraCodecs.Contract.D3D12Decoder.FormatHelperFindsNothingWithoutDevice", D3D12VideoDecodersElectraTests::TestFlags)
bool FD3D12DecoderFormatHelperTest::RunTest(const FString& Parameters)
{
	using namespace ElectraVideoDecodersD3D12Video;
	if (IsD3D12Rhi())
	{
		AddInfo(TEXT("A D3D12 RHI is active; this test covers the no-device case only."));
		return true;
	}
	FCodecFormatHelper Helper;
	TestEqual(TEXT("No supported formats without a D3D12 device"), Helper.FindSupportedFormats(nullptr), 0);
	TestFalse(TEXT("No video device is kept"), Helper.GetVideoDevice().IsValid());
	TestNull(TEXT("No 8 bit H.264 format"), Helper.HaveFormat(FCodecFormatHelper::ECodecType::H264, 8));
	TestNull(TEXT("No 8 bit H.265 format"), Helper.HaveFormat(FCodecFormatHelper::ECodecType::H265, 8));
	TestNull(TEXT("No 10 bit H.265 format"), Helper.HaveFormat(FCodecFormatHelper::ECodecType::H265, 10));
	TestNull(TEXT("No VP9 format"), Helper.HaveFormat(FCodecFormatHelper::ECodecType::VP9, 8));
	TestEqual(TEXT("Searching again still finds nothing"), Helper.FindSupportedFormats(nullptr), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FD3D12DecoderConsoleVariablesTest, "Media.ElectraCodecs.Contract.D3D12Decoder.ConsoleVariablesMatchPlatformDefaults", D3D12VideoDecodersElectraTests::TestFlags)
bool FD3D12DecoderConsoleVariablesTest::RunTest(const FString& Parameters)
{
	IConsoleVariable* Disable = IConsoleManager::Get().FindConsoleVariable(TEXT("ElectraDecoders.bDisableD3D12Video"));
	IConsoleVariable* DoNotUse = IConsoleManager::Get().FindConsoleVariable(TEXT("ElectraDecoders.bDoNotUseD3D12Video"));
	IConsoleVariable* AddRef = IConsoleManager::Get().FindConsoleVariable(TEXT("ElectraDecoders.D3D12Video.AddRefD3DDevice"));
	if (Disable == nullptr || DoNotUse == nullptr || AddRef == nullptr)
	{
		AddError(TEXT("Not all decoder console variables are registered"));
		return false;
	}
	TestTrue(TEXT("Disable switch follows the platform build setting"), Disable->GetBool() == (ELECTRA_DECODERS_D3D12VIDEO_DISABLED_ON_PLATFORM != 0));
	TestTrue(TEXT("Do-not-use switch follows the platform build setting"), DoNotUse->GetBool() == (ELECTRA_DECODERS_D3D12VIDEO_IGNORED_ON_PLATFORM != 0));
	TestTrue(TEXT("Device reference is added by default"), AddRef->GetBool());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FD3D12DecoderPlatformCapsTest, "Media.ElectraCodecs.Contract.D3D12Decoder.WindowsPlatformCapabilityCheckAccepts", D3D12VideoDecodersElectraTests::TestFlags)
bool FD3D12DecoderPlatformCapsTest::RunTest(const FString& Parameters)
{
	D3D12_FEATURE_DATA_VIDEO_DECODE_SUPPORT Support {};
	Support.Width = 1920;
	Support.Height = 1080;
	Electra::FCodecTypeFormat Format;
	Format.Type = Electra::FCodecTypeFormat::EType::Video;
	Format.RFC6381 = TEXT("avc1.64002a");
	Format.Properties.Set<Electra::FCodecTypeFormat::FVideo>(Electra::FCodecTypeFormat::FVideo());
	TestTrue(TEXT("Windows adds no restriction of its own"), ElectraVideoDecodersD3D12Video::FD3D12VideoDecoder::CheckPlatformDecodeCapabilities(Support, Format, TMap<FString, FVariant>()));
	TestEqual(TEXT("The check leaves the support data alone"), (int32)Support.Width, 1920);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
