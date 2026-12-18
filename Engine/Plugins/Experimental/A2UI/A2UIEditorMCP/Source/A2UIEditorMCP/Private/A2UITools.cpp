// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UITools.h"

#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "Containers/Array.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "JsonDomBuilder.h"
#include "ModelContextProtocolResources.h"
#include "ModelContextProtocolToolResults.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "UObject/NameTypes.h"

DEFINE_LOG_CATEGORY_STATIC(LogA2UIEditorMCP, Log, All);

namespace UE::A2UI
{

static FModelContextProtocolToolResult MakeSurfaceToolResult(const IA2UISurfaceProvider& Provider, const FString& Key, const FString& Message, const FString& NewFieldName)
{
	TValueOrError<TSharedRef<FJsonObject>, FString> DataModel = BuildSurfaceDataModel(Provider, Key, Message, NewFieldName);
	if (DataModel.HasError())
	{
		return UE::ModelContextProtocol::MakeErrorResult(DataModel.GetError());
	}

	const TSharedRef<FJsonObject> Value = DataModel.StealValue();
	const FString SurfaceId = Provider.GetSurfaceId().ToString();

	FJsonDomBuilder::FObject Update;
	Update.Set(TEXT("surfaceId"), SurfaceId);
	Update.Set(TEXT("path"), TEXT("/"));
	Update.Set(TEXT("value"), FJsonDomBuilder::FObject(Value));

	FJsonDomBuilder::FObject DataMessage;
	DataMessage.Set(TEXT("version"), ProtocolVersion);
	DataMessage.Set(TEXT("updateDataModel"), Update);

	FJsonDomBuilder::FArray Messages;
	Messages.Add(DataMessage);

	FJsonDomBuilder::FObject Resource;
	Resource.Set(TEXT("uri"), GetDataUri(Provider.GetSurfaceId()));
	Resource.Set(TEXT("mimeType"), MimeType);
	Resource.Set(TEXT("text"), Messages.ToString<TCondensedJsonPrintPolicy>());

	FJsonDomBuilder::FObject ResourceBlock;
	ResourceBlock.Set(TEXT("type"), TEXT("resource"));
	ResourceBlock.Set(TEXT("resource"), Resource);

	FString Summary = Provider.GetTextSummary(Key, *Value);
	if (!Message.IsEmpty())
	{
		Summary += TEXT("\n");
		Summary += Message;
	}

	FJsonDomBuilder::FArray Content;
	Content.Add(FJsonDomBuilder::FObject(UE::ModelContextProtocol::MakeTextContentObject(Summary)));
	Content.Add(ResourceBlock);

	FJsonDomBuilder::FObject Ui;
	Ui.Set(TEXT("resourceUri"), GetSurfaceTemplateUri(Provider, Key));
	Ui.Set(TEXT("mimeType"), MimeType);

	FJsonDomBuilder::FObject Meta;
	Meta.Set(TEXT("ui"), Ui);

	FJsonDomBuilder::FObject Result;
	Result.Set(TEXT("content"), Content);
	Result.Set(TEXT("_meta"), Meta);
	return FModelContextProtocolToolResult(Result.AsJsonObject().ToSharedPtr());
}

void BuildSurfaceResult(const TSharedRef<IA2UISurfaceProvider>& Provider, const FString& Key, const FString& Message, IModelContextProtocolTool::FResultCallback OnComplete, const FString& NewFieldName)
{
	RunOnGameThread([Provider, Key, Message, OnComplete = MoveTemp(OnComplete), NewFieldName]()
	{
		OnComplete(MakeSurfaceToolResult(*Provider, Key, Message, NewFieldName));
	});
}

} // namespace UE::A2UI

static FJsonDomBuilder::FObject MakeStringSchema(const TCHAR* Description)
{
	FJsonDomBuilder::FObject Schema;
	Schema.Set(TEXT("type"), TEXT("string"));
	Schema.Set(TEXT("description"), Description);
	return Schema;
}

static TSharedPtr<FJsonObject> MakeObjectSchema(const FJsonDomBuilder::FObject& Properties, const TArray<FString>& Required)
{
	FJsonDomBuilder::FArray RequiredNames;
	for (const FString& Name : Required)
	{
		RequiredNames.Add(Name);
	}

	FJsonDomBuilder::FObject Schema;
	Schema.Set(TEXT("type"), TEXT("object"));
	Schema.Set(TEXT("properties"), Properties);
	Schema.Set(TEXT("required"), RequiredNames);
	return Schema.AsJsonObject();
}

static TSharedPtr<FJsonObject> MakeAnnotations(const TCHAR* AccessMode, bool bReadOnlyHint)
{
	FJsonDomBuilder::FObject Annotations;
	Annotations.Set(TEXT("accessMode"), AccessMode);
	if (bReadOnlyHint)
	{
		Annotations.Set(TEXT("readOnlyHint"), true);
	}

	return Annotations.AsJsonObject();
}

static FString DescribeSurfaces()
{
	TArray<FString> Lines;
	for (const TSharedRef<UE::A2UI::IA2UISurfaceProvider>& Provider : UE::A2UI::GetSurfaceProviders())
	{
		Lines.Add(FString::Printf(TEXT("%s (%s; key = %s)"), *Provider->GetSurfaceId().ToString(), *Provider->GetDisplayName().ToString(), *Provider->GetKeyField()));
	}
	return Lines.IsEmpty() ? FString(TEXT("none registered")) : FString::Join(Lines, TEXT(", "));
}

static FJsonDomBuilder::FObject MakeSurfaceIdSchema()
{
	return MakeStringSchema(*FString::Printf(TEXT("The surface, one of: %s."), *DescribeSurfaces()));
}

static TSharedPtr<UE::A2UI::IA2UISurfaceProvider> FindProviderParam(const TSharedPtr<FJsonObject>& Params, const TCHAR* ToolName, FString& OutError)
{
	FString SurfaceId;
	if (!Params.IsValid() || !Params->TryGetStringField(TEXT("surfaceId"), SurfaceId) || SurfaceId.IsEmpty())
	{
		OutError = FString::Printf(TEXT("%s needs surfaceId."), ToolName);
		return nullptr;
	}

	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(FName(*SurfaceId));
	if (!Provider.IsValid())
	{
		OutError = FString::Printf(TEXT("No A2UI surface '%s'; the surfaces are: %s."), *SurfaceId, *DescribeSurfaces());
	}
	return Provider;
}

FString FA2UISurfaceTool::GetName() const
{
	return TEXT("a2ui_surface");
}

FString FA2UISurfaceTool::GetDescription() const
{
	return FString::Printf(TEXT("Shows one subject of an A2UI surface, named by its key, as an editable surface: the data model that fills the surface's layout, whose buttons call a2ui_action. A client without A2UI gets a text summary. The layout can be replaced per key with a2ui_publish_surface; read a2ui://<surfaceId>/authoring first. Surfaces: %s."), *DescribeSurfaces());
}

TSharedPtr<FJsonObject> FA2UISurfaceTool::GetInputJsonSchema() const
{
	FJsonDomBuilder::FObject Properties;
	Properties.Set(TEXT("surfaceId"), MakeSurfaceIdSchema());
	Properties.Set(TEXT("key"), MakeStringSchema(TEXT("What to show, as the surface names it, e.g. a Verse class path /Domain.com/Module/class_name.")));
	return MakeObjectSchema(Properties, {TEXT("surfaceId"), TEXT("key")});
}

TSharedPtr<FJsonObject> FA2UISurfaceTool::GetAnnotations() const
{
	return MakeAnnotations(TEXT("read"), true);
}

void FA2UISurfaceTool::RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, const FResultCallback& OnComplete)
{
	FString Error;
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = FindProviderParam(Params, TEXT("a2ui_surface"), Error);
	FString Key;
	if (!Provider.IsValid())
	{
		OnComplete(UE::ModelContextProtocol::MakeErrorResult(Error));
		return;
	}
	if (!Params->TryGetStringField(TEXT("key"), Key) || Key.IsEmpty())
	{
		OnComplete(UE::ModelContextProtocol::MakeErrorResult(TEXT("a2ui_surface needs key.")));
		return;
	}

	UE::A2UI::BuildSurfaceResult(Provider.ToSharedRef(), Key, FString(), OnComplete);
}

void FA2UISurfaceTool::RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, UE::ModelContextProtocol::EProtocolVersion Version, const FResultCallback& OnComplete)
{
	RunAsync(RequestId, Params, OnComplete);
}

FString FA2UIActionTool::GetName() const
{
	return TEXT("a2ui_action");
}

FString FA2UIActionTool::GetDescription() const
{
	return TEXT("Delivers a user action from an A2UI surface. The only action is run_python: its context names script, a .py file of the surface's actions folder (the surface's authoring guide lists each script's context), plus the surface's key field, an optional description that makes the edit one undo step, and the script's own keys. Answers with the refreshed surface data; a refused edit is explained in its message line.");
}

TSharedPtr<FJsonObject> FA2UIActionTool::GetInputJsonSchema() const
{
	FJsonDomBuilder::FObject ContextSchema;
	ContextSchema.Set(TEXT("type"), TEXT("object"));
	ContextSchema.Set(TEXT("description"), TEXT("The action's context as the surface resolved it."));

	FJsonDomBuilder::FObject Properties;
	Properties.Set(TEXT("name"), MakeStringSchema(TEXT("Action name: run_python.")));
	Properties.Set(TEXT("surfaceId"), MakeSurfaceIdSchema());
	Properties.Set(TEXT("sourceComponentId"), MakeStringSchema(TEXT("Component that raised the action.")));
	Properties.Set(TEXT("timestamp"), MakeStringSchema(TEXT("When the action happened, ISO 8601.")));
	Properties.Set(TEXT("context"), ContextSchema);
	return MakeObjectSchema(Properties, {TEXT("name"), TEXT("surfaceId"), TEXT("sourceComponentId"), TEXT("timestamp"), TEXT("context")});
}

TSharedPtr<FJsonObject> FA2UIActionTool::GetAnnotations() const
{
	return MakeAnnotations(TEXT("write"), false);
}

void FA2UIActionTool::RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, const FResultCallback& OnComplete)
{
	FString Error;
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = FindProviderParam(Params, TEXT("a2ui_action"), Error);
	if (!Provider.IsValid())
	{
		OnComplete(UE::ModelContextProtocol::MakeErrorResult(Error));
		return;
	}

	FString Name;
	const TSharedPtr<FJsonObject>* Context = nullptr;
	if (!Params->TryGetStringField(TEXT("name"), Name) || !Params->TryGetObjectField(TEXT("context"), Context))
	{
		OnComplete(UE::ModelContextProtocol::MakeErrorResult(TEXT("a2ui_action needs name and context.")));
		return;
	}

	UE::A2UI::RunOnGameThread([Provider = Provider.ToSharedRef(), Name, ContextObject = *Context, OnComplete]()
	{
		FString Message;
		FString NewFieldName;
		if (!UE::A2UI::RunSurfaceAction(*Provider, Name, *ContextObject, Message, NewFieldName))
		{
			OnComplete(UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("Unknown A2UI action '%s'."), *Name)));
			return;
		}

		FString Key;
		ContextObject->TryGetStringField(Provider->GetKeyField(), Key);
		UE::A2UI::BuildSurfaceResult(Provider, Key, Message, OnComplete, NewFieldName);
	});
}

void FA2UIActionTool::RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, UE::ModelContextProtocol::EProtocolVersion Version, const FResultCallback& OnComplete)
{
	RunAsync(RequestId, Params, OnComplete);
}

FString FA2UIPublishSurfaceTool::GetName() const
{
	return TEXT("a2ui_publish_surface");
}

FString FA2UIPublishSurfaceTool::GetDescription() const
{
	return TEXT("Replaces the A2UI layout shown for one key of a surface with a component list you design: the components of an A2UI updateComponents message for the basic catalog, one with id 'root', bound to the data model and actions described in a2ui://<surfaceId>/authoring. valuePaths exposes extra values under /values. An empty list restores the default layout. A key of * replaces the surface's default layout for every key that has none of its own. Answers with the key's surface data pointing at the new layout.");
}

TSharedPtr<FJsonObject> FA2UIPublishSurfaceTool::GetInputJsonSchema() const
{
	FJsonDomBuilder::FObject ItemSchema;
	ItemSchema.Set(TEXT("type"), TEXT("object"));

	FJsonDomBuilder::FObject ComponentsSchema;
	ComponentsSchema.Set(TEXT("type"), TEXT("array"));
	ComponentsSchema.Set(TEXT("items"), ItemSchema);
	ComponentsSchema.Set(TEXT("description"), TEXT("A2UI components (basic catalog), each with a unique id and a component type; one must have id 'root'. Empty restores the default layout."));

	FJsonDomBuilder::FObject ValuePathsSchema;
	ValuePathsSchema.Set(TEXT("type"), TEXT("array"));
	ValuePathsSchema.Set(TEXT("items"), MakeStringSchema(TEXT("A value path the surface understands, e.g. FrontColor.DiffuseColor.R.")));
	ValuePathsSchema.Set(TEXT("description"), TEXT("Values the layout binds to beyond the data model's own entries; each appears under /values/<path>."));

	FJsonDomBuilder::FObject Properties;
	Properties.Set(TEXT("surfaceId"), MakeSurfaceIdSchema());
	Properties.Set(TEXT("key"), MakeStringSchema(TEXT("The key the layout is for, or * for the surface's default layout.")));
	Properties.Set(TEXT("components"), ComponentsSchema);
	Properties.Set(TEXT("valuePaths"), ValuePathsSchema);
	return MakeObjectSchema(Properties, {TEXT("surfaceId"), TEXT("key"), TEXT("components")});
}

TSharedPtr<FJsonObject> FA2UIPublishSurfaceTool::GetAnnotations() const
{
	return MakeAnnotations(TEXT("write"), false);
}

void FA2UIPublishSurfaceTool::RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, const FResultCallback& OnComplete)
{
	FString Error;
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = FindProviderParam(Params, TEXT("a2ui_publish_surface"), Error);
	if (!Provider.IsValid())
	{
		OnComplete(UE::ModelContextProtocol::MakeErrorResult(Error));
		return;
	}

	FString Key;
	if (!Params->TryGetStringField(TEXT("key"), Key) || Key.IsEmpty())
	{
		OnComplete(UE::ModelContextProtocol::MakeErrorResult(TEXT("a2ui_publish_surface needs key.")));
		return;
	}
	if (!Params->HasField(TEXT("components")))
	{
		OnComplete(UE::ModelContextProtocol::MakeErrorResult(TEXT("a2ui_publish_surface needs components; an empty list restores the default layout.")));
		return;
	}

	TArray<FString> ValuePaths;
	const TArray<TSharedPtr<FJsonValue>>* ValuePathValues = nullptr;
	if (Params->TryGetArrayField(TEXT("valuePaths"), ValuePathValues))
	{
		for (const TSharedPtr<FJsonValue>& ValuePathValue : *ValuePathValues)
		{
			FString ValuePath;
			if (ValuePathValue.IsValid() && ValuePathValue->TryGetString(ValuePath) && !ValuePath.IsEmpty())
			{
				ValuePaths.Add(ValuePath);
			}
		}
	}

	UE::A2UI::RunOnGameThread([Provider = Provider.ToSharedRef(), Key, Components = Params->TryGetField(TEXT("components")), ValuePaths, OnComplete]()
	{
		const FString Problems = UE::A2UI::SetCustomSurfaceComponents(*Provider, Key, Components, ValuePaths);
		if (!Problems.IsEmpty())
		{
			OnComplete(UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("The components were not accepted:\n%s"), *Problems)));
			return;
		}

		if (Key == UE::A2UI::DefaultLayoutTarget)
		{
			OnComplete(UE::ModelContextProtocol::MakeTextResult(FString(TEXT("The default layout was updated; it applies to every key without a layout of its own."))));
			return;
		}

		UE::A2UI::BuildSurfaceResult(Provider, Key, FString(), OnComplete);
	});
}

void FA2UIPublishSurfaceTool::RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, UE::ModelContextProtocol::EProtocolVersion Version, const FResultCallback& OnComplete)
{
	RunAsync(RequestId, Params, OnComplete);
}

FString FA2UIRevisionTool::GetName() const
{
	return TEXT("a2ui_revision");
}

FString FA2UIRevisionTool::GetDescription() const
{
	return TEXT("The editor's A2UI change counter, also carried as /revision in every surface. Cheap to poll: call a2ui_surface again only when it differs from the surface you hold.");
}

TSharedPtr<FJsonObject> FA2UIRevisionTool::GetInputJsonSchema() const
{
	return MakeObjectSchema(FJsonDomBuilder::FObject(), {});
}

TSharedPtr<FJsonObject> FA2UIRevisionTool::GetAnnotations() const
{
	return MakeAnnotations(TEXT("read"), true);
}

FModelContextProtocolToolResult FA2UIRevisionTool::Run(const TSharedPtr<FJsonObject>& Params)
{
	FJsonDomBuilder::FObject Revision;
	Revision.Set(TEXT("revision"), static_cast<double>(UE::A2UI::GetModelRevision()));
	return UE::ModelContextProtocol::MakeTextResult(Revision.ToString<TCondensedJsonPrintPolicy>());
}

FString FA2UIErrorTool::GetName() const
{
	return TEXT("a2ui_error");
}

FString FA2UIErrorTool::GetDescription() const
{
	return TEXT("Reports a client-side A2UI error, such as a payload that failed validation. Logged in the editor.");
}

TSharedPtr<FJsonObject> FA2UIErrorTool::GetInputJsonSchema() const
{
	FJsonDomBuilder::FObject Properties;
	Properties.Set(TEXT("code"), MakeStringSchema(TEXT("Error code, e.g. VALIDATION_FAILED.")));
	Properties.Set(TEXT("surfaceId"), MakeStringSchema(TEXT("Surface the error concerns.")));
	Properties.Set(TEXT("message"), MakeStringSchema(TEXT("One sentence describing the error.")));
	Properties.Set(TEXT("path"), MakeStringSchema(TEXT("JSON pointer into the failing message, if known.")));
	return MakeObjectSchema(Properties, {TEXT("code"), TEXT("message")});
}

TSharedPtr<FJsonObject> FA2UIErrorTool::GetAnnotations() const
{
	return MakeAnnotations(TEXT("write"), false);
}

FModelContextProtocolToolResult FA2UIErrorTool::Run(const TSharedPtr<FJsonObject>& Params)
{
	FString Code;
	FString SurfaceId;
	FString Message;
	FString Path;
	if (Params.IsValid())
	{
		Params->TryGetStringField(TEXT("code"), Code);
		Params->TryGetStringField(TEXT("surfaceId"), SurfaceId);
		Params->TryGetStringField(TEXT("message"), Message);
		Params->TryGetStringField(TEXT("path"), Path);
	}

	UE_LOGF(LogA2UIEditorMCP, Warning, "A2UI client error %ls on surface '%ls' at '%ls': %ls", *Code, *SurfaceId, *Path, *Message);
	return UE::ModelContextProtocol::MakeTextResult(TEXT("Recorded."));
}

void FA2UIResourceProvider::ListResources(FModelContextProtocolResourceDescriptorList& OutResourceDescriptors) const
{
	TArray<FString> TemplateUris;
	UE::A2UI::GetSurfaceTemplateUris(TemplateUris);
	for (const FString& Uri : TemplateUris)
	{
		OutResourceDescriptors.Add(
			FModelContextProtocolResourceDescriptor(
				Uri,
				FString(TEXT("a2ui_template")),
				FString(TEXT("A2UI surface template")),
				FString(TEXT("A2UI template of a surface; a2ui_surface returns the data that fills it.")),
				FString(UE::A2UI::MimeType)),
			AsShared());
	}

	for (const TSharedRef<UE::A2UI::IA2UISurfaceProvider>& Provider : UE::A2UI::GetSurfaceProviders())
	{
		OutResourceDescriptors.Add(
			FModelContextProtocolResourceDescriptor(
				UE::A2UI::GetAuthoringUri(Provider->GetSurfaceId()),
				Provider->GetSurfaceId().ToString() + TEXT("_authoring"),
				Provider->GetDisplayName().ToString() + TEXT(" authoring guide"),
				FString(TEXT("Data model, actions and components to use when designing a layout for a2ui_publish_surface.")),
				FString(TEXT("text/plain"))),
			AsShared());
	}
}

static TSharedPtr<UE::A2UI::IA2UISurfaceProvider> FindAuthoringProvider(const FString& Uri)
{
	for (const TSharedRef<UE::A2UI::IA2UISurfaceProvider>& Provider : UE::A2UI::GetSurfaceProviders())
	{
		if (Uri == UE::A2UI::GetAuthoringUri(Provider->GetSurfaceId()))
		{
			return Provider;
		}
	}
	return nullptr;
}

bool FA2UIResourceProvider::CanReadResource(const FString& Uri) const
{
	FString TemplateText;
	return FindAuthoringProvider(Uri).IsValid() || UE::A2UI::ReadSurfaceTemplate(Uri, TemplateText);
}

TValueOrError<FModelContextProtocolResource, FString> FA2UIResourceProvider::ReadResource(const FString& Uri) const
{
	if (const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = FindAuthoringProvider(Uri))
	{
		return MakeValue(FModelContextProtocolResource(
			Uri,
			Provider->GetAuthoringGuideText(),
			Provider->GetSurfaceId().ToString() + TEXT("_authoring"),
			Provider->GetDisplayName().ToString() + TEXT(" authoring guide"),
			FString(TEXT("text/plain"))));
	}

	FString TemplateText;
	if (!UE::A2UI::ReadSurfaceTemplate(Uri, TemplateText))
	{
		return MakeError(FString::Printf(TEXT("No A2UI resource at '%s'."), *Uri));
	}

	return MakeValue(FModelContextProtocolResource(
		Uri,
		MoveTemp(TemplateText),
		FString(TEXT("a2ui_template")),
		FString(TEXT("A2UI surface template")),
		FString(UE::A2UI::MimeType)));
}
