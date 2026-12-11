// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Trace/DataProcessors/ChaosVDParticleExtraDataProcessor.h"

#include "ChaosVDModule.h"
#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#include "DataWrappers/ChaosVDParticleExtraDataContainer.h"
#include "Trace/DataProcessors/ChaosVDDataProcessorBase.h"
#include "Trace/ChaosVDTraceProvider.h"
#include "ChaosVDSettingsManager.h"
#include "Settings/ChaosVDGeneralSettings.h"

using namespace Chaos::VisualDebugger;

FChaosVDParticleExtraDataProcessor::FChaosVDParticleExtraDataProcessor()
	: FChaosVDDataProcessorBase(FChaosVDParticleExtraData::WrapperTypeName)
{
	if (UChaosVDGeneralSettings* Settings = FChaosVDSettingsManager::Get().GetSettingsObject<UChaosVDGeneralSettings>())
	{
		bLoadParticleExtraData = Settings->bLoadParticleExtraData;
		Settings->OnSettingsChanged().AddRaw(this, &FChaosVDParticleExtraDataProcessor::HandleSettingsChanged);
	}
}

FChaosVDParticleExtraDataProcessor::~FChaosVDParticleExtraDataProcessor()
{
	// A trace analysis session can outlive the settings manager at editor exit.
	if (FChaosVDSettingsManager* SettingsManager = FChaosVDSettingsManager::TryGet())
	{
		if (UChaosVDGeneralSettings* Settings = SettingsManager->GetSettingsObject<UChaosVDGeneralSettings>())
		{
			Settings->OnSettingsChanged().RemoveAll(this);
		}
	}
}

void FChaosVDParticleExtraDataProcessor::HandleSettingsChanged(UObject* InSettings)
{
	if (const UChaosVDGeneralSettings* Settings = Cast<UChaosVDGeneralSettings>(InSettings))
	{
		bLoadParticleExtraData = Settings->bLoadParticleExtraData;
	}
}

bool FChaosVDParticleExtraDataProcessor::ShouldAlwaysSkip() const
{
	return !bLoadParticleExtraData;
}

void FChaosVDParticleExtraDataProcessor::MergeExtraData(FChaosVDParticleExtraData& Into, FChaosVDParticleExtraData&& From)
{
	for (FChaosVDExtraDataCategory& FromCategory : From.Categories)
	{
		if (FChaosVDExtraDataCategory* IntoCategory = Into.Categories.FindByPredicate([&FromCategory](const FChaosVDExtraDataCategory& Existing) { return Existing.CategoryName == FromCategory.CategoryName; }))
		{
			IntoCategory->Entries.Append(MoveTemp(FromCategory.Entries));
		}
		else
		{
			Into.Categories.Add(MoveTemp(FromCategory));
		}
	}
}

bool FChaosVDParticleExtraDataProcessor::ProcessRawData(const TArray<uint8>& InData)
{
	FChaosVDDataProcessorBase::ProcessRawData(InData);

	const TSharedPtr<FChaosVDTraceProvider> ProviderSharedPtr = TraceProvider.Pin();
	if (!ensure(ProviderSharedPtr.IsValid()))
	{
		return false;
	}

	const TSharedPtr<FChaosVDParticleExtraData> ExtraData = MakeShared<FChaosVDParticleExtraData>();
	const bool bSuccess = ReadDataFromBuffer(InData, *ExtraData, ProviderSharedPtr.ToSharedRef());

	if (bSuccess && ExtraData->HasValidData())
	{
		if (FChaosVDSolverFrameData* SolverFrame = ProviderSharedPtr->GetCurrentSolverFrame(ExtraData->SolverID))
		{
			if (TSharedPtr<FChaosVDParticleExtraDataContainer> Container =
				SolverFrame->GetCustomData().GetOrAddDefaultData<FChaosVDParticleExtraDataContainer>())
			{
				// Cache the recording's name table in the container so the display component
				// can deserialize inner struct FNames without a separate route to the provider.
				if (!Container->NameTable)
				{
					Container->NameTable = ProviderSharedPtr->GetNameTableInstance();
				}

				// Entries with no type are from recordings made before the current format, which can't be read.
				for (FChaosVDExtraDataCategory& Category : ExtraData->Categories)
				{
					if (Category.Entries.RemoveAll([](const FChaosVDExtraDataStructEntry& Entry) { return Entry.StructTypePath.IsNone(); }) > 0 && !bLoggedOldRecording)
					{
						bLoggedOldRecording = true;
						UE_LOGF(LogChaosVDEditor, Warning, "This recording's particle extra data was made by an older engine version and can't be shown.");
					}
				}

				TSharedPtr<FChaosVDParticleExtraData>& StoredData = Container->DataBySolverAndParticleID.FindOrAdd(ExtraData->SolverID).FindOrAdd(ExtraData->ParticleID);
				if (StoredData.IsValid())
				{
					MergeExtraData(*StoredData, MoveTemp(*ExtraData));
				}
				else
				{
					StoredData = ExtraData;
				}
			}
		}
	}

	return bSuccess;
}
