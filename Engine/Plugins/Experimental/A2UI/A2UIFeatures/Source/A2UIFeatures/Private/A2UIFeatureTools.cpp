// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIFeatureTools.h"

#include "A2UIFeatureFactory.h"
#include "A2UIFeatureRegistry.h"
#include "A2UISpaces.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "ModelContextProtocolSession.h"
#include "ModelContextProtocolToolResults.h"
#include "Policies/PrettyJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "TedsFeatureOrchestratorSpaces.h"

namespace UE::A2UIFeatures
{

using namespace UE::Editor::DataStorage::FeatureOrchestrator;

namespace Tools
{
	/** A tool whose work runs on the game thread, where the files, the registry and the data models are. */
	struct FTool final : IModelContextProtocolTool
	{
		FString Name;
		FString Description;
		TFunction<TSharedPtr<FJsonObject>()> MakeSchema;
		bool bReadOnly = true;
		TFunction<FModelContextProtocolToolResult(const FJsonObject&)> Execute;

		virtual FString GetName() const override { return Name; }
		virtual FString GetDescription() const override { return Description; }
		virtual TSharedPtr<FJsonObject> GetInputJsonSchema() const override { return MakeSchema(); }

		virtual TSharedPtr<FJsonObject> GetAnnotations() const override
		{
			const TSharedRef<FJsonObject> Annotations = MakeShared<FJsonObject>();
			Annotations->SetStringField(TEXT("accessMode"), bReadOnly ? TEXT("read") : TEXT("write"));
			if (bReadOnly)
			{
				Annotations->SetBoolField(TEXT("readOnlyHint"), true);
			}
			return Annotations;
		}

		virtual void RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, const FResultCallback& OnComplete) override
		{
			const TSharedRef<FJsonObject> Arguments = Params.IsValid() ? Params.ToSharedRef() : MakeShared<FJsonObject>();
			UE::A2UI::RunOnGameThread([Execute = Execute, Arguments, OnComplete]()
			{
				OnComplete(Execute(*Arguments));
			});
		}

		virtual void RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, UE::ModelContextProtocol::EProtocolVersion Version, const FResultCallback& OnComplete) override
		{
			RunAsync(RequestId, Params, OnComplete);
		}
	};

	TSharedRef<FJsonObject> MakeStringSchema(const FString& Description)
	{
		const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("type"), TEXT("string"));
		Schema->SetStringField(TEXT("description"), Description);
		return Schema;
	}

	TSharedRef<FJsonObject> MakeObjectPropertySchema(const FString& Description)
	{
		const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("type"), TEXT("object"));
		Schema->SetStringField(TEXT("description"), Description);
		return Schema;
	}

	struct FProperty
	{
		FString Name;
		TSharedRef<FJsonObject> Schema;
	};

	TSharedPtr<FJsonObject> MakeObjectSchema(const TArray<FProperty>& Properties, const TArray<FString>& Required)
	{
		const TSharedRef<FJsonObject> PropertiesObject = MakeShared<FJsonObject>();
		for (const FProperty& Property : Properties)
		{
			PropertiesObject->SetObjectField(Property.Name, Property.Schema);
		}

		TArray<TSharedPtr<FJsonValue>> RequiredValues;
		for (const FString& Name : Required)
		{
			RequiredValues.Add(MakeShared<FJsonValueString>(Name));
		}

		const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("type"), TEXT("object"));
		Schema->SetObjectField(TEXT("properties"), PropertiesObject);
		Schema->SetArrayField(TEXT("required"), RequiredValues);
		return Schema;
	}

	FString DescribeSurfaces()
	{
		TArray<FString> Names;
		for (const FName SurfaceId : GetSurfaceIds())
		{
			Names.Add(SurfaceId.ToString());
		}
		return Names.IsEmpty() ? FString(TEXT("none registered")) : FString::Join(Names, TEXT(", "));
	}

	TSharedRef<FJsonObject> MakeSurfaceIdSchema()
	{
		return MakeStringSchema(FString::Printf(TEXT("The A2UI surface whose features and spaces these are, one of: %s."), *DescribeSurfaces()));
	}

	FModelContextProtocolToolResult MakeJsonResult(const TSharedRef<FJsonObject>& Object)
	{
		FString Text;
		const TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(Object, Writer);
		return UE::ModelContextProtocol::MakeTextResult(Text);
	}

	/** The surface argument, when it names a surface with features. */
	TOptional<FName> FindSurface(const FJsonObject& Arguments, const TCHAR* ToolName, FString& OutError)
	{
		FString SurfaceId;
		if (!Arguments.TryGetStringField(TEXT("surfaceId"), SurfaceId) || SurfaceId.IsEmpty())
		{
			OutError = FString::Printf(TEXT("%s needs surfaceId."), ToolName);
			return {};
		}
		if (!IsSurfaceRegistered(FName(*SurfaceId)))
		{
			OutError = FString::Printf(TEXT("No surface '%s' has features and spaces; the ones that do are: %s."), *SurfaceId, *DescribeSurfaces());
			return {};
		}
		return FName(*SurfaceId);
	}

	TArray<TSharedPtr<FJsonValue>> GetArray(const FJsonObject& Object, const TCHAR* Field)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		return Object.TryGetArrayField(Field, Values) ? *Values : TArray<TSharedPtr<FJsonValue>>();
	}

	/** What is wrong with a feature definition: tabs without an id or a root, roots that aren't among its components. */
	FString ValidateFeature(const FJsonObject& Definition)
	{
		TArray<FString> Problems;
		TSet<FString> ComponentIds;
		for (const TSharedPtr<FJsonValue>& Value : GetArray(Definition, TEXT("components")))
		{
			const TSharedPtr<FJsonObject>* Component = nullptr;
			FString Id;
			if (Value.IsValid() && Value->TryGetObject(Component) && (*Component)->TryGetStringField(TEXT("id"), Id))
			{
				if (ComponentIds.Contains(Id))
				{
					Problems.Add(FString::Printf(TEXT("component id '%s' is used twice"), *Id));
				}
				ComponentIds.Add(Id);
			}
			else
			{
				Problems.Add(TEXT("a component is not an object with an id"));
			}
		}

		TSet<FString> TabIds;
		for (const TSharedPtr<FJsonValue>& Value : GetArray(Definition, TEXT("tabs")))
		{
			const TSharedPtr<FJsonObject>* Tab = nullptr;
			FString Id;
			FString Root;
			if (!Value.IsValid() || !Value->TryGetObject(Tab) || !(*Tab)->TryGetStringField(TEXT("id"), Id) || !(*Tab)->TryGetStringField(TEXT("root"), Root))
			{
				Problems.Add(TEXT("a tab is not an object with an id and a root"));
				continue;
			}
			if (TabIds.Contains(Id))
			{
				Problems.Add(FString::Printf(TEXT("tab id '%s' is used twice"), *Id));
			}
			TabIds.Add(Id);
			if (!ComponentIds.Contains(Root))
			{
				Problems.Add(FString::Printf(TEXT("tab '%s' draws '%s', which is not one of the components"), *Id, *Root));
			}
		}
		return FString::Join(Problems, TEXT("\n"));
	}

	TSharedRef<FJsonObject> SummarizeFeature(const FFeatureDocument& Document, const UE::A2UI::IA2UISurfaceProvider* Provider, const FString& Key)
	{
		const TSharedRef<FJsonObject>& Definition = Document.GetDefinition();
		const TSharedRef<FJsonObject> Summary = MakeShared<FJsonObject>();
		Summary->SetStringField(TEXT("id"), Document.GetFeatureId().ToString());
		FString DisplayName;
		Definition->TryGetStringField(TEXT("displayName"), DisplayName);
		Summary->SetStringField(TEXT("displayName"), DisplayName);
		Summary->SetStringField(TEXT("file"), Document.GetFilename());
		Summary->SetBoolField(TEXT("published"), Document.IsPublished());

		TArray<TSharedPtr<FJsonValue>> Tabs;
		for (const TSharedPtr<FJsonValue>& Value : GetArray(*Definition, TEXT("tabs")))
		{
			const TSharedPtr<FJsonObject>* Tab = nullptr;
			if (Value.IsValid() && Value->TryGetObject(Tab))
			{
				const TSharedRef<FJsonObject> TabSummary = MakeShared<FJsonObject>();
				for (const TCHAR* Field : { TEXT("id"), TEXT("title"), TEXT("root") })
				{
					FString FieldValue;
					if ((*Tab)->TryGetStringField(Field, FieldValue))
					{
						TabSummary->SetStringField(Field, FieldValue);
					}
				}
				Tabs.Add(MakeShared<FJsonValueObject>(TabSummary));
			}
		}
		Summary->SetArrayField(TEXT("tabs"), Tabs);

		TArray<TSharedPtr<FJsonValue>> Menus;
		for (const TSharedPtr<FJsonValue>& Value : GetArray(*Definition, TEXT("menus")))
		{
			const TSharedPtr<FJsonObject>* Menu = nullptr;
			FString Label;
			if (Value.IsValid() && Value->TryGetObject(Menu) && (*Menu)->TryGetStringField(TEXT("label"), Label))
			{
				Menus.Add(MakeShared<FJsonValueString>(Label));
			}
		}
		Summary->SetArrayField(TEXT("menus"), Menus);

		const TSharedPtr<FJsonObject>* Toolbar = nullptr;
		const TSharedRef<FJsonObject> ToolbarSummary = MakeShared<FJsonObject>();
		if (Definition->TryGetObjectField(TEXT("toolbar"), Toolbar))
		{
			// The number of entries for each location the feature adds to.
			for (const TPair<FJsonObject::FStringType, TSharedPtr<FJsonValue>>& Location : (*Toolbar)->Values)
			{
				const TSharedPtr<FJsonObject>* Placed = nullptr;
				const int32 Count = Location.Value.IsValid() && Location.Value->TryGetObject(Placed) ? GetArray(**Placed, TEXT("items")).Num() : GetArray(**Toolbar, *Location.Key).Num();
				ToolbarSummary->SetNumberField(Location.Key, Count);
			}
		}
		Summary->SetObjectField(TEXT("toolbar"), ToolbarSummary);

		if (Provider && !Key.IsEmpty())
		{
			Summary->SetBoolField(TEXT("available"), EvaluateCondition(Definition->TryGetField(TEXT("available")), *Provider, Key, true));
		}
		return Summary;
	}

	TSharedRef<FJsonObject> SummarizeSpace(const FSpaceEntry& Entry)
	{
		const FFeatureSpaceDefinition& Space = Entry.Definition;
		const TSharedRef<FJsonObject> Summary = MakeShared<FJsonObject>();
		Summary->SetStringField(TEXT("id"), Space.SpaceId.ToString());
		Summary->SetStringField(TEXT("displayName"), Space.DisplayName.ToString());
		Summary->SetStringField(TEXT("location"), LocationToString(Space.Location));
		if (!Space.BasedOn.IsNone())
		{
			Summary->SetStringField(TEXT("basedOn"), Space.BasedOn.ToString());
		}
		Summary->SetNumberField(TEXT("priority"), Space.Priority);
		Summary->SetStringField(TEXT("source"), Entry.Source);
		return Summary;
	}

	// a2ui_features

	FModelContextProtocolToolResult ListFeatures(const FJsonObject& Arguments)
	{
		FString Error;
		const TOptional<FName> SurfaceId = FindSurface(Arguments, TEXT("a2ui_features"), Error);
		if (!SurfaceId.IsSet())
		{
			return UE::ModelContextProtocol::MakeErrorResult(Error);
		}

		FString Key;
		Arguments.TryGetStringField(TEXT("key"), Key);
		const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(*SurfaceId);

		TArray<TSharedPtr<FJsonValue>> Features;
		for (const TSharedRef<FFeatureDocument>& Document : GetFeatures(*SurfaceId))
		{
			Features.Add(MakeShared<FJsonValueObject>(SummarizeFeature(*Document, Provider.Get(), Key)));
		}

		const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("surfaceId"), SurfaceId->ToString());
		if (!Key.IsEmpty())
		{
			Result->SetStringField(TEXT("key"), Key);
		}
		Result->SetArrayField(TEXT("features"), Features);
		return MakeJsonResult(Result);
	}

	// a2ui_feature

	FModelContextProtocolToolResult ReadFeature(const FJsonObject& Arguments)
	{
		FString Error;
		const TOptional<FName> SurfaceId = FindSurface(Arguments, TEXT("a2ui_feature"), Error);
		if (!SurfaceId.IsSet())
		{
			return UE::ModelContextProtocol::MakeErrorResult(Error);
		}

		FString Id;
		Arguments.TryGetStringField(TEXT("id"), Id);
		const TSharedPtr<FFeatureDocument> Document = Id.IsEmpty() ? nullptr : FindFeature(*SurfaceId, FName(*Id));
		if (!Document.IsValid())
		{
			return UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("'%s' has no feature '%s'; a2ui_features lists them."), *SurfaceId->ToString(), *Id));
		}

		const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("file"), Document->GetFilename());
		Result->SetBoolField(TEXT("published"), Document->IsPublished());
		Result->SetObjectField(TEXT("definition"), Document->GetDefinition());
		return MakeJsonResult(Result);
	}

	// a2ui_publish_feature

	FModelContextProtocolToolResult PublishFeatureTool(const FJsonObject& Arguments)
	{
		FString Error;
		const TOptional<FName> SurfaceId = FindSurface(Arguments, TEXT("a2ui_publish_feature"), Error);
		if (!SurfaceId.IsSet())
		{
			return UE::ModelContextProtocol::MakeErrorResult(Error);
		}

		FString Id;
		if (!Arguments.TryGetStringField(TEXT("id"), Id) || Id.IsEmpty())
		{
			return UE::ModelContextProtocol::MakeErrorResult(TEXT("a2ui_publish_feature needs id."));
		}

		const TSharedPtr<FJsonObject>* Definition = nullptr;
		const bool bRestore = !Arguments.TryGetObjectField(TEXT("definition"), Definition);
		if (!bRestore)
		{
			const FString Problems = ValidateFeature(**Definition);
			if (!Problems.IsEmpty())
			{
				return UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("The feature was not accepted:\n%s"), *Problems));
			}
		}

		const bool bExisted = FindFeature(*SurfaceId, FName(*Id)).IsValid();
		const FString Problems = PublishFeature(*SurfaceId, FName(*Id), bRestore ? TSharedPtr<FJsonObject>() : TSharedPtr<FJsonObject>(MakeShared<FJsonObject>(**Definition)));
		if (!Problems.IsEmpty())
		{
			return UE::ModelContextProtocol::MakeErrorResult(Problems);
		}

		if (bRestore)
		{
			return UE::ModelContextProtocol::MakeTextResult(FindFeature(*SurfaceId, FName(*Id)).IsValid()
				? FString::Printf(TEXT("The published '%s' was removed; the shipped one is back."), *Id)
				: FString::Printf(TEXT("'%s' has no published or shipped feature now."), *Id));
		}
		return UE::ModelContextProtocol::MakeTextResult(bExisted
			? FString::Printf(TEXT("'%s' was published; open editors show it now."), *Id)
			: FString::Printf(TEXT("'%s' was published. It is a new feature, so only editors opened from now on get it."), *Id));
	}

	// a2ui_spaces

	FModelContextProtocolToolResult ListSpaces(const FJsonObject& Arguments)
	{
		FString Error;
		const TOptional<FName> SurfaceId = FindSurface(Arguments, TEXT("a2ui_spaces"), Error);
		if (!SurfaceId.IsSet())
		{
			return UE::ModelContextProtocol::MakeErrorResult(Error);
		}

		TArray<TSharedPtr<FJsonValue>> Spaces;
		for (const FSpaceEntry& Entry : GetSpaces(*SurfaceId))
		{
			Spaces.Add(MakeShared<FJsonValueObject>(SummarizeSpace(Entry)));
		}

		const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("surfaceId"), SurfaceId->ToString());
		Result->SetArrayField(TEXT("spaces"), Spaces);
		return MakeJsonResult(Result);
	}

	// a2ui_space

	FModelContextProtocolToolResult ReadSpace(const FJsonObject& Arguments)
	{
		FString Error;
		const TOptional<FName> SurfaceId = FindSurface(Arguments, TEXT("a2ui_space"), Error);
		if (!SurfaceId.IsSet())
		{
			return UE::ModelContextProtocol::MakeErrorResult(Error);
		}

		FString Id;
		Arguments.TryGetStringField(TEXT("id"), Id);
		FString LocationName;
		Arguments.TryGetStringField(TEXT("location"), LocationName);
		const TOptional<EFeatureSpaceLocation> Location = LocationName.IsEmpty() ? TOptional<EFeatureSpaceLocation>() : LocationFromString(LocationName);

		for (const FSpaceEntry& Entry : GetSpaces(*SurfaceId))
		{
			if (Entry.Definition.SpaceId == FName(*Id) && (!Location.IsSet() || Entry.Definition.Location == *Location))
			{
				const TSharedRef<FJsonObject> Space = WriteSpace(Entry.Definition);
				Space->SetStringField(TEXT("source"), Entry.Source);
				return MakeJsonResult(Space);
			}
		}
		return UE::ModelContextProtocol::MakeErrorResult(FString::Printf(TEXT("'%s' has no space '%s'%s; a2ui_spaces lists them."),
			*SurfaceId->ToString(), *Id, LocationName.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" at %s"), *LocationName)));
	}

	// a2ui_publish_space

	FModelContextProtocolToolResult PublishSpace(const FJsonObject& Arguments)
	{
		FString Error;
		const TOptional<FName> SurfaceId = FindSurface(Arguments, TEXT("a2ui_publish_space"), Error);
		if (!SurfaceId.IsSet())
		{
			return UE::ModelContextProtocol::MakeErrorResult(Error);
		}

		FString LocationName;
		Arguments.TryGetStringField(TEXT("location"), LocationName);
		const TOptional<EFeatureSpaceLocation> Location = LocationFromString(LocationName);
		if (!Location.IsSet() || *Location == EFeatureSpaceLocation::BuiltIn)
		{
			return UE::ModelContextProtocol::MakeErrorResult(TEXT("a2ui_publish_space needs location: user, projectLocal or projectShared."));
		}

		const TSharedPtr<FJsonObject>* SpaceObject = nullptr;
		if (!Arguments.TryGetObjectField(TEXT("space"), SpaceObject))
		{
			FString Id;
			if (!Arguments.TryGetStringField(TEXT("id"), Id) || Id.IsEmpty())
			{
				return UE::ModelContextProtocol::MakeErrorResult(TEXT("a2ui_publish_space needs a space to save, or the id of one to remove."));
			}
			const FString Problems = RemoveSpace(*SurfaceId, FName(*Id), *Location);
			return Problems.IsEmpty()
				? UE::ModelContextProtocol::MakeTextResult(FString::Printf(TEXT("The space '%s' at %s was removed."), *Id, *LocationName))
				: UE::ModelContextProtocol::MakeErrorResult(Problems);
		}

		TOptional<FFeatureSpaceDefinition> Space = ReadSpaceFile(**SpaceObject);
		if (!Space.IsSet())
		{
			return UE::ModelContextProtocol::MakeErrorResult(TEXT("The space was not accepted: it needs an id and a layout, the tab manager's layout JSON or the shorthand {orientation, tabs: [{tab, stack, size, paneSize, active, state, optional}]}."));
		}
		Space->Location = *Location;
		FString BasedOn;
		if ((*SpaceObject)->TryGetStringField(TEXT("basedOn"), BasedOn) && !BasedOn.IsEmpty())
		{
			Space->BasedOn = FName(*BasedOn);
		}

		const FString Problems = SaveSpace(*SurfaceId, *Space);
		return Problems.IsEmpty()
			? UE::ModelContextProtocol::MakeTextResult(FString::Printf(TEXT("The space '%s' was saved at %s; open editors offer it now."), *Space->SpaceId.ToString(), *LocationName))
			: UE::ModelContextProtocol::MakeErrorResult(Problems);
	}

	TSharedRef<IModelContextProtocolTool> MakeTool(const TCHAR* Name, const FString& Description, bool bReadOnly, TFunction<TSharedPtr<FJsonObject>()> MakeSchema, TFunction<FModelContextProtocolToolResult(const FJsonObject&)> Execute)
	{
		const TSharedRef<FTool> Tool = MakeShared<FTool>();
		Tool->Name = Name;
		Tool->Description = Description;
		Tool->bReadOnly = bReadOnly;
		Tool->MakeSchema = MoveTemp(MakeSchema);
		Tool->Execute = MoveTemp(Execute);
		return Tool;
	}
}

TArray<TSharedRef<IModelContextProtocolTool>> MakeTools()
{
	using namespace Tools;

	TArray<TSharedRef<IModelContextProtocolTool>> Result;

	Result.Add(MakeTool(TEXT("a2ui_features"),
		TEXT("Lists the features of an A2UI surface: each is one editor feature (an orchestrator feature factory) with its tabs, menus and toolbar entries, drawn from A2UI components of its own. Given a key, also says whether each is available for it. Read one with a2ui_feature."),
		true,
		[]()
		{
			return MakeObjectSchema({
				{ TEXT("surfaceId"), MakeSurfaceIdSchema() },
				{ TEXT("key"), MakeStringSchema(TEXT("Optional: a key of the surface, such as a Verse class path, to say which features are available for it.")) },
			}, { TEXT("surfaceId") });
		},
		&ListFeatures));

	Result.Add(MakeTool(TEXT("a2ui_feature"),
		TEXT("Reads one feature's definition: {id, displayName, available, relevant, contextualTabs, tabs: [{id, title, tooltip, icon, root, placement}], menus, toolbar: {<location>: [items] | {section, label, insert: {name, position: before | after | first | last}, items}}, components}. A toolbar location is a name the surface's editor gives one of its toolbars; its authoring guide lists them. Its components bind to the surface's data model and run its actions, as a2ui://<surfaceId>/authoring describes."),
		true,
		[]()
		{
			return MakeObjectSchema({
				{ TEXT("surfaceId"), MakeSurfaceIdSchema() },
				{ TEXT("id"), MakeStringSchema(TEXT("The feature's id, as a2ui_features lists it.")) },
			}, { TEXT("surfaceId"), TEXT("id") });
		},
		&ReadFeature));

	Result.Add(MakeTool(TEXT("a2ui_publish_feature"),
		TEXT("Replaces a feature of an A2UI surface with a definition you write, shared by every key: open editors redraw it at once. Kept under the project's Saved directory, it stands in for the shipped feature with its id; leave definition out to remove it and bring the shipped one back. A new id only reaches editors opened afterwards. Each tab's root must be one of the definition's components."),
		false,
		[]()
		{
			return MakeObjectSchema({
				{ TEXT("surfaceId"), MakeSurfaceIdSchema() },
				{ TEXT("id"), MakeStringSchema(TEXT("The feature's id.")) },
				{ TEXT("definition"), MakeObjectPropertySchema(TEXT("The whole feature, as a2ui_feature reads one. Leave out to restore the shipped feature.")) },
			}, { TEXT("surfaceId"), TEXT("id") });
		},
		&PublishFeatureTool));

	Result.Add(MakeTool(TEXT("a2ui_spaces"),
		TEXT("Lists the spaces of an A2UI surface: each is a named layout of the features' tabs the editor offers in its layout picker. Built-in ones ship as files; the others are saved by users or projects. Read one with a2ui_space."),
		true,
		[]()
		{
			return MakeObjectSchema({ { TEXT("surfaceId"), MakeSurfaceIdSchema() } }, { TEXT("surfaceId") });
		},
		&ListSpaces));

	Result.Add(MakeTool(TEXT("a2ui_space"),
		TEXT("Reads one space: {id, displayName, tooltip, icon, priority, canCustomize, location, basedOn, layout, optional, contextual}, its layout in the tab manager's own JSON. optional lists the tabs it is available without, contextual the ones it places for when relevant."),
		true,
		[]()
		{
			return MakeObjectSchema({
				{ TEXT("surfaceId"), MakeSurfaceIdSchema() },
				{ TEXT("id"), MakeStringSchema(TEXT("The space's id, as a2ui_spaces lists it.")) },
				{ TEXT("location"), MakeStringSchema(TEXT("Optional: builtIn, user, projectLocal or projectShared, when the id is kept in more than one.")) },
			}, { TEXT("surfaceId"), TEXT("id") });
		},
		&ReadSpace));

	Result.Add(MakeTool(TEXT("a2ui_publish_space"),
		TEXT("Saves a space of an A2UI surface, replacing the one with its id at the location, or, with only an id, removes it. Its layout arranges tabs by id, as a2ui_features lists them, in the tab manager's JSON or the shorthand {orientation: horizontal | vertical, tabs: [{tab, stack, size, paneSize, active, state: open | closed | contextual, optional}]}: entries naming the same stack share a tab well, and \"outer/inner\" names a pane of a stack split across the orientation. A space saved with a built-in's id as basedOn is that built-in's customization."),
		false,
		[]()
		{
			return MakeObjectSchema({
				{ TEXT("surfaceId"), MakeSurfaceIdSchema() },
				{ TEXT("location"), MakeStringSchema(TEXT("user (every project), projectLocal (this project, this user) or projectShared (this project, in version control).")) },
				{ TEXT("space"), MakeObjectPropertySchema(TEXT("{id, displayName, tooltip, icon (a brush name of any registered style), priority, basedOn, layout, optional, contextual}. Leave out, with id, to remove.")) },
				{ TEXT("id"), MakeStringSchema(TEXT("The space to remove, when no space is given.")) },
			}, { TEXT("surfaceId"), TEXT("location") });
		},
		&PublishSpace));

	return Result;
}

FString GetInstructions()
{
	return FString::Printf(TEXT("A2UI features and spaces (surfaces: %s): a surface's editor is made of features, each an editor feature with tabs, menus and toolbar entries drawn from its own A2UI components, and spaces, each a named layout of those tabs. a2ui_features / a2ui_feature / a2ui_publish_feature read and change features; a2ui_spaces / a2ui_space / a2ui_publish_space read and change spaces."),
		*Tools::DescribeSurfaces());
}

}
