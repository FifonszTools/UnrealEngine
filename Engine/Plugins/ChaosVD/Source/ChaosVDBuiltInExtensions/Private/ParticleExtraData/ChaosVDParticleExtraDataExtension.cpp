// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ParticleExtraData/ChaosVDParticleExtraDataExtension.h"

#include "ChaosVisualDebugger/ChaosVDTracedStruct.h"
#include "Serialization/MemoryReader.h"
#include "Trace/DataProcessors/ChaosVDParticleExtraDataProcessor.h"
#include "Trace/ChaosVDTraceProvider.h"

/** Loads the descriptions of traced structs, which CVD uses to read structs that changed since a recording, or that it doesn't have. */
class FChaosVDTracedStructDescriptionProcessor final : public FChaosVDDataProcessorBase
{
public:
	FChaosVDTracedStructDescriptionProcessor()
		: FChaosVDDataProcessorBase(Chaos::VisualDebugger::TracedStructDescriptionTypeName)
	{
	}

	virtual bool ProcessRawData(const TArray<uint8>& InData) override
	{
		FChaosVDDataProcessorBase::ProcessRawData(InData);

		FMemoryReader Reader(InData);
		return Chaos::VisualDebugger::LoadTracedStructDescription(Reader);
	}
};

FChaosVDParticleExtraDataExtension::FChaosVDParticleExtraDataExtension()
{
	ExtensionName = FName(TEXT("FChaosVDParticleExtraDataExtension"));
}

void FChaosVDParticleExtraDataExtension::RegisterDataProcessorsInstancesForProvider(const TSharedRef<FChaosVDTraceProvider>& InTraceProvider)
{
	FChaosVDExtension::RegisterDataProcessorsInstancesForProvider(InTraceProvider);

	TSharedPtr<FChaosVDParticleExtraDataProcessor> Processor = MakeShared<FChaosVDParticleExtraDataProcessor>();
	Processor->SetTraceProvider(InTraceProvider);
	InTraceProvider->RegisterDataProcessor(Processor);

	TSharedPtr<FChaosVDTracedStructDescriptionProcessor> DescriptionProcessor = MakeShared<FChaosVDTracedStructDescriptionProcessor>();
	DescriptionProcessor->SetTraceProvider(InTraceProvider);
	InTraceProvider->RegisterDataProcessor(DescriptionProcessor);
}
