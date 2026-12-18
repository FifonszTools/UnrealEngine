// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIFeatureRegistry.h"
#include "A2UIFeatureTools.h"
#include "A2UISpaces.h"
#include "A2UISurfaces.h"
#include "IModelContextProtocolModule.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "TedsFeatureOrchestrator.h"

/**
 * A2UI Features: the feature factories of the surfaces' feature files, the factory offering their spaces, and the MCP
 * tools of both. Hosts register their surfaces (A2UIFeatures.h).
 */
class FA2UIFeaturesModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		// A feature's availability reads the surface's data, so it is evaluated again when that changes.
		DataChangedHandle = UE::A2UI::OnSurfaceDataChanged().AddLambda([]()
		{
			const UE::Signals::TWritableSignal<uint64>::FPtr Revision = UE::A2UIFeatures::GetRevision();
			Revision->Set(Revision->Get() + 1);
		});

		SpacesFeature = MakeShared<UE::A2UIFeatures::FA2UISpacesFeature>();
		UE::Editor::DataStorage::FeatureOrchestrator::RegisterFeatureFactory(SpacesFeature);

		if (IModelContextProtocolModule* ModelContextProtocol = IModelContextProtocolModule::Get())
		{
			Tools = UE::A2UIFeatures::MakeTools();
			AddTools();
			RefreshToolsHandle = ModelContextProtocol->OnRefreshTools().AddRaw(this, &FA2UIFeaturesModule::AddTools);
			GatherInstructionsHandle = ModelContextProtocol->OnGatherInstructions().AddRaw(this, &FA2UIFeaturesModule::GatherInstructions);
		}
	}

	virtual void ShutdownModule() override
	{
		UE::A2UI::OnSurfaceDataChanged().Remove(DataChangedHandle);
		UE::A2UIFeatures::ShutdownRegistry();

		UE::Editor::DataStorage::FeatureOrchestrator::UnregisterFeatureFactory(SpacesFeature);
		SpacesFeature.Reset();

		if (IModelContextProtocolModule* ModelContextProtocol = IModelContextProtocolModule::Get())
		{
			ModelContextProtocol->OnRefreshTools().Remove(RefreshToolsHandle);
			ModelContextProtocol->OnGatherInstructions().Remove(GatherInstructionsHandle);
			for (const TSharedRef<IModelContextProtocolTool>& Tool : Tools)
			{
				ModelContextProtocol->RemoveTool(Tool);
			}
		}
		Tools.Reset();
	}

private:
	void AddTools()
	{
		if (IModelContextProtocolModule* ModelContextProtocol = IModelContextProtocolModule::Get())
		{
			for (const TSharedRef<IModelContextProtocolTool>& Tool : Tools)
			{
				ModelContextProtocol->AddTool(Tool);
			}
		}
	}

	void GatherInstructions(TArray<FString>& OutInstructions)
	{
		if (!UE::A2UIFeatures::GetSurfaceIds().IsEmpty())
		{
			OutInstructions.Add(UE::A2UIFeatures::GetInstructions());
		}
	}

	TSharedPtr<UE::Editor::DataStorage::FeatureOrchestrator::IFeatureFactory> SpacesFeature;
	TArray<TSharedRef<IModelContextProtocolTool>> Tools;
	FDelegateHandle DataChangedHandle;
	FDelegateHandle RefreshToolsHandle;
	FDelegateHandle GatherInstructionsHandle;
};

IMPLEMENT_MODULE(FA2UIFeaturesModule, A2UIFeatures)
