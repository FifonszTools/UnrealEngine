// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_SERVER && WITH_ENGINE

#include "ElectraTextureSampleYUVAPlanes.h"
#include "IElectraTextureSample.h"
#include "IMediaTextureSampleConverter.h"
#include "Templates/SharedPointer.h"

namespace UE::ElectraTextureSampleConverterTests
{
	/** Smallest concrete sample: only the pure virtual accessors, so the converter decisions come from IElectraTextureSampleBase. */
	class FConverterTestTextureSample : public IElectraTextureSampleBase
	{
	public:
		virtual const void* GetBuffer() override
		{
			return nullptr;
		}

		virtual uint32 GetStride() const override
		{
			return 0;
		}

		virtual EMediaTextureSampleFormat GetFormat() const override
		{
			return EMediaTextureSampleFormat::Undefined;
		}

		virtual FRHITexture* GetTexture() const override
		{
			return nullptr;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTextureSampleConverterOnlyForYUVAPlanesTest, "Media.Samples.Contract.ElectraTexture.ConverterOnlyForYUVAPlaneSamples",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FElectraTextureSampleConverterOnlyForYUVAPlanesTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraTextureSampleConverterTests;

	const uint32 DefaultFlags = static_cast<uint32>(IMediaTextureSampleConverter::ConverterInfoFlags_Default);
	const uint32 WillCreateOutputFlags = static_cast<uint32>(IMediaTextureSampleConverter::ConverterInfoFlags_WillCreateOutputTexture);

	// A sample without YUVA planes is converted by the regular media texture path: it offers no converter
	// and its converter flags are the interface defaults.
	{
		FConverterTestTextureSample Sample;
		const IMediaTextureSampleConverter& AsConverter = Sample;

		TestNull(TEXT("A sample without YUVA planes offers no converter"), Sample.GetMediaTextureSampleConverter());
		TestEqual(TEXT("A sample without YUVA planes reports the default converter flags"), AsConverter.GetConverterInfoFlags(), DefaultFlags);
	}

	// A sample with YUVA planes converts itself and creates the output texture on its own.
	{
		FConverterTestTextureSample Sample;
		FElectraTextureSampleYUVAPlaneDesc PlaneDesc;
		PlaneDesc.Planes[0].BitDepth = 8;
		Sample.SetYUVAPlaneDesc(MakeShared<IElectraTextureSampleBase::FYUVASourcePlaneTextures, ESPMode::ThreadSafe>(), PlaneDesc);
		const IMediaTextureSampleConverter& AsConverter = Sample;

		const IMediaTextureSampleConverter* Converter = Sample.GetMediaTextureSampleConverter();
		TestTrue(TEXT("A sample with YUVA planes is its own converter"), Converter == &AsConverter);
		TestEqual(TEXT("A sample with YUVA planes reports only that it creates the output texture"), AsConverter.GetConverterInfoFlags(), WillCreateOutputFlags);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && !UE_SERVER && WITH_ENGINE
