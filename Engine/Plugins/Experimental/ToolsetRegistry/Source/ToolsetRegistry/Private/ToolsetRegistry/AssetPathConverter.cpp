// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetPathConverter.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/PackageName.h"
#if WITH_EDITOR
#include "PropertyAccessCheck.h"
#endif
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UnrealType.h"

#include "ToolsetRegistry/JsonConversion.h"
#include "ToolsetRegistry/Module.h"

namespace UE::ToolsetRegistry
{
	namespace
	{
		const TCHAR* const PathFieldName = TEXT("assetPath");
		const TCHAR* const KindFieldName = TEXT("kind");
		const TCHAR* const PackageKind = TEXT("package");
		const TCHAR* const AssetKind = TEXT("asset");

		bool IsAssetPathProperty(TNotNull<const FProperty*> Property)
		{
			const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
			return StructProperty && StructProperty->Struct == FTopLevelAssetPath::StaticStruct();
		}

		TSharedRef<FJsonValue> MakeAssetPathJson(const FTopLevelAssetPath& AssetPath)
		{
			const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
			Object->SetStringField(PathFieldName, AssetPath.IsNull() ? FString() : AssetPath.ToString());
			// An empty path names neither a package nor an asset
			if (!AssetPath.IsNull())
			{
				Object->SetStringField(KindFieldName, AssetPath.GetAssetName().IsNone() ? PackageKind : AssetKind);
			}
			return MakeShared<FJsonValueObject>(Object);
		}

		FToolsetJsonImportResult RejectInvalidPath(const FString& Path, TNotNull<const FProperty*> Property)
		{
			return FToolsetJsonImportResult::Rejected(FString::Printf(TEXT("%s is not a valid asset path for property '%s'"),
				*Path, *Property->GetName()));
		}
	}

	FString FToolsetAssetPathConverter::GetName() const
	{
		static FString Name(TEXT("AssetPathConverter"));
		return Name;
	}

	bool FToolsetAssetPathConverter::CanConvertProperty(TNotNull<const FProperty*> Property)
	{
		return IsAssetPathProperty(Property);
	}

	TSharedPtr<FJsonObject> FToolsetAssetPathConverter::PropertyToJsonSchema(TNotNull<const FProperty*> Property)
	{
		const TSharedRef<FJsonObject> PathSchema = MakeShared<FJsonObject>();
		PathSchema->SetStringField(TEXT("type"), TEXT("string"));
		PathSchema->SetStringField(TEXT("description"),
			TEXT("Path of an asset (/Path/To/Package.Asset), or of a package alone (/Path/To/Package)."));

		const TSharedRef<FJsonObject> KindSchema = MakeShared<FJsonObject>();
		KindSchema->SetStringField(TEXT("type"), TEXT("string"));
		KindSchema->SetArrayField(TEXT("enum"), { MakeShared<FJsonValueString>(PackageKind), MakeShared<FJsonValueString>(AssetKind) });
		KindSchema->SetBoolField(TEXT("readOnly"), true);
		KindSchema->SetStringField(TEXT("description"),
			TEXT("Whether assetPath names a package or an asset. Derived from assetPath on output, and ignored on input."));

		const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
		Properties->SetObjectField(PathFieldName, PathSchema);
		Properties->SetObjectField(KindFieldName, KindSchema);

		// No "description": this schema sits in a property's slot, where prose would shadow what that property
		// documents about itself.
		TSharedPtr<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("type"), TEXT("object"));
		Schema->SetObjectField(TEXT("properties"), Properties);
		Schema->SetArrayField(TEXT("required"), { MakeShared<FJsonValueString>(PathFieldName) });
		return Schema;
	}

	TSharedPtr<FJsonValue> FToolsetAssetPathConverter::PropertyToDefault(TNotNull<const FProperty*> Property, const FString& DefaultString)
	{
		FTopLevelAssetPath DefaultAssetPath;
		if (!DefaultString.IsEmpty())
		{
			if (Property->ImportText_Direct(*DefaultString, &DefaultAssetPath, nullptr, PPF_None) == nullptr)
			{
				UE_LOGF(LogToolsetRegistry, Warning,
					"Failed to parse default asset path '%ls' for property '%ls'; using an empty path.",
					*DefaultString, *Property->GetName());
				DefaultAssetPath.Reset();
			}
		}
		return MakeAssetPathJson(DefaultAssetPath);
	}

	TSharedPtr<FJsonValue> FToolsetAssetPathConverter::PropertyToJsonData(TNotNull<FProperty*> Property, const void* Value)
	{
		return MakeAssetPathJson(*static_cast<const FTopLevelAssetPath*>(Value));
	}

	FToolsetJsonImportResult FToolsetAssetPathConverter::JsonDataToProperty(const TSharedPtr<FJsonValue>& JsonValue, TNotNull<FProperty*> Property, void* OutValue, const FToolsetJsonImportContext& Context)
	{
		FTopLevelAssetPath& OutAssetPath = *static_cast<FTopLevelAssetPath*>(OutValue);

		// Null and an absent value both mean an empty path
		FString Path;
		if (JsonValue.IsValid() && JsonValue->Type == EJson::String)
		{
			Path = JsonValue->AsString();
		}
		else if (JsonValue.IsValid() && JsonValue->Type == EJson::Object)
		{
			// Only "assetPath" is read: "kind" is derived from it, so one a caller sends back says nothing more.
			const TSharedPtr<FJsonValue> PathField = JsonValue->AsObject()->TryGetField(PathFieldName);
			// Otherwise a mistyped key or a whole result object would read as an empty path
			if (!PathField.IsValid() || (PathField->Type != EJson::String && PathField->Type != EJson::Null))
			{
				return FToolsetJsonImportResult::Rejected(FString::Printf(
					TEXT("%s is not valid for property '%s': expected {\"assetPath\": path} or a path string"),
					*Internal::JsonToString(JsonValue.ToSharedRef()), *Property->GetName()));
			}
			if (PathField->Type == EJson::String)
			{
				Path = PathField->AsString();
			}
		}
		else if (JsonValue.IsValid() && JsonValue->Type != EJson::Null)
		{
			if (Context.OutDiagnostics)
			{
				Context.OutDiagnostics->Add(FJsonImportDiagnostic{
					EJsonImportDiagnosticKind::TypeMismatch, FString(), nullptr, Property, FString(), JsonValue->Type });
			}
			return FToolsetJsonImportResult::Rejected(FString::Printf(
				TEXT("%s is not valid for property '%s': expected {\"assetPath\": path} or a path string"),
				*Internal::JsonToString(JsonValue.ToSharedRef()), *Property->GetName()));
		}

		if (Path.IsEmpty() || Path.Equals(TEXT("None"), ESearchCase::IgnoreCase))
		{
			OutAssetPath.Reset();
			return FToolsetJsonImportResult::Imported();
		}

		if (TOptional<FString> OverlongNameError = Internal::FindOverlongObjectPathNameError(Path, Property->GetName()))
		{
			// Parsing it would make a name longer than an FName can hold, which is fatal
			return FToolsetJsonImportResult::Rejected(MoveTemp(*OverlongNameError));
		}

		// Checked before constructing one: FTopLevelAssetPath ensures on a short name, and empties itself for the path of
		// an object inside an asset.
		if (!Path.StartsWith(TEXT("/")) || !FPackageName::IsValidTextForObjectPath(Path))
		{
			return RejectInvalidPath(Path, Property);
		}
		const FSoftObjectPath SoftPath(Path);
		if (!SoftPath.GetSubPathString().IsEmpty())
		{
			return FToolsetJsonImportResult::Rejected(FString::Printf(
				TEXT("%s is an object inside the asset %s, and property '%s' takes an asset"),
				*Path, *SoftPath.GetAssetPath().ToString(), *Property->GetName()));
		}
		// A package path (/Path/To/Package) names the package alone, and is kept as given
		const bool bPackagePath = !Path.Contains(TEXT("."));
		// A parse can still come out null (doubled delimiters) or without the asset name given, as for /Path/To/Package.None
		if (SoftPath.IsNull() || (!bPackagePath && SoftPath.GetAssetPath().GetAssetName().IsNone()))
		{
			return RejectInvalidPath(Path, Property);
		}

#if WITH_EDITOR
		if (!UE::PropertyEditor::CanReferenceAsset(Context.Outer, SoftPath))
		{
			return FToolsetJsonImportResult::Rejected(FString::Printf(
				TEXT("%s is not allowed to be referenced by property '%s': refused by the project's asset reference policy"),
				*Path, *Property->GetName()));
		}
#endif

		OutAssetPath = SoftPath.GetAssetPath();
		return FToolsetJsonImportResult::Imported();
	}
}
