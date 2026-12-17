// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ModelContextProtocolToolsetRegistryAdapter.h"

#include "IModelContextProtocolModule.h"
#include "ModelContextProtocol.h"
#include "ModelContextProtocolToolSearch.h"
#include "ModelContextProtocolServer.h"
#include "ModelContextProtocolToolResults.h"
#include "ModelContextProtocolUtils.h"

#include "Algo/Compare.h"
#include "Async/Async.h"
#include "Containers/Set.h"
#include "Containers/SharedString.h"
#include "Containers/StringView.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "JsonSchema/JsonSchemaGenerator.h"
#include "JsonUtils/JsonPointer.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Templates/ValueOrError.h"
#include "Tasks/Task.h"
#include "ToolsetRegistry/ToolAccessMode.h"
#include "ToolsetRegistry/ToolCallContext.h"
#include "ToolsetRegistry/ToolCallRecorder.h"
#include "ToolsetRegistry/Toolset.h"
#include "ToolsetRegistry/ToolsetImage.h"
#include "ToolsetRegistry/ToolsetRegistry.h"

namespace UE::ModelContextProtocol::Private
{
	UE::ToolsetRegistry::FToolsetRegistry* GetToolsetRegistry()
	{
		return UE::ToolsetRegistry::FToolsetRegistry::Get();
	}

	// MCP clients name no conversation, so every MCP tool call records into this one, which no
	// AI Assistant conversation id can collide with.
	const TCHAR* const AgentUndoConversationId = TEXT("mcp");

	// Whether this server offers `Toolset` to its clients at all. Some toolsets answer only for the host that dispatched the call, reached through the id of the call that invoked them; our clients dispatch calls of their own carrying no such id, so every tool in one of those could only refuse. Those are left out of registration, of `list_toolsets`, of `describe_toolsets`, and of `describe_tools`, rather than offered as tools that cannot work.
	bool IsOfferedToClients(const UE::ToolsetRegistry::FToolset& Toolset)
	{
		return Toolset.AnswersUnattributedCalls();
	}

	static FString FormatUnknownToolset(UE::ToolsetRegistry::FToolsetRegistry& Registry, const FString& ToolsetName)
	{
		TArray<FString> Names;
		Registry.ForEachToolset(
			[&Names](const FString& Name, const UE::ToolsetRegistry::FToolset& Candidate)
			{
				if (IsOfferedToClients(Candidate))
				{
					Names.Add(Name);
				}
			});
		return FString::Printf(TEXT("Toolset '%s' not found. Available toolsets: %s"), *ToolsetName, *FString::Join(Names, TEXT(", ")));
	}

	// MCP clients read readOnlyHint, not accessMode. A Write tool can remove or overwrite data,
	// so destructiveHint stays absent and clients apply the specification's destructive default.
	TSharedPtr<FJsonObject> AddReadOnlyHint(const TSharedPtr<FJsonObject>& Annotations)
	{
		FString AccessMode;
		if (!Annotations.IsValid() || !Annotations->TryGetStringField(TEXT("accessMode"), AccessMode))
		{
			return Annotations;
		}
		TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->Values = Annotations->Values;
		Result->SetBoolField(TEXT("readOnlyHint"),
			UE::ToolsetRegistry::ParseAccessMode(AccessMode).Get(EToolAccessMode::Execute) == EToolAccessMode::Read);
		return Result;
	}

	// Schema duplication is recursive, so arbitrary producer schemas need a stack depth limit.
	constexpr int32 MaxSchemaCopyDepth = 64;

	struct FWalkError
	{
		FString JsonPointer;  // RFC 6901
		FString Message;      // surfaced verbatim in MakeErrorResult
	};

	// Tool result JSON trees are short-lived, so independent keys prevent string interning from dominating wide-object parsing.
	struct FTransientResultJsonSerializerPolicy : FJsonSerializerPolicy_JsonObject
	{
		static void ReadObjectStart(FStackState& State)
		{
			State.Type = EJson::Object;
			State.Object = MakeShared<FJsonObject>();
		}

		static void AddValueToObject(FStackState& State, const FString& Identifier, FValue& NewValue)
		{
			State.Object->Values.Add(UE::FSharedString(FStringView(Identifier)), NewValue);
		}
	};

	using FTransientResultJsonSerializer = TJsonSerializer<FTransientResultJsonSerializerPolicy>;

	// Returns true if `Schema` describes a `FToolsetImage` leaf (gated on `type=="object"` so a stray converter setting the same title on a non-object node is not mistaken for media).
	bool IsImageLeaf(const TSharedPtr<FJsonObject>& Schema)
	{
		static const FString ImageTitle = FJsonSchemaGenerator::MakeSchemaTitle(FToolsetImage::StaticStruct());
		FString Type;
		FString Title;
		Schema->TryGetStringField(TEXT("type"), Type);
		Schema->TryGetStringField(TEXT("title"), Title);
		return Type == TEXT("object") && Title == ImageTitle;
	}

	void ProjectImageSchemasForMcp(const TSharedPtr<FJsonObject>& SchemaNode)
	{
		if (!SchemaNode.IsValid())
		{
			return;
		}
		if (IsImageLeaf(SchemaNode))
		{
			SchemaNode->RemoveField(TEXT("default"));
			const TSharedPtr<FJsonObject>* ImageProperties = nullptr;
			const TSharedPtr<FJsonObject> Properties = SchemaNode->TryGetObjectField(TEXT("properties"), ImageProperties) && ImageProperties->IsValid() ? *ImageProperties : MakeShared<FJsonObject>();
			Properties->RemoveField(TEXT("data"));
			const TSharedRef<FJsonObject> UriSchema = MakeShared<FJsonObject>();
			UriSchema->SetStringField(TEXT("type"), TEXT("string"));
			UriSchema->SetStringField(TEXT("description"), TEXT("Opaque per-call identifier of this image. Its data is in an image content block of the same result."));
			Properties->SetObjectField(TEXT("uri"), UriSchema);
			SchemaNode->SetObjectField(TEXT("properties"), Properties);
			SchemaNode->SetArrayField(TEXT("required"), {MakeShared<FJsonValueString>(TEXT("uri"))});
			SchemaNode->SetArrayField(TEXT("type"), {MakeShared<FJsonValueString>(TEXT("object")), MakeShared<FJsonValueString>(TEXT("null"))});
			return;
		}

		const TSharedPtr<FJsonObject>* Properties = nullptr;
		if (SchemaNode->TryGetObjectField(TEXT("properties"), Properties) && Properties)
		{
			for (const auto& Property : (*Properties)->Values)
			{
				const TSharedPtr<FJsonObject>* PropertySchema = nullptr;
				if (Property.Value.IsValid() && Property.Value->TryGetObject(PropertySchema) && PropertySchema)
				{
					ProjectImageSchemasForMcp(*PropertySchema);
				}
			}
		}

		const TSharedPtr<FJsonObject>* Items = nullptr;
		if (SchemaNode->TryGetObjectField(TEXT("items"), Items) && Items)
		{
			ProjectImageSchemasForMcp(*Items);
		}
	}


	bool IsSchemaCopySafe(const TSharedPtr<FJsonValue>& Value, TSet<const FJsonValue*>& ActiveValues, int32& RemainingValues, int32 Depth = 0)
	{
		if (!Value.IsValid()) { return false; }
		if (Depth > MaxSchemaCopyDepth || RemainingValues-- <= 0 || ActiveValues.Contains(Value.Get())) { return false; }
		ActiveValues.Add(Value.Get());
		ON_SCOPE_EXIT { ActiveValues.Remove(Value.Get()); };
		if (Value->Type == EJson::Object)
		{
			const TSharedPtr<FJsonObject> Object = Value->AsObject();
			if (!Object.IsValid()) { return false; }
			for (const auto& Field : Object->Values)
			{
				if (!IsSchemaCopySafe(Field.Value, ActiveValues, RemainingValues, Depth + 1)) { return false; }
			}
		}
		else if (Value->Type == EJson::Array)
		{
			for (const TSharedPtr<FJsonValue>& Element : Value->AsArray())
			{
				if (!IsSchemaCopySafe(Element, ActiveValues, RemainingValues, Depth + 1)) { return false; }
			}
		}
		return true;
	}

	bool IsSchemaCopySafe(const TSharedPtr<FJsonObject>& Schema)
	{
		TSet<const FJsonValue*> ActiveValues;
		int32 RemainingValues = 65536;
		return IsSchemaCopySafe(MakeShared<FJsonValueObject>(Schema), ActiveValues, RemainingValues);
	}


	TSharedPtr<FJsonObject> MakeMcpOutputSchema(const TSharedPtr<FJsonObject>& ToolsetOutputSchema)
	{
		if (!ToolsetOutputSchema.IsValid() || !IsSchemaCopySafe(ToolsetOutputSchema))
		{
			return nullptr;
		}
		TSharedPtr<FJsonObject> McpOutputSchema = MakeShared<FJsonObject>();
		FJsonObject::Duplicate(ToolsetOutputSchema, McpOutputSchema);
		ProjectImageSchemasForMcp(McpOutputSchema);
		return McpOutputSchema;
	}

	// The GUID keeps slot URIs distinct when the same tool runs more than once. The image block repeats the URI in `_meta`, so clients can pair each block with its slot.
	TValueOrError<void, FWalkError> ExtractImageSlot(const TSharedPtr<FJsonObject>& Media, const FString& Pointer, const FString& ToolName, const FString& Guid, TArray<TSharedRef<FJsonObject>>& OutContentBlocks)
	{
		FString MimeType;
		FString Base64Data;
		Media->TryGetStringField(TEXT("mimeType"), MimeType);
		Media->TryGetStringField(TEXT("data"), Base64Data);
		if (MimeType.IsEmpty() || Base64Data.IsEmpty())
		{
			return MakeError(FWalkError{Pointer, TEXT("media slot 'mimeType' or 'data' is empty")});
		}
		if (!IsCanonicalBase64(Base64Data)) { return MakeError(FWalkError{Pointer, TEXT("media slot 'data' is not canonical Base64")}); }
		const FString Uri = FString::Printf(TEXT("urn:toolresult:%s:%s:%s"), *ToolName, *Guid, *Pointer);
		const TSharedRef<FJsonObject> ImageBlock = UE::ModelContextProtocol::MakeImageContentObject(MimeType, FString(Base64Data));
		const TSharedRef<FJsonObject> ImageBlockMetadata = MakeShared<FJsonObject>();
		ImageBlockMetadata->SetStringField(TEXT("uri"), Uri);
		ImageBlock->SetObjectField(TEXT("_meta"), ImageBlockMetadata);
		OutContentBlocks.Add(ImageBlock);
		UE_LOGF(LogModelContextProtocol, Verbose, "Extracted image media (tool='%ls', pointer='%ls', uri='%ls', mimeType='%ls', bytes=%d)", *EscapeControlCharactersForLog(ToolName), *EscapeControlCharactersForLog(Pointer), *EscapeControlCharactersForLog(Uri), *EscapeControlCharactersForLog(MimeType), Base64Data.Len());
		Media->RemoveField(TEXT("data"));
		Media->SetStringField(TEXT("uri"), Uri);
		return MakeValue();
	}

	bool SchemaHasMediaSlots(const TSharedPtr<FJsonObject>& Schema)
	{
		TArray<TSharedPtr<FJsonObject>> Pending{Schema};
		TSet<const FJsonObject*> Visited;
		int32 RemainingWork = 65536;
		while (!Pending.IsEmpty())
		{
			const TSharedPtr<FJsonObject> Current = Pending.Pop();
			if (!Current.IsValid() || Visited.Contains(Current.Get())) { continue; }
			Visited.Add(Current.Get());
			if (RemainingWork-- <= 0 || IsImageLeaf(Current)) { return true; }
			const TSharedPtr<FJsonObject>* Properties = nullptr;
			if (Current->TryGetObjectField(TEXT("properties"), Properties) && Properties && Properties->IsValid())
			{
				for (const auto& Property : (*Properties)->Values)
				{
					if (RemainingWork-- <= 0) { return true; }
					const TSharedPtr<FJsonObject>* Child = nullptr;
					if (Property.Value.IsValid() && Property.Value->TryGetObject(Child) && Child) { Pending.Add(*Child); }
				}
			}
			const TSharedPtr<FJsonObject>* Items = nullptr;
			if (Current->TryGetObjectField(TEXT("items"), Items) && Items) { Pending.Add(*Items); }
		}
		return false;
	}

	struct FMediaWalkFrame
	{
		TSharedPtr<FJsonObject> Schema;
		TSharedPtr<FJsonValue>* Node;
		int32 PointerLength;
		TOptional<decltype(FJsonObject::Values)::TConstIterator> PropertyIterator;
		TSharedPtr<FJsonObject> Items;
		TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
		int32 NextIndex = 0;
		bool bStarted = false;
	};

	// Null media slots are a producer signal for "no image this run", not an extraction failure.
	TValueOrError<void, FWalkError> ExtractMedia(const TSharedPtr<FJsonObject>& Schema, TSharedPtr<FJsonValue>& Node, const FString& Pointer, const FString& ToolName, const FString& Guid, TArray<TSharedRef<FJsonObject>>& OutContentBlocks)
	{
		TArray<FMediaWalkFrame> Frames;
		FString CurrentPointer = Pointer;
		Frames.Add(FMediaWalkFrame{Schema, &Node, CurrentPointer.Len()});
		int32 RemainingWork = 65536;
		while (!Frames.IsEmpty())
		{
			FMediaWalkFrame& Frame = Frames.Last();
			CurrentPointer.LeftInline(Frame.PointerLength);
			if (!Frame.bStarted)
			{
				if (RemainingWork-- <= 0) { return MakeError(FWalkError{CurrentPointer, TEXT("media extraction exceeds the work limit")}); }
				Frame.bStarted = true;
				if (!Frame.Schema.IsValid() || !Frame.Node->IsValid()) { Frames.Pop(); continue; }
				if (IsImageLeaf(Frame.Schema))
				{
					if ((*Frame.Node)->Type == EJson::Null)
					{
						UE_LOGF(LogModelContextProtocol, Warning, "Tool '%ls' emitted null at media slot '%ls'; skipping extraction", *EscapeControlCharactersForLog(ToolName), *EscapeControlCharactersForLog(CurrentPointer));
						Frames.Pop();
						continue;
					}
					const TSharedPtr<FJsonObject>* Media = nullptr;
					if (!(*Frame.Node)->TryGetObject(Media) || !Media || !Media->IsValid()) { return MakeError(FWalkError{CurrentPointer, TEXT("expected object at media slot")}); }
					TValueOrError<void, FWalkError> SlotResult = ExtractImageSlot(*Media, CurrentPointer, ToolName, Guid, OutContentBlocks);
					if (SlotResult.HasError()) { return MakeError(SlotResult.StealError()); }
					Frames.Pop();
					continue;
				}
				const TSharedPtr<FJsonObject>* Properties = nullptr;
				if ((*Frame.Node)->Type == EJson::Object && Frame.Schema->TryGetObjectField(TEXT("properties"), Properties) && Properties && Properties->IsValid())
				{
					Frame.PropertyIterator.Emplace((*Properties)->Values.CreateConstIterator());
				}
				else
				{
					const TSharedPtr<FJsonObject>* Items = nullptr;
					if ((*Frame.Node)->TryGetArray(Frame.Array) && Frame.Array && Frame.Schema->TryGetObjectField(TEXT("items"), Items) && Items) { Frame.Items = *Items; }
				}
			}
			if (Frame.PropertyIterator.IsSet() && Frame.PropertyIterator.GetValue())
			{
				if (RemainingWork-- <= 0) { return MakeError(FWalkError{CurrentPointer, TEXT("media extraction exceeds the work limit")}); }
				auto& Iterator = Frame.PropertyIterator.GetValue();
				const FString Key(Iterator.Key());
				const TSharedPtr<FJsonValue> Property = Iterator.Value();
				++Iterator;
				const TSharedPtr<FJsonObject>* PropertySchema = nullptr;
				TSharedPtr<FJsonValue>* Child = (*Frame.Node)->AsObject()->Values.Find(FStringView(Key));
				if (!Child || !Property.IsValid() || !Property->TryGetObject(PropertySchema) || !PropertySchema) { continue; }
				CurrentPointer += TEXT("/") + UE::Json::FJsonPointer::EscapePart(Key);
				FMediaWalkFrame ChildFrame{*PropertySchema, Child, CurrentPointer.Len()};
				Frames.Add(MoveTemp(ChildFrame));
				continue;
			}
			if (Frame.Array && Frame.Items.IsValid() && Frame.NextIndex < Frame.Array->Num())
			{
				if (RemainingWork-- <= 0) { return MakeError(FWalkError{CurrentPointer, TEXT("media extraction exceeds the work limit")}); }
				const int32 Index = Frame.NextIndex++;
				CurrentPointer += TEXT("/") + FString::FromInt(Index);
				FMediaWalkFrame ChildFrame{Frame.Items, &(*Frame.Array)[Index], CurrentPointer.Len()};
				Frames.Add(MoveTemp(ChildFrame));
				continue;
			}
			Frames.Pop();
		}
		return MakeValue();
	}

	FModelContextProtocolToolResult MakeMcpResultFromToolsetJson(const FString& JsonString, const FString& ToolName, const TSharedPtr<FJsonObject>& OutputSchema, TOptional<EProtocolVersion> Version)
	{
		if (!OutputSchema.IsValid())
		{
			return UE::ModelContextProtocol::MakeTextResult(JsonString);
		}

		const EJsonValidationResult ValidationResult = ValidateJsonSyntax(FStringView(JsonString), MaximumJsonContainerDepth);
		if (ValidationResult == EJsonValidationResult::DepthLimitExceeded)
		{
			return UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("Tool '%s' result exceeds the maximum JSON container depth of %d."), *ToolName, MaximumJsonContainerDepth));
		}
		if (ValidationResult != EJsonValidationResult::Valid)
		{
			return UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("Tool '%s' returned invalid JSON for its declared output schema."), *ToolName));
		}

		TSharedPtr<FJsonValue> RootValue;
		FStringView TrimmedJson(JsonString);
		while (!TrimmedJson.IsEmpty() && (TrimmedJson[0] == TEXT(' ') || TrimmedJson[0] == TEXT('\t') || TrimmedJson[0] == TEXT('\r') || TrimmedJson[0] == TEXT('\n')))
		{
			TrimmedJson.RemovePrefix(1);
		}
		bool bDeserialized = false;
		if (!TrimmedJson.IsEmpty() && (TrimmedJson[0] == TEXT('{') || TrimmedJson[0] == TEXT('[')))
		{
			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::CreateFromView(FStringView(JsonString));
			bDeserialized = FTransientResultJsonSerializer::Deserialize(Reader, RootValue, FTransientResultJsonSerializer::EFlags::StoreNumbersAsStrings);
		}
		else
		{
			TArray<TSharedPtr<FJsonValue>> RootValues;
			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(TEXT("[") + JsonString + TEXT("]"));
			bDeserialized = FTransientResultJsonSerializer::Deserialize(Reader, RootValues, FTransientResultJsonSerializer::EFlags::StoreNumbersAsStrings) && RootValues.Num() == 1;
			RootValue = bDeserialized ? RootValues[0] : nullptr;
		}
		if (!bDeserialized || !RootValue.IsValid())
		{
			return UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("Tool '%s' returned invalid JSON for its declared output schema."), *ToolName));
		}
		TArray<TSharedRef<FJsonObject>> ContentBlocks;
		const FString CallGuid = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower);
		TValueOrError<void, FWalkError> ExtractResult = MakeValue();
		if (SchemaHasMediaSlots(OutputSchema)) { ExtractResult = ExtractMedia(OutputSchema, RootValue, FString(), ToolName, CallGuid, ContentBlocks); }
		if (ExtractResult.HasError())
		{
			const FWalkError Err = ExtractResult.StealError();
			UE_LOGF(LogModelContextProtocol, Warning, "Extraction error in tool '%ls' result at pointer '%ls': %ls", *EscapeControlCharactersForLog(ToolName), *EscapeControlCharactersForLog(Err.JsonPointer), *EscapeControlCharactersForLog(Err.Message));
			return UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("Extraction error in tool '%s' result at pointer '%s': %s"), *ToolName, *Err.JsonPointer, *Err.Message));
		}

		FString SerializedResult;
		FStringView TextContent(JsonString);
		if (!ContentBlocks.IsEmpty())
		{
			const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&SerializedResult);
			const TArray<TSharedPtr<FJsonValue>> RootValues = {RootValue};
			if (!FJsonSerializer::Serialize(RootValues, Writer) || !SerializedResult.StartsWith(TEXT("[")) || !SerializedResult.EndsWith(TEXT("]")))
			{
				return UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("Could not serialize the result of tool '%s'."), *ToolName));
			}
			TextContent = FStringView(SerializedResult).Mid(1, SerializedResult.Len() - 2);
		}

		FModelContextProtocolToolResult Envelope = UE::ModelContextProtocol::MakeTextResult(TextContent);
		if (RootValue->Type == EJson::Object || (Version.IsSet() && Version.GetValue() == EProtocolVersion::Version2026_07_28))
		{
			Envelope.JsonObject->SetField(TEXT("structuredContent"), RootValue);
		}
		TArray<TSharedPtr<FJsonValue>> ContentArray = Envelope.JsonObject->GetArrayField(TEXT("content"));
		for (const TSharedRef<FJsonObject>& Block : ContentBlocks)
		{
			ContentArray.Add(MakeShared<FJsonValueObject>(Block));
		}
		Envelope.JsonObject->SetArrayField(TEXT("content"), MoveTemp(ContentArray));
		return Envelope;
	}

	TSharedRef<FJsonObject> CopyToolDescriptor(const TSharedPtr<FJsonObject>& SourceTool, const FString& ToolsetName, bool bIncludeSchemas)
	{
		const TSharedRef<FJsonObject> ToolObject = MakeShared<FJsonObject>();
		ToolObject->Values = SourceTool->Values;
		if (!bIncludeSchemas)
		{
			ToolObject->RemoveField(TEXT("inputSchema"));
			ToolObject->RemoveField(TEXT("outputSchema"));
			return ToolObject;
		}
		const TSharedPtr<FJsonValue> Output = SourceTool->TryGetField(TEXT("outputSchema"));
		if (!Output.IsValid())
		{
			return ToolObject;
		}
		const TSharedPtr<FJsonObject>* OutputSchema = nullptr;
		const TSharedPtr<FJsonObject> ProjectedSchema = Output->TryGetObject(OutputSchema) && OutputSchema ? UE::ModelContextProtocol::Private::MakeMcpOutputSchema(*OutputSchema) : nullptr;
		if (ProjectedSchema.IsValid())
		{
			ToolObject->SetObjectField(TEXT("outputSchema"), ProjectedSchema);
		}
		else
		{
			ToolObject->RemoveField(TEXT("outputSchema"));
			UE_LOGF(LogModelContextProtocol, Warning, "Toolset '%ls' has an invalid output schema or exceeds the schema copy limits; omitting the output schema", *UE::ModelContextProtocol::EscapeControlCharactersForLog(ToolsetName));
		}
		return ToolObject;
	}
}

FToolsetRegistryToolAdapter::FToolsetRegistryToolAdapter(const FString& InToolName, const FString& InDescription, TSharedPtr<FJsonObject> InInputSchema, TSharedPtr<FJsonObject> InOutputSchema, TSharedPtr<FJsonObject> InAnnotations, bool bPublishOutputSchema)
	: ToolName(InToolName)
	, Description(InDescription)
	, InputSchema(MoveTemp(InInputSchema))
	, ToolsetOutputSchema(MoveTemp(InOutputSchema))
	, McpOutputSchema(bPublishOutputSchema ? UE::ModelContextProtocol::Private::MakeMcpOutputSchema(ToolsetOutputSchema) : nullptr)
	, Annotations(MoveTemp(InAnnotations))
{
}

FToolsetRegistryToolAdapter::~FToolsetRegistryToolAdapter()
{
	if (Recordings.IsEmpty() || IsInGameThread())
	{
		return;
	}
	// Destroying an open recording discards it, which only the game thread may do.
	AsyncTask(ENamedThreads::GameThread, [OpenRecordings = MoveTemp(Recordings)]() mutable
	{
		OpenRecordings.Reset();
	});
}

void FToolsetRegistryToolAdapter::RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, const FResultCallback& OnComplete)
{
	RunAsync(RequestId, Params, FModelContextProtocolToolCallContext{}, OnComplete);
}

void FToolsetRegistryToolAdapter::RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, UE::ModelContextProtocol::EProtocolVersion Version, const FResultCallback& OnComplete)
{
	RunAsync(RequestId, Params, FModelContextProtocolToolCallContext{Version}, OnComplete);
}

void FToolsetRegistryToolAdapter::RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, const FModelContextProtocolToolCallContext& CallContext, const FResultCallback& OnComplete)
{
	UE::ToolsetRegistry::FToolsetRegistry* ToolsetRegistry = UE::ModelContextProtocol::Private::GetToolsetRegistry();
	if (!ToolsetRegistry)
	{
		OnComplete(UE::ModelContextProtocol::MakeErrorResult(TEXT("ToolsetRegistry not available")));
		return;
	}

	auto DescriptorResult = UE::ToolsetRegistry::FToolDescriptor::FromString(ToolName);
	if (!DescriptorResult.HasValue())
	{
		OnComplete(UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("Invalid tool descriptor: %s"), *ToolName)));
		return;
	}

	FString ArgumentsJson = TEXT("{}");
	if (Params.IsValid())
	{
		ArgumentsJson.Reset();
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&ArgumentsJson);
		if (!FJsonSerializer::Serialize(Params.ToSharedRef(), Writer))
		{
			OnComplete(UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("Failed to serialize arguments JSON for tool '%s'."), *ToolName)));
			return;
		}
	}

	UE_LOGF(LogModelContextProtocol, Log, "Running ToolsetRegistry tool: '%ls'", *UE::ModelContextProtocol::EscapeControlCharactersForLog(ToolName));

	check(IsInGameThread());
	const TSharedRef<UE::Tasks::FCancellationToken> CancellationSource = MakeShared<UE::Tasks::FCancellationToken>();
	CancellationSources.Add(RequestId, CancellationSource);
	UE::ToolsetRegistry::FToolCallContext Context;
	Context.CancellationToken = CancellationSource;
	if (CallContext.Attribution)
	{
		Context.Attribution = *CallContext.Attribution;
	}
	const TSharedPtr<UE::ToolsetRegistry::IToolCallRecorder> Recorder =
		ToolsetRegistry->GetToolCallRecorder();
	if (Recorder)
	{
		TUniquePtr<UE::ToolsetRegistry::IToolCallRecording> Recording = Recorder->BeginRecording(
			UE::ModelContextProtocol::Private::AgentUndoConversationId, ToolName);
		if (Recording)
		{
			Context.CaptureBuffer = Recording->GetCaptureBuffer();
			Recordings.Add(RequestId, MoveTemp(Recording));
		}
	}
	const TWeakPtr<FToolsetRegistryToolAdapter> WeakThis = StaticCastSharedRef<FToolsetRegistryToolAdapter>(AsShared());
	ToolsetRegistry->ExecuteTool(DescriptorResult.GetValue(), ArgumentsJson, MoveTemp(Context)).Then([WeakThis, RequestId, OnComplete, ToolNameCopy = ToolName, OutputSchemaCopy = ToolsetOutputSchema, Version = CallContext.Version](TFuture<TValueOrError<FString, FString>> Future)
	{
		TValueOrError<FString, FString> Result = Future.Get();
		const FModelContextProtocolToolResult ToolResult = Result.HasError() ? UE::ModelContextProtocol::MakeErrorResult(Result.GetError()) : UE::ModelContextProtocol::Private::MakeMcpResultFromToolsetJson(Result.GetValue(), ToolNameCopy, OutputSchemaCopy, Version);
		auto Complete = [WeakThis, RequestId, OnComplete, ToolResult]()
		{
			if (const TSharedPtr<FToolsetRegistryToolAdapter> Adapter = WeakThis.Pin())
			{
				Adapter->CancellationSources.Remove(RequestId);
				// Discarded whatever the outcome. Nothing undoes the "mcp" conversation, and a
				// kept entry would spend the recorder's queue budget, which evicts the oldest
				// entries of every conversation. Discarding still keeps the call's edits out of
				// the user's undo and stops an AI Assistant rollback from overwriting them.
				TUniquePtr<UE::ToolsetRegistry::IToolCallRecording> Recording;
				if (Adapter->Recordings.RemoveAndCopyValue(RequestId, Recording) && Recording)
				{
					Recording->Discard();
				}
			}
			OnComplete(ToolResult);
		};
		if (IsInGameThread())
		{
			Complete();
		}
		else
		{
			AsyncTask(ENamedThreads::GameThread, MoveTemp(Complete));
		}
	});
}

void FToolsetRegistryToolAdapter::CancelAsync(const FModelContextProtocolToolRequestId& RequestId)
{
	check(IsInGameThread());
	TSharedPtr<UE::Tasks::FCancellationToken> CancellationSource;
	if (CancellationSources.RemoveAndCopyValue(RequestId, CancellationSource) && CancellationSource.IsValid())
	{
		CancellationSource->Cancel();
	}
}

int32 FToolsetRegistryToolAdapterManager::RegisterToolsFromSchema(const FString& ToolsetName, const UE::ToolsetRegistry::FToolsetJsonSchema& Schema, bool bRegisterAsAdapter)
{
	FCachedToolsetSchema& CachedSchema = CachedToolsetSchemas.FindOrAdd(ToolsetName);
	CachedSchema.Source = Schema.GetJsonObject();
	CachedSchema.OutputSchemas.Reset();
	IModelContextProtocolModule* const Module = bRegisterAsAdapter ? IModelContextProtocolModule::Get() : nullptr;
	if (bRegisterAsAdapter && !Module)
	{
		return 0;
	}

	const TSharedPtr<FJsonObject>& ToolsetSchema = Schema.GetJsonObject();
	if (!ToolsetSchema.IsValid())
	{
		return 0;
	}

	const TArray<TSharedPtr<FJsonValue>>* ToolsField = nullptr;
	if (!ToolsetSchema->TryGetArrayField(TEXT("tools"), ToolsField) || !ToolsField)
	{
		return 0;
	}

	TArray<TSharedRef<FToolsetRegistryToolAdapter>> AdaptersToRegister;
	for (const TSharedPtr<FJsonValue>& ToolValue : *ToolsField)
	{
		const TSharedPtr<FJsonObject>& ToolJsonObject = ToolValue->AsObject();
		if (!ToolJsonObject.IsValid())
		{
			continue;
		}

		FString ToolName;
		ToolJsonObject->TryGetStringField(TEXT("name"), ToolName);
		if (ToolName.IsEmpty())
		{
			continue;
		}

		TSharedPtr<FJsonObject> OutputSchema;
		const TSharedPtr<FJsonObject>* OutputSchemaField = nullptr;
		if (ToolJsonObject->TryGetObjectField(TEXT("outputSchema"), OutputSchemaField) && OutputSchemaField)
		{
			OutputSchema = *OutputSchemaField;
		}

		// Cache under the canonical qualified name regardless of whether the manifest's `name` is bare or already qualified.
		const FString QualifiedName = ToolName.Contains(TEXT(".")) ? ToolName : (ToolsetName + TEXT(".") + ToolName);
		const TValueOrError<UE::ToolsetRegistry::FToolDescriptor, FString> Descriptor = UE::ToolsetRegistry::FToolDescriptor::FromString(QualifiedName, false);
		if (!Descriptor.HasError())
		{
			const FString& OwnerName = Descriptor.GetValue().ToolsetName;
			if (Algo::Compare(MakeStringView(OwnerName), MakeStringView(ToolsetName)))
			{
				CachedSchema.OutputSchemas.FindOrAdd(QualifiedName, OutputSchema);
			}
			else if (OwnerName.Equals(ToolsetName, ESearchCase::IgnoreCase))
			{
				UE_LOGF(LogModelContextProtocol, Verbose, "Ignoring tool '%ls' because its toolset prefix differs in case from '%ls'.", *UE::ModelContextProtocol::EscapeControlCharactersForLog(ToolName), *UE::ModelContextProtocol::EscapeControlCharactersForLog(ToolsetName));
				continue;
			}
		}

		if (!bRegisterAsAdapter)
		{
			continue;
		}

		FString ToolDescription;
		ToolJsonObject->TryGetStringField(TEXT("description"), ToolDescription);

		TSharedPtr<FJsonObject> InputSchema;
		const TSharedPtr<FJsonObject>* InputSchemaField = nullptr;
		if (ToolJsonObject->TryGetObjectField(TEXT("inputSchema"), InputSchemaField) && InputSchemaField)
		{
			InputSchema = *InputSchemaField;
		}

		TSharedPtr<FJsonObject> Annotations;
		const TSharedPtr<FJsonObject>* AnnotationsField = nullptr;
		if (ToolJsonObject->TryGetObjectField(TEXT("annotations"), AnnotationsField) && AnnotationsField)
		{
			Annotations = UE::ModelContextProtocol::Private::AddReadOnlyHint(*AnnotationsField);
		}

		AdaptersToRegister.Add(MakeShared<FToolsetRegistryToolAdapter>(ToolName, ToolDescription, InputSchema, OutputSchema, Annotations));
	}

	int32 RegisteredCount = 0;
	for (const TSharedRef<FToolsetRegistryToolAdapter>& Adapter : AdaptersToRegister)
	{
		// The tool list callback can retire this adapter before AddTool returns.
		RegisteredAdapters.FindOrAdd(ToolsetName).Add(Adapter);
		const bool bAdded = Module->AddTool(Adapter);
		TArray<TSharedRef<FToolsetRegistryToolAdapter>>* CurrentAdapters = RegisteredAdapters.Find(ToolsetName);
		if (!CurrentAdapters || CurrentAdapters->IsEmpty() || CurrentAdapters->Last() != Adapter)
		{
			break;
		}
		if (bAdded)
		{
			++RegisteredCount;
		}
		else
		{
			CurrentAdapters->Pop(EAllowShrinking::No);
			if (CurrentAdapters->IsEmpty())
			{
				RegisteredAdapters.Remove(ToolsetName);
			}
		}
	}

	return RegisteredCount;
}

void FToolsetRegistryToolAdapterManager::Initialize()
{
	FModuleManager::Get().LoadModule(TEXT("ToolsetRegistry"));

	//build bridge for any tools already in the toolset registry
	RegisterTools();

	//rebuild bridge when mcp refreshes
	if (IModelContextProtocolModule* Module = IModelContextProtocolModule::Get())
	{
		OnRefreshToolsHandle = Module->OnRefreshTools().AddLambda([this]()
		{
			RegisterTools();
		});

		//forward toolset registry instructions to mcp initialize
		OnGatherInstructionsHandle = Module->OnGatherInstructions().AddLambda([](TArray<FString>& OutInstructions)
		{
			if (const UE::ToolsetRegistry::FToolsetRegistry* ToolsetRegistry = UE::ModelContextProtocol::Private::GetToolsetRegistry())
			{
				OutInstructions.Append(ToolsetRegistry->GatherInstructions());
			}
		});
	}

	//when new tools are added to toolset registry, rebuild bridge
	if (UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get())
	{
		OnToolsetRegisteredHandle = Registry->OnToolsetRegistryChanged().AddLambda(
			[this](UE::ToolsetRegistry::EToolsetRegistryChange, TConstArrayView<FString> ToolsetNames)
		{
			HandleRegistryChange(ToolsetNames);
			NotifyClientsToolsListChanged();
		});
	}
	else
	{
		UE_LOGF(LogModelContextProtocol, Warning,
			"ToolsetRegistry unavailable during MCP adapter initialization; OnToolsetRegistered subscription not bound, toolset tools will not surface to MCP.");
	}

	//when tool-search mode flips, rebuild bridge
	OnToolSearchEnabledChangedHandle = UE::ModelContextProtocol::OnToolSearchEnabledChanged().AddLambda([this]()
	{
		RegisterTools();
	});
}

void FToolsetRegistryToolAdapterManager::Shutdown()
{
	if (IModelContextProtocolModule* Module = IModelContextProtocolModule::Get())
	{
		Module->OnRefreshTools().Remove(OnRefreshToolsHandle);
		Module->OnGatherInstructions().Remove(OnGatherInstructionsHandle);
	}
	OnRefreshToolsHandle.Reset();
	OnGatherInstructionsHandle.Reset();

	if (UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get())
	{
		Registry->OnToolsetRegistryChanged().Remove(OnToolsetRegisteredHandle);
	}
	OnToolsetRegisteredHandle.Reset();

	UE::ModelContextProtocol::OnToolSearchEnabledChanged().Remove(OnToolSearchEnabledChangedHandle);
	OnToolSearchEnabledChangedHandle.Reset();

	DeregisterTools(/*bBroadcast=*/false);
}

void FToolsetRegistryToolAdapterManager::RegisterTools()
{
	DeregisterTools(false);

	UE::ToolsetRegistry::FToolsetRegistry* ToolsetRegistry = UE::ModelContextProtocol::Private::GetToolsetRegistry();
	if (!ToolsetRegistry)
	{
		return;
	}

	IModelContextProtocolModule* Module = IModelContextProtocolModule::Get();
	if (!Module)
	{
		return;
	}

	const bool bToolSearch = UE::ModelContextProtocol::IsToolSearchEnabled();

	// Eager tool list callbacks can replace a provider while we register its adapters.
	TArray<FString> ToolsetNames;
	ToolsetRegistry->ForEachToolset([&ToolsetNames](const FString& ToolsetName, const UE::ToolsetRegistry::FToolset&)
	{
		ToolsetNames.Add(ToolsetName);
	});
	for (const FString& ToolsetName : ToolsetNames)
	{
		if (CachedToolsetSchemas.Contains(ToolsetName))
		{
			continue;
		}
		const TSharedPtr<UE::ToolsetRegistry::FToolset> Current = ToolsetRegistry->Find(ToolsetName);
		if (Current.IsValid() && Algo::Compare(MakeStringView(Current->GetToolsetName()), MakeStringView(ToolsetName)) && UE::ModelContextProtocol::Private::IsOfferedToClients(*Current))
		{
			RegisterToolsFromSchema(ToolsetName, Current->GetJsonSchema(), /*bRegisterAsAdapter=*/!bToolSearch);
		}
	}

	if (bToolSearch)
	{
		// Tool-search mode: register only the discovery and dispatch meta-tools; toolset tools are never registered as native MCP tools.
		auto RegisterMetaTool = [Module, this](const TSharedRef<IModelContextProtocolTool>& Tool)
		{
			if (Module->AddTool(Tool))
			{
				MetaTools.Add(Tool);
			}
		};

		RegisterMetaTool(MakeShared<FListToolsetsTool>(FListToolsetsDelegate([this]()
		{
			return GetToolsetCatalogText();
		})));

		RegisterMetaTool(MakeShared<FDescribeToolsetsTool>(FDescribeToolsetsDelegate([this](const TArray<FString>& ToolsetNames, bool bIncludeSchemas)
		{
			return GetToolsetSchemas(ToolsetNames, bIncludeSchemas);
		})));

		RegisterMetaTool(MakeShared<FDescribeToolsTool>(FDescribeToolsDelegate([this](const TArray<FString>& ToolNames)
		{
			return GetToolDescriptors(ToolNames);
		})));

		RegisterMetaTool(MakeShared<FCallTool>(FResolveToolsetToolDelegate([this](const FString& ToolsetName, const FString& ToolName, FString& OutError)
		{
			return ResolveToolsetTool(ToolsetName, ToolName, OutError);
		})));

		int32 ToolsetCount = 0;
		ToolsetRegistry->ForEachToolset([&ToolsetCount](const FString&, const UE::ToolsetRegistry::FToolset& Toolset)
		{
			if (UE::ModelContextProtocol::Private::IsOfferedToClients(Toolset))
			{
				ToolsetCount++;
			}
		});

		UE_LOGF(LogModelContextProtocol, Log, "Tool search enabled: registered %d meta-tools (%d toolsets discoverable via list_toolsets)", MetaTools.Num(), ToolsetCount);
	}
	else
	{
		int32 AdapterCount = 0;
		for (const TPair<FString, TArray<TSharedRef<FToolsetRegistryToolAdapter>>>& Registered : RegisteredAdapters)
		{
			AdapterCount += Registered.Value.Num();
		}
		UE_LOGF(LogModelContextProtocol, Log, "Tool search disabled: registered %d ToolsetRegistry tool adapters", AdapterCount);
	}
}

void FToolsetRegistryToolAdapterManager::HandleRegistryChange(TConstArrayView<FString> ToolsetNames)
{
	UE::ToolsetRegistry::FToolsetRegistry* ToolsetRegistry = UE::ModelContextProtocol::Private::GetToolsetRegistry();
	const bool bToolSearch = UE::ModelContextProtocol::IsToolSearchEnabled();
	for (const FString& ToolsetName : ToolsetNames)
	{
		// Read the registry rather than trusting the change: an earlier listener can change the registry before this
		// one sees the broadcast, and re-reading it makes a late or repeated change harmless.
		RemoveToolset(ToolsetName);
		const TSharedPtr<UE::ToolsetRegistry::FToolset> Current = ToolsetRegistry ? ToolsetRegistry->Find(ToolsetName) : nullptr;
		if (Current.IsValid() && Algo::Compare(MakeStringView(Current->GetToolsetName()), MakeStringView(ToolsetName)) && UE::ModelContextProtocol::Private::IsOfferedToClients(*Current))
		{
			RegisterToolsFromSchema(ToolsetName, Current->GetJsonSchema(), /*bRegisterAsAdapter=*/!bToolSearch);
		}
	}
}

void FToolsetRegistryToolAdapterManager::RemoveToolset(const FString& ToolsetName)
{
	CachedToolsetSchemas.Remove(ToolsetName);
	TArray<TSharedRef<FToolsetRegistryToolAdapter>> Adapters;
	RegisteredAdapters.RemoveAndCopyValue(ToolsetName, Adapters);
	if (IModelContextProtocolModule* Module = IModelContextProtocolModule::Get())
	{
		for (const TSharedRef<FToolsetRegistryToolAdapter>& Adapter : Adapters)
		{
			Module->RemoveTool(Adapter);
		}
	}
}

void FToolsetRegistryToolAdapterManager::DeregisterTools(bool bBroadcast)
{
	if (IModelContextProtocolModule* Module = IModelContextProtocolModule::Get())
	{
		for (const TPair<FString, TArray<TSharedRef<FToolsetRegistryToolAdapter>>>& Registered : RegisteredAdapters)
		{
			for (const TSharedRef<FToolsetRegistryToolAdapter>& Adapter : Registered.Value)
			{
				Module->RemoveTool(Adapter);
			}
		}

		for (const TSharedRef<IModelContextProtocolTool>& Tool : MetaTools)
		{
			Module->RemoveTool(Tool);
		}
	}

	RegisteredAdapters.Reset();
	MetaTools.Reset();
	CachedToolsetSchemas.Reset();

	if (bBroadcast)
	{
		NotifyClientsToolsListChanged();
	}
}

void FToolsetRegistryToolAdapterManager::NotifyClientsToolsListChanged()
{
	if (IModelContextProtocolModule* const Module = IModelContextProtocolModule::Get())
	{
		if (FModelContextProtocolServer* const Server = Module->GetServer())
		{
			Server->ScheduleToolsListChangedBroadcast();
		}
	}
}

TSharedPtr<IModelContextProtocolTool> FToolsetRegistryToolAdapterManager::ResolveToolsetTool(const FString& ToolsetName, const FString& ToolName, FString& OutError)
{
	const FString QualifiedName = UE::ToolsetRegistry::FToolDescriptor::MakeQualifiedName(ToolsetName, ToolName);
	// Resolved as absent when it is not ours to offer, which is also how it reads in the
	// catalog: a name reached by guessing rather than by listing gets the same answer.
	UE::ToolsetRegistry::FToolsetRegistry* ToolsetRegistry = UE::ModelContextProtocol::Private::GetToolsetRegistry();
	const TSharedPtr<UE::ToolsetRegistry::FToolset> Toolset = ToolsetRegistry ? ToolsetRegistry->Find(ToolsetName) : nullptr;
	if (!Toolset.IsValid() || !Algo::Compare(MakeStringView(Toolset->GetToolsetName()), MakeStringView(ToolsetName)) || !UE::ModelContextProtocol::Private::IsOfferedToClients(*Toolset))
	{
		OutError = ToolsetRegistry ? UE::ModelContextProtocol::Private::FormatUnknownToolset(*ToolsetRegistry, ToolsetName) : TEXT("ToolsetRegistry not available.");
		return nullptr;
	}

	// Providers can replace their catalog without requesting an MCP rebuild.
	const UE::ToolsetRegistry::FToolsetJsonSchema Schema = Toolset->GetJsonSchema();
	const FCachedToolsetSchema* CachedSchema = CachedToolsetSchemas.Find(ToolsetName);
	if (!CachedSchema || CachedSchema->Source != Schema.GetJsonObject())
	{
		RegisterToolsFromSchema(ToolsetName, Schema, false);
		CachedSchema = CachedToolsetSchemas.Find(ToolsetName);
	}
	const TSharedPtr<FJsonObject>* OutputSchema = CachedSchema->OutputSchemas.Find(QualifiedName);
	if (!OutputSchema)
	{
		return nullptr;
	}
	return MakeShared<FToolsetRegistryToolAdapter>(QualifiedName, FString(), nullptr, *OutputSchema, nullptr, false);
}

FString FToolsetRegistryToolAdapterManager::GetToolsetCatalogText() const
{
	UE::ToolsetRegistry::FToolsetRegistry* ToolsetRegistry = UE::ModelContextProtocol::Private::GetToolsetRegistry();
	if (!ToolsetRegistry)
	{
		return FString();
	}

	FString Result;
	ToolsetRegistry->ForEachToolset(
		[&Result](const FString& Name, const UE::ToolsetRegistry::FToolset& Toolset)
		{
			if (!UE::ModelContextProtocol::Private::IsOfferedToClients(Toolset))
			{
				return;
			}
			Result += FString::Printf(TEXT("- %s"), *Name);
			FString Description = Toolset.GetToolsetDescription();
			if (!Description.IsEmpty())
			{
				Result += FString::Printf(TEXT(": %s"), *Description);
			}
			Result += TEXT("\n");
		});
	return Result;
}

TValueOrError<TSharedPtr<FJsonObject>, FString> FToolsetRegistryToolAdapterManager::GetToolsetSchema(const FString& ToolsetName) const
{
	UE::ToolsetRegistry::FToolsetRegistry* ToolsetRegistry = UE::ModelContextProtocol::Private::GetToolsetRegistry();
	if (!ToolsetRegistry)
	{
		return MakeError(TEXT("ToolsetRegistry not available."));
	}

	// Answered as absent when it is not ours to offer, which is also how it reads in the
	// catalog: a name reached by guessing rather than by listing gets the same answer.
	TSharedPtr<UE::ToolsetRegistry::FToolset> Toolset = ToolsetRegistry->Find(ToolsetName);
	if (!Toolset.IsValid() || !Algo::Compare(MakeStringView(Toolset->GetToolsetName()), MakeStringView(ToolsetName)) || !UE::ModelContextProtocol::Private::IsOfferedToClients(*Toolset))
	{
		return MakeError(UE::ModelContextProtocol::Private::FormatUnknownToolset(*ToolsetRegistry, ToolsetName));
	}

	const TSharedPtr<FJsonObject> Schema = Toolset->GetJsonSchema().GetJsonObject();
	if (!Schema.IsValid())
	{
		return MakeError(FString::Printf(TEXT("Toolset '%s' has no schema."), *ToolsetName));
	}
	return MakeValue(Schema);
}

FDescribeResults FToolsetRegistryToolAdapterManager::GetToolsetSchemas(const TArray<FString>& ToolsetNames, bool bIncludeSchemas) const
{
	FDescribeResults Results;
	for (const FString& ToolsetName : ToolsetNames)
	{
		if (Results.Contains(ToolsetName))
		{
			continue;
		}
		TValueOrError<TSharedPtr<FJsonObject>, FString> Result = GetToolsetSchema(ToolsetName);
		if (Result.HasError())
		{
			Results.Add(ToolsetName, MakeError(Result.GetError()));
			continue;
		}
		const TSharedPtr<FJsonObject> SourceToolsetSchema = Result.GetValue();
		const TSharedPtr<FJsonObject> ToolsetSchema = MakeShared<FJsonObject>();
		ToolsetSchema->Values = SourceToolsetSchema->Values;
		const TArray<TSharedPtr<FJsonValue>>* SourceTools = nullptr;
		if (SourceToolsetSchema->TryGetArrayField(TEXT("tools"), SourceTools) && SourceTools)
		{
			TArray<TSharedPtr<FJsonValue>> Tools;
			Tools.Reserve(SourceTools->Num());
			for (const TSharedPtr<FJsonValue>& Tool : *SourceTools)
			{
				const TSharedPtr<FJsonObject>* SourceTool = nullptr;
				if (!Tool.IsValid() || !Tool->TryGetObject(SourceTool) || !SourceTool || !SourceTool->IsValid())
				{
					Tools.Add(Tool);
					continue;
				}
				FString Name;
				if ((*SourceTool)->TryGetStringField(TEXT("name"), Name))
				{
					const TValueOrError<UE::ToolsetRegistry::FToolDescriptor, FString> Descriptor = UE::ToolsetRegistry::FToolDescriptor::FromString(Name, false);
					if (!Descriptor.HasError() && Descriptor.GetValue().ToolsetName.Equals(ToolsetName, ESearchCase::IgnoreCase) && !Algo::Compare(MakeStringView(Descriptor.GetValue().ToolsetName), MakeStringView(ToolsetName)))
					{
						UE_LOGF(LogModelContextProtocol, Verbose, "Ignoring tool '%ls' because its toolset prefix differs in case from '%ls'.", *UE::ModelContextProtocol::EscapeControlCharactersForLog(Name), *UE::ModelContextProtocol::EscapeControlCharactersForLog(ToolsetName));
						continue;
					}
				}
				Tools.Add(MakeShared<FJsonValueObject>(UE::ModelContextProtocol::Private::CopyToolDescriptor(*SourceTool, ToolsetName, bIncludeSchemas)));
			}
			ToolsetSchema->SetArrayField(TEXT("tools"), MoveTemp(Tools));
		}
		Results.Add(ToolsetName, MakeValue(ToolsetSchema));
	}
	return Results;
}

FDescribeResults FToolsetRegistryToolAdapterManager::GetToolDescriptors(const TArray<FString>& ToolNames) const
{
	FDescribeResults Results;
	struct FRequestedToolset
	{
		TSharedPtr<UE::ToolsetRegistry::FToolset> Toolset;
		UE::ModelContextProtocol::Private::FToolNameSet Names;
	};
	UE::ModelContextProtocol::Private::TToolNameMap<FRequestedToolset> ToolNamesByToolset;
	UE::ToolsetRegistry::FToolsetRegistry* ToolsetRegistry = UE::ModelContextProtocol::Private::GetToolsetRegistry();
	IModelContextProtocolModule* Module = IModelContextProtocolModule::Get();
	const auto AddNativeDescriptor = [&Results](const FString& ToolName, const TSharedPtr<IModelContextProtocolTool>& Tool)
	{
		const TSharedPtr<FJsonObject> Descriptor = MakeShared<FJsonObject>();
		Descriptor->SetStringField(TEXT("name"), Tool->GetName());
		const FString Description = Tool->GetDescription();
		if (!Description.IsEmpty())
		{
			Descriptor->SetStringField(TEXT("description"), Description);
		}
		Descriptor->SetObjectField(TEXT("inputSchema"), Tool->GetInputJsonSchema());
		if (const TSharedPtr<FJsonObject> OutputSchema = Tool->GetOutputJsonSchema())
		{
			Descriptor->SetObjectField(TEXT("outputSchema"), OutputSchema);
		}
		if (const TSharedPtr<FJsonObject> Annotations = Tool->GetAnnotations())
		{
			Descriptor->SetObjectField(TEXT("annotations"), Annotations);
		}
		Results.Add(ToolName, MakeValue(Descriptor));
	};
	for (const FString& ToolName : ToolNames)
	{
		FString ToolsetName;
		ToolName.Split(TEXT("."), &ToolsetName, nullptr, ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		if (FRequestedToolset* Requested = ToolNamesByToolset.Find(ToolsetName))
		{
			Requested->Names.Add(ToolName);
			continue;
		}
		const TSharedPtr<UE::ToolsetRegistry::FToolset> Toolset = !ToolsetName.IsEmpty() && ToolsetRegistry ? ToolsetRegistry->FindRegistered(ToolsetName) : nullptr;
		if (Toolset.IsValid() && Algo::Compare(MakeStringView(Toolset->GetToolsetName()), MakeStringView(ToolsetName)))
		{
			FRequestedToolset& Requested = ToolNamesByToolset.Add(ToolsetName);
			Requested.Toolset = Toolset;
			Requested.Names.Add(ToolName);
			continue;
		}
		if (Results.Contains(ToolName))
		{
			continue;
		}
		const TSharedPtr<IModelContextProtocolTool> Tool = Module ? Module->FindTool(ToolName) : nullptr;
		if (Tool.IsValid())
		{
			AddNativeDescriptor(ToolName, Tool);
		}
		else
		{
			Results.Add(ToolName, MakeError(FString::Printf(TEXT("Tool '%s' not found."), *ToolName)));
		}
	}
	for (const auto& [ToolsetName, Requested] : ToolNamesByToolset)
	{
		const UE::ModelContextProtocol::Private::FToolNameSet& RequestedNames = Requested.Names;
		TValueOrError<TSharedPtr<FJsonObject>, FString> Result = GetToolsetSchema(ToolsetName);
		const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
		if (Result.HasValue() && Result.GetValue()->TryGetArrayField(TEXT("tools"), Tools) && Tools)
		{
			for (const TSharedPtr<FJsonValue>& Tool : *Tools)
			{
				const TSharedPtr<FJsonObject>* SourceTool = nullptr;
				FString Name;
				if (!Tool.IsValid() || !Tool->TryGetObject(SourceTool) || !SourceTool || !SourceTool->IsValid() || !(*SourceTool)->TryGetStringField(TEXT("name"), Name))
				{
					continue;
				}
				const FString QualifiedName = Name.Contains(TEXT(".")) ? Name : ToolsetName + TEXT(".") + Name;
				const FString* RequestedName = RequestedNames.Find(QualifiedName);
				if (!RequestedName || Results.Contains(*RequestedName))
				{
					continue;
				}
				const TSharedPtr<FJsonObject> Descriptor = UE::ModelContextProtocol::Private::CopyToolDescriptor(*SourceTool, ToolsetName, true);
				Descriptor->SetStringField(TEXT("name"), QualifiedName);
				const TSharedPtr<FJsonObject>* Annotations = nullptr;
				if (Descriptor->TryGetObjectField(TEXT("annotations"), Annotations) && Annotations)
				{
					Descriptor->SetObjectField(TEXT("annotations"), UE::ModelContextProtocol::Private::AddReadOnlyHint(*Annotations));
				}
				Results.Add(*RequestedName, MakeValue(Descriptor));
			}
		}
		for (const FString& ToolName : RequestedNames)
		{
			if (!Results.Contains(ToolName))
			{
				if (const TSharedPtr<IModelContextProtocolTool> Tool = Module ? Module->FindTool(ToolName) : nullptr)
				{
					// Filtered registry names must not fall through to an exact native collision.
					if (!Requested.Toolset->HasRegisteredToolName(ToolName))
					{
						AddNativeDescriptor(ToolName, Tool);
						continue;
					}
				}
				Results.Add(ToolName, MakeError(FString::Printf(TEXT("Tool '%s' not found."), *ToolName)));
			}
		}
	}
	return Results;
}
