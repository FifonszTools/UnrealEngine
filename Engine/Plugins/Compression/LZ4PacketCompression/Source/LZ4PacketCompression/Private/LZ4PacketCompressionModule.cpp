// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "PacketCompressionLZ4.h"
#include "Templates/SharedPointer.h"

/** Registers the LZ4 packet codecs and owns their shared resources. */
class FLZ4PacketCompressionModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		Resources = UE::Net::LZ4PacketCodec::MakeCodecResources();
		UE::Net::LZ4PacketCodec::RegisterLZ4PacketCodecs(Resources.ToSharedRef());
	}

	virtual void ShutdownModule() override
	{
		UE::Net::LZ4PacketCodec::UnregisterLZ4PacketCodecs();
		Resources.Reset();
	}

	/** Existing connections can still run codec code after unregistration. */
	virtual bool SupportsDynamicReloading() override
	{
		return false;
	}

private:
	TSharedPtr<UE::Net::LZ4PacketCodec::Private::FCodecResources, ESPMode::ThreadSafe> Resources;
};

IMPLEMENT_MODULE(FLZ4PacketCompressionModule, LZ4PacketCompression)
