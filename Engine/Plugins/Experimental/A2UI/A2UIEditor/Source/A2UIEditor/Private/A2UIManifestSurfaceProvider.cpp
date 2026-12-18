// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIManifestSurfaceProvider.h"

#include "A2UISurfaces.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "JsonDomBuilder.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ScopedTransaction.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Styling/AppStyle.h"

namespace UE::A2UI
{

static void ReadStringArray(const FJsonObject& Manifest, const TCHAR* Field, TArray<FString>& OutValues)
{
	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (Manifest.TryGetArrayField(Field, Values))
	{
		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			FString Text;
			if (Value.IsValid() && Value->TryGetString(Text) && !Text.IsEmpty())
			{
				OutValues.Add(Text);
			}
		}
	}
}

TSharedPtr<FA2UIManifestSurfaceProvider> FA2UIManifestSurfaceProvider::Load(const FString& Directory, FString& OutError)
{
	const FString Filename = Directory / TEXT("Surface.json");
	FString Text;
	TSharedPtr<FJsonObject> Manifest;
	if (!FFileHelper::LoadFileToString(Text, *Filename))
	{
		OutError = FString::Printf(TEXT("'%s' could not be read."), *Filename);
		return nullptr;
	}
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Manifest) || !Manifest.IsValid())
	{
		OutError = FString::Printf(TEXT("'%s' is not a JSON object."), *Filename);
		return nullptr;
	}

	const TSharedRef<FA2UIManifestSurfaceProvider> Provider = MakeShareable(new FA2UIManifestSurfaceProvider());
	Provider->Directory = Directory;
	FString SurfaceIdText;
	FString DisplayNameText;
	FString MenuNameText;
	FString MenuSectionText;
	for (const TPair<const TCHAR*, FString*>& Required : TArray<TPair<const TCHAR*, FString*>>{
		{ TEXT("surfaceId"), &SurfaceIdText }, { TEXT("keyField"), &Provider->KeyField }, { TEXT("displayName"), &DisplayNameText },
		{ TEXT("layout"), &Provider->LayoutFile }, { TEXT("actions"), &Provider->ActionsFolder }, { TEXT("model"), &Provider->ModelScript } })
	{
		if (!Manifest->TryGetStringField(Required.Key, *Required.Value) || Required.Value->IsEmpty())
		{
			OutError = FString::Printf(TEXT("'%s' lacks %s."), *Filename, Required.Key);
			return nullptr;
		}
	}
	Provider->SurfaceId = FName(*SurfaceIdText);
	Provider->DisplayName = FText::FromString(DisplayNameText);
	Manifest->TryGetStringField(TEXT("icon"), Provider->IconName);
	Manifest->TryGetStringField(TEXT("menu"), MenuNameText);
	Manifest->TryGetStringField(TEXT("menuSection"), MenuSectionText);
	Provider->MenuName = FName(*(MenuNameText.IsEmpty() ? FString(TEXT("LevelEditor.MainMenu.Tools")) : MenuNameText));
	Provider->MenuSection = FName(*(MenuSectionText.IsEmpty() ? FString(TEXT("Tools")) : MenuSectionText));
	Manifest->TryGetStringField(TEXT("guide"), Provider->GuideFile);
	Manifest->TryGetStringField(TEXT("openScript"), Provider->OpenScript);
	Manifest->TryGetStringField(TEXT("consoleCommand"), Provider->ConsoleCommand);
	ReadStringArray(*Manifest, TEXT("errorPrefixes"), Provider->ErrorPrefixes);
	FString ActionScopeText;
	Manifest->TryGetStringField(TEXT("actionScope"), ActionScopeText);
	Provider->ActionScope = ActionScopeText.IsEmpty() ? NAME_None : FName(*ActionScopeText);

	const TSharedPtr<FJsonObject>* NewFieldObject = nullptr;
	if (Manifest->TryGetObjectField(TEXT("newField"), NewFieldObject))
	{
		(*NewFieldObject)->TryGetStringField(TEXT("array"), Provider->NewField.Array);
		(*NewFieldObject)->TryGetStringField(TEXT("match"), Provider->NewField.Match);
		(*NewFieldObject)->TryGetStringField(TEXT("flag"), Provider->NewField.Flag);
		(*NewFieldObject)->TryGetStringField(TEXT("skipWhen"), Provider->NewField.SkipWhen);
		(*NewFieldObject)->TryGetStringField(TEXT("uiPath"), Provider->NewField.UiPath);
	}

	return Provider;
}

FName FA2UIManifestSurfaceProvider::GetSurfaceId() const
{
	return SurfaceId;
}

FString FA2UIManifestSurfaceProvider::GetKeyField() const
{
	return KeyField;
}

FText FA2UIManifestSurfaceProvider::GetDisplayName() const
{
	return DisplayName;
}

FSlateIcon FA2UIManifestSurfaceProvider::GetIcon() const
{
	return FindSlateIcon(IconName, FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Settings"));
}

FName FA2UIManifestSurfaceProvider::GetMenuName() const
{
	return MenuName;
}

FName FA2UIManifestSurfaceProvider::GetMenuSection() const
{
	return MenuSection;
}

FString FA2UIManifestSurfaceProvider::GetDefaultLayoutFilename() const
{
	return Directory / LayoutFile;
}

FString FA2UIManifestSurfaceProvider::GetOpenScript() const
{
	return OpenScript;
}

FString FA2UIManifestSurfaceProvider::GetActionsDirectory() const
{
	return Directory / ActionsFolder;
}

FString FA2UIManifestSurfaceProvider::GetAuthoringGuideText() const
{
	FString Guide;
	if (!GuideFile.IsEmpty())
	{
		FFileHelper::LoadFileToString(Guide, *(Directory / GuideFile));
	}
	return Guide;
}

TValueOrError<TSharedRef<FJsonObject>, FString> FA2UIManifestSurfaceProvider::BuildDataModel(const FString& Key, const TArray<FString>& ValuePaths) const
{
	FJsonDomBuilder::FArray ValuePathValues;
	for (const FString& ValuePath : ValuePaths)
	{
		ValuePathValues.Add(ValuePath);
	}
	FJsonDomBuilder::FObject Context;
	Context.Set(KeyField, Key);
	Context.Set(TEXT("valuePaths"), ValuePathValues);

	FString Message;
	const TSharedPtr<FJsonObject> Result = RunPythonScript(FPaths::ConvertRelativePathToFull(Directory / ModelScript), *Context.AsJsonObject(), Message);
	FString Error;
	if (!Result.IsValid() || Result->TryGetStringField(TEXT("error"), Error))
	{
		return MakeError(Error.IsEmpty() ? (Message.IsEmpty() ? FString::Printf(TEXT("%s answered no model for '%s'."), *ModelScript, *Key) : Message) : DescribeActionError(Error));
	}
	return MakeValue(Result.ToSharedRef());
}

void FA2UIManifestSurfaceProvider::ApplyNewFieldName(FJsonObject& DataModel, const FString& NewFieldName) const
{
	const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
	if (NewField.Array.IsEmpty() || NewField.Match.IsEmpty() || NewField.Flag.IsEmpty() || !DataModel.TryGetArrayField(NewField.Array, Items))
	{
		return;
	}

	for (const TSharedPtr<FJsonValue>& ItemValue : *Items)
	{
		const TSharedPtr<FJsonObject>* Item = nullptr;
		if (!ItemValue.IsValid() || !ItemValue->TryGetObject(Item))
		{
			continue;
		}

		bool bSkip = false;
		if (!NewField.SkipWhen.IsEmpty())
		{
			(*Item)->TryGetBoolField(NewField.SkipWhen, bSkip);
		}
		FString Match;
		if (!bSkip && (*Item)->TryGetStringField(NewField.Match, Match) && Match == NewFieldName)
		{
			(*Item)->SetBoolField(NewField.Flag, true);
		}
	}
}

FString FA2UIManifestSurfaceProvider::GetNewFieldClientPath() const
{
	return NewField.UiPath.StartsWith(TEXT("/ui/")) ? NewField.UiPath : IA2UISurfaceProvider::GetNewFieldClientPath();
}

FString FA2UIManifestSurfaceProvider::DescribeActionError(const FString& ErrorText) const
{
	FString Message = ErrorText;
	for (const FString& Prefix : ErrorPrefixes)
	{
		Message.RemoveFromStart(Prefix);
	}
	return Message;
}

FString FA2UIManifestSurfaceProvider::GetTextSummary(const FString& Key, const FJsonObject& DataModel) const
{
	FString Summary;
	return DataModel.TryGetStringField(TEXT("summary"), Summary) ? Summary : Key;
}

void FA2UIManifestSurfaceProvider::RegisterComponents(FA2UICatalog& Catalog) const
{
}

void FA2UIManifestSurfaceProvider::RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const
{
	if (const FA2UIActionScope* Scope = ActionScope.IsNone() ? nullptr : FindActionScope(ActionScope))
	{
		(*Scope)(Key, Description, Action);
		return;
	}

	FScopedTransaction Transaction(Description);
	if (!Action())
	{
		Transaction.Cancel();
	}
}

} // namespace UE::A2UI
