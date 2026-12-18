// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "A2UITools.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "Dom/JsonObject.h"
#include "IModelContextProtocolModule.h"
#include "ModelContextProtocolResources.h"
#include "ModelContextProtocolSession.h"
#include "ModelContextProtocolToolResults.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Templates/SharedPointer.h"

namespace UE::A2UI::MCPPrivate
{

static TArray<TSharedRef<IModelContextProtocolTool>> MakeTools()
{
	return {
		MakeShared<FA2UISurfaceTool>(),
		MakeShared<FA2UIActionTool>(),
		MakeShared<FA2UIPublishSurfaceTool>(),
		MakeShared<FA2UIRevisionTool>(),
		MakeShared<FA2UIErrorTool>() };
}

static FString ToJsonText(const TSharedRef<FJsonObject>& Object)
{
	FString Text;
	FJsonSerializer::Serialize(Object, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text));
	return Text;
}

// The tools answer synchronously on the game thread, which is where the harness calls them from.
static FString RunTool(const FString& ToolName, const FString& ParamsJson)
{
	for (const TSharedRef<IModelContextProtocolTool>& Tool : MakeTools())
	{
		if (Tool->GetName() != ToolName)
		{
			continue;
		}

		TSharedPtr<FJsonObject> Params;
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ParamsJson), Params);
		if (!Params.IsValid())
		{
			Params = MakeShared<FJsonObject>();
		}

		FString ResultText;
		Tool->RunAsync(FModelContextProtocolToolRequestId(), Params, [&ResultText](const FModelContextProtocolToolResult& Result)
		{
			if (Result.JsonObject.IsValid())
			{
				ResultText = ToJsonText(Result.JsonObject.ToSharedRef());
			}
		});
		return ResultText;
	}
	return FString();
}

static TSharedRef<FA2UIProtocolBridge> MakeBridge()
{
	const TSharedRef<FA2UIProtocolBridge> Bridge = MakeShared<FA2UIProtocolBridge>();
	Bridge->RunTool = &RunTool;
	Bridge->CanReadResource = [](const FString& Uri)
	{
		return MakeShared<FA2UIResourceProvider>()->CanReadResource(Uri);
	};
	Bridge->ReadResource = [](const FString& Uri) -> TValueOrError<FString, FString>
	{
		const TValueOrError<FModelContextProtocolResource, FString> Resource = MakeShared<FA2UIResourceProvider>()->ReadResource(Uri);
		if (Resource.HasError())
		{
			return MakeError(Resource.GetError());
		}
		return MakeValue(ToJsonText(Resource.GetValue().GetJsonObject()));
	};
	Bridge->IsResourceListed = [](const FString& Uri)
	{
		FModelContextProtocolResourceDescriptorList Descriptors;
		MakeShared<FA2UIResourceProvider>()->ListResources(Descriptors);
		return Descriptors.FindResourceProvider(Uri).IsValid();
	};
	return Bridge;
}

} // namespace UE::A2UI::MCPPrivate

/** Adds the A2UI tools and resources to the MCP server, and lends them to the A2UI editor's Python harness. */
class FA2UIEditorMCPModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		UE::A2UI::SetProtocolBridge(UE::A2UI::MCPPrivate::MakeBridge());

		IModelContextProtocolModule* ModelContextProtocol = IModelContextProtocolModule::Get();
		if (ModelContextProtocol == nullptr)
		{
			return;
		}

		Tools = UE::A2UI::MCPPrivate::MakeTools();
		ResourceProvider = MakeShared<FA2UIResourceProvider>();
		AddTools();
		ModelContextProtocol->AddResourceProvider(ResourceProvider.ToSharedRef());
		RefreshToolsHandle = ModelContextProtocol->OnRefreshTools().AddRaw(this, &FA2UIEditorMCPModule::AddTools);
		GatherInstructionsHandle = ModelContextProtocol->OnGatherInstructions().AddRaw(this, &FA2UIEditorMCPModule::GatherInstructions);
	}

	virtual void ShutdownModule() override
	{
		UE::A2UI::SetProtocolBridge(nullptr);

		IModelContextProtocolModule* ModelContextProtocol = IModelContextProtocolModule::Get();
		if (ModelContextProtocol == nullptr || !ResourceProvider.IsValid())
		{
			return;
		}

		ModelContextProtocol->OnGatherInstructions().Remove(GatherInstructionsHandle);
		ModelContextProtocol->OnRefreshTools().Remove(RefreshToolsHandle);
		ModelContextProtocol->RemoveResourceProvider(ResourceProvider.ToSharedRef());
		for (const TSharedRef<IModelContextProtocolTool>& Tool : Tools)
		{
			ModelContextProtocol->RemoveTool(Tool);
		}
	}

private:
	void AddTools()
	{
		IModelContextProtocolModule& ModelContextProtocol = IModelContextProtocolModule::GetChecked();
		for (const TSharedRef<IModelContextProtocolTool>& Tool : Tools)
		{
			ModelContextProtocol.AddTool(Tool);
		}
	}

	void GatherInstructions(TArray<FString>& OutInstructions)
	{
		for (const TSharedRef<UE::A2UI::IA2UISurfaceProvider>& Provider : UE::A2UI::GetSurfaceProviders())
		{
			OutInstructions.Add(FString::Printf(
				TEXT("For the %s, call a2ui_surface with surfaceId %s and the %s as key to show or edit one visually; the surface's buttons call a2ui_action. To design a custom layout, read %s and publish it with a2ui_publish_surface."),
				*Provider->GetDisplayName().ToString(), *Provider->GetSurfaceId().ToString(), *Provider->GetKeyField(), *UE::A2UI::GetAuthoringUri(Provider->GetSurfaceId())));
		}
	}

	TArray<TSharedRef<IModelContextProtocolTool>> Tools;
	TSharedPtr<FA2UIResourceProvider> ResourceProvider;
	FDelegateHandle RefreshToolsHandle;
	FDelegateHandle GatherInstructionsHandle;
};

IMPLEMENT_MODULE(FA2UIEditorMCPModule, A2UIEditorMCP)
