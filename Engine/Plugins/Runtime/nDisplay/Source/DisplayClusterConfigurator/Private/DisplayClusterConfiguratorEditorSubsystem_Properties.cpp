// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DisplayClusterConfiguratorEditorSubsystem.h"
#include "DisplayClusterConfiguratorConfigPath.h"
#include "DisplayClusterScriptErrors.h"

#include "Blueprints/DisplayClusterBlueprint.h"
#include "ClusterConfiguration/DisplayClusterConfiguratorClusterUtils.h"
#include "ClusterConfiguration/DisplayClusterConfiguratorReferenceFixup.h"
#include "DisplayClusterConfigurationTypes.h"
#include "DisplayClusterConfigurationTypes_Base.h"
#include "DisplayClusterConfigurationTypes_ICVFX.h"
#include "DisplayClusterConfigurationTypes_Viewport.h"
#include "DisplayClusterConfiguratorUtils.h"
#include "DisplayClusterRootActor.h"

#include "Components/ActorComponent.h"
#include "Dom/JsonValue.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "GameFramework/Actor.h"
#include "JsonObjectConverter.h"
#include "JsonObjectWrapper.h"
#include "Kismet2/ComponentEditorUtils.h"
#include "PropertyAccessCheck.h"
#include "ScopedTransaction.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/Package.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "DisplayClusterConfiguratorEditorSubsystem_Properties"

namespace UE::DisplayClusterConfigurator::PropertySetters
{
	using namespace UE::DisplayClusterConfigurator::ConfigPath;
	using UE::DisplayCluster::Script::RaiseError;

	enum class ESetFlags : uint8
	{
		None = 0,

		/** Root is a component template: the stage components that inherit its value get the new value too. */
		Component = 1 << 0,

		/** Checks the path and the value without changing anything. */
		ValidateOnly = 1 << 1,

		/** Root is part of a placed stage: the details panel's instance rules apply, and the asset isn't touched. */
		Stage = 1 << 2,
	};
	ENUM_CLASS_FLAGS(ESetFlags);

	/** Recursion limit of the struct field walk; the config is far shallower. */
	static constexpr int32 MaxStructDepth = 32;

	/** A value of Property in memory of its own, destroyed with this object. */
	class FPropertyValue
	{
	public:
		explicit FPropertyValue(const FProperty* InProperty)
			: Property(InProperty)
			, Memory(InProperty ? InProperty->AllocateAndInitializeValue() : nullptr)
		{
		}

		~FPropertyValue()
		{
			if (Memory != nullptr)
			{
				Property->DestroyAndFreeValue(Memory);
			}
		}

		FPropertyValue(const FPropertyValue&) = delete;
		FPropertyValue& operator=(const FPropertyValue&) = delete;

		void* Get() const
		{
			return Memory;
		}

	private:
		const FProperty* Property = nullptr;
		void* Memory = nullptr;
	};

	/** A property that a dedicated function sets, because that function also updates the references to it. */
	struct FDedicatedProperty
	{
		const FProperty* Property = nullptr;
		const TCHAR* Functions = nullptr;
	};

	static TArray<FDedicatedProperty, TInlineAllocator<5>> GetDedicatedProperties()
	{
		const UClass* ClusterClass = UDisplayClusterConfigurationCluster::StaticClass();
		const UClass* NodeClass = UDisplayClusterConfigurationClusterNode::StaticClass();

		// The primary node struct isn't exported; reach it through the cluster's member
		const FStructProperty* PrimaryNodeProperty = CastField<FStructProperty>(
			FindFProperty<FProperty>(ClusterClass, GET_MEMBER_NAME_CHECKED(UDisplayClusterConfigurationCluster, PrimaryNode)));

		TArray<FDedicatedProperty, TInlineAllocator<5>> DedicatedProperties;
		DedicatedProperties.Add({ FindFProperty<FProperty>(ClusterClass, GET_MEMBER_NAME_CHECKED(UDisplayClusterConfigurationCluster, Nodes)),
			TEXT("AddClusterNode, RemoveClusterNode, RenameClusterNode or DuplicateClusterNode") });
		DedicatedProperties.Add({ FindFProperty<FProperty>(ClusterClass, GET_MEMBER_NAME_CHECKED(UDisplayClusterConfigurationCluster, HostDisplayData)),
			TEXT("SetHostProperty") });
		DedicatedProperties.Add({ PrimaryNodeProperty ? FindFProperty<FProperty>(PrimaryNodeProperty->Struct, GET_MEMBER_NAME_CHECKED(FDisplayClusterConfigurationPrimaryNode, Id)) : nullptr,
			TEXT("SetPrimaryNode") });
		DedicatedProperties.Add({ FindFProperty<FProperty>(NodeClass, GET_MEMBER_NAME_CHECKED(UDisplayClusterConfigurationClusterNode, Viewports)),
			TEXT("AddViewport, RemoveViewport, RenameViewport or MoveViewport") });
		DedicatedProperties.Add({ FindFProperty<FProperty>(NodeClass, GET_MEMBER_NAME_CHECKED(UDisplayClusterConfigurationClusterNode, Host)),
			TEXT("SetClusterNodeHost or RenameHost") });
		return DedicatedProperties;
	}

	/** Values that a placed stage's construction script sets again, so a stage can't keep a value of its own. */
	static TArray<FDedicatedProperty, TInlineAllocator<2>> GetStageResetProperties()
	{
		TArray<FDedicatedProperty, TInlineAllocator<2>> ResetProperties;
		ResetProperties.Add({ FindFProperty<FProperty>(FDisplayClusterConfigurationViewport_RenderSettings::StaticStruct(), GET_MEMBER_NAME_CHECKED(FDisplayClusterConfigurationViewport_RenderSettings, Media)),
			TEXT("SetViewportProperty on its asset") });
		ResetProperties.Add({ FindFProperty<FProperty>(FDisplayClusterConfigurationICVFX_CameraRenderSettings::StaticStruct(), GET_MEMBER_NAME_CHECKED(FDisplayClusterConfigurationICVFX_CameraRenderSettings, RenderOrder)),
			TEXT("DisplayClusterRootActor.set_inner_frustum_priority") });
		return ResetProperties;
	}

	/** The dedicated functions that set Property, or null if it has none. */
	static const TCHAR* FindDedicatedFunctions(TConstArrayView<FDedicatedProperty> DedicatedProperties, const FProperty* Property)
	{
		for (const FDedicatedProperty& Dedicated : DedicatedProperties)
		{
			if (Dedicated.Property != nullptr && Dedicated.Property == Property)
			{
				return Dedicated.Functions;
			}
		}

		return nullptr;
	}

	/** Flags of the fields the details panel can't edit on a template (the asset) or on an instance (a stage). */
	static EPropertyFlags GetSkipFlags(bool bStage)
	{
		return CPF_EditConst | CPF_Transient | CPF_Deprecated | (bStage ? CPF_DisableEditOnInstance : CPF_DisableEditOnTemplate);
	}

	/** Whether Property is an output the engine computes: neither the details panel nor Blueprint can write it. */
	static bool IsBlueprintReadOnlyOutput(const FProperty* Property)
	{
		return Property->HasAllPropertyFlags(CPF_BlueprintVisible | CPF_BlueprintReadOnly) && !Property->HasAnyPropertyFlags(CPF_Edit);
	}

	/** Script access that only Python meta-data gives a property. */
	enum class EPythonOnlyAccess : uint8
	{
		/** Not exposed by Python meta-data alone: the property flags decide. */
		None,
		ReadOnly,
		ReadWrite,
	};

	/** The access PythonReadOnly or PythonReadWrite gives Property, by the rules of PyGenUtil::IsPythonMetaDataOnlyProperty. */
	static EPythonOnlyAccess GetPythonOnlyAccess(const FProperty* Property)
	{
		static const FName ReadOnlyKey(TEXT("PythonReadOnly"));
		static const FName ReadWriteKey(TEXT("PythonReadWrite"));
		static const FName ScriptNoExportKey(TEXT("ScriptNoExport"));

		if (Property->HasAnyPropertyFlags(CPF_Edit | CPF_BlueprintVisible | CPF_BlueprintAssignable) || Property->HasMetaData(ScriptNoExportKey))
		{
			return EPythonOnlyAccess::None;
		}

		// Both tags at once are invalid, and Python ignores them
		const bool bReadOnly = Property->HasMetaData(ReadOnlyKey);
		const bool bReadWrite = Property->HasMetaData(ReadWriteKey);
		if (bReadOnly == bReadWrite)
		{
			return EPythonOnlyAccess::None;
		}

		return bReadOnly ? EPythonOnlyAccess::ReadOnly : EPythonOnlyAccess::ReadWrite;
	}

	static const TCHAR* const BlueprintReadOnlyOutputDenial = TEXT("is read-only (BlueprintReadOnly and not editable)");
	static const TCHAR* const PythonReadOnlyDenial = TEXT("is read-only (PythonReadOnly)");
	static const TCHAR* const ReadOnlyDenial = TEXT("is read-only (VisibleAnywhere or EditConst)");
	static const TCHAR* const ProtectedDenial = TEXT("is neither editable nor visible to scripts");
	static const TCHAR* const InstanceOnlyDenial = TEXT("can only be edited on a placed stage (EditInstanceOnly)");

	static FString GetDefaultsOnlyDenial(const FString& AssetFunctionName)
	{
		return FString::Printf(TEXT("can only be edited on the asset (EditDefaultsOnly); use %s"), *AssetFunctionName);
	}

	/** The rules of one setter call: the properties it refuses by path, and whether it writes a placed stage. */
	class FSetRules
	{
	public:
		/** bInRebuiltComponent: the call writes a stage component that the stage's construction script rebuilds. */
		FSetRules(const TCHAR* FunctionName, bool bInStage, bool bInRebuiltComponent = false)
			: DedicatedProperties(GetDedicatedProperties())
			, bStage(bInStage)
			, bRebuiltComponent(bInStage && bInRebuiltComponent)
		{
			if (bStage)
			{
				StageResetProperties = GetStageResetProperties();
				AssetFunctionName = FString(FunctionName).Replace(TEXT("SetStage"), TEXT("Set"));
			}
		}

		bool IsStage() const
		{
			return bStage;
		}

		/** The asset setter that a stage setter names for values only the asset can set ("SetConfigProperty"); empty for an asset setter. */
		const FString& GetAssetFunctionName() const
		{
			return AssetFunctionName;
		}

		/** Why Property can't be set by path ("can't be set by path; use SetPrimaryNode"), or empty if it can. */
		FString GetDedicatedDenial(const FProperty* Property) const
		{
			if (const TCHAR* Functions = FindDedicatedFunctions(DedicatedProperties, Property))
			{
				return bStage
					? FString::Printf(TEXT("can't be set on a stage; use %s on its asset"), Functions)
					: FString::Printf(TEXT("can't be set by path; use %s"), Functions);
			}

			if (const TCHAR* Functions = FindDedicatedFunctions(StageResetProperties, Property))
			{
				return FString::Printf(TEXT("can't be set on a stage, whose construction script sets it again; use %s"), Functions);
			}

			return FString();
		}

		/** Why a changed field of a struct written whole can't be set, or empty if it can. */
		FString GetFieldDenial(const FProperty* Field) const
		{
			const FString DedicatedDenial = GetDedicatedDenial(Field);
			if (!DedicatedDenial.IsEmpty())
			{
				return DedicatedDenial;
			}

			const EPythonOnlyAccess PythonAccess = GetPythonOnlyAccess(Field);
			if (PythonAccess == EPythonOnlyAccess::ReadOnly)
			{
				return PythonReadOnlyDenial;
			}

			// A field set only from Python has no flags to check
			if (PythonAccess == EPythonOnlyAccess::None)
			{
				const FString FlagsDenial = GetFieldFlagsDenial(Field);
				if (!FlagsDenial.IsEmpty())
				{
					return FlagsDenial;
				}
			}

			return GetInstanceDataDenial(Field);
		}

		/** Why a stage can't keep Property on a component its construction script rebuilds, or empty if it can. */
		FString GetInstanceDataDenial(const FProperty* Property) const
		{
			// Component instance data keeps only editable values, except in immutable structs (FDataCachePropertyWriter)
			const UScriptStruct* OwnerStruct = Property->GetOwner<UScriptStruct>();
			const bool bInImmutableStruct = OwnerStruct && (OwnerStruct->StructFlags & STRUCT_Immutable) != 0;
			if (!bRebuiltComponent || bInImmutableStruct || Property->HasAnyPropertyFlags(CPF_Edit | CPF_Interp))
			{
				return FString();
			}

			return FString::Printf(TEXT("isn't editable, so the construction script that rebuilds the component drops it; use %s"), *AssetFunctionName);
		}

	private:
		/** Why the flags of Field keep it from being set on this side (asset or stage), or empty if they don't. */
		FString GetFieldFlagsDenial(const FProperty* Field) const
		{
			if (IsBlueprintReadOnlyOutput(Field))
			{
				return BlueprintReadOnlyOutputDenial;
			}

			if (!Field->HasAnyPropertyFlags(CPF_Edit | CPF_BlueprintVisible))
			{
				return ProtectedDenial;
			}

			if (Field->HasAnyPropertyFlags(CPF_EditConst))
			{
				return ReadOnlyDenial;
			}

			if (bStage && Field->HasAnyPropertyFlags(CPF_DisableEditOnInstance))
			{
				return GetDefaultsOnlyDenial(AssetFunctionName);
			}

			if (!bStage && Field->HasAnyPropertyFlags(CPF_DisableEditOnTemplate))
			{
				return InstanceOnlyDenial;
			}

			return FString();
		}

		TArray<FDedicatedProperty, TInlineAllocator<5>> DedicatedProperties;
		TArray<FDedicatedProperty, TInlineAllocator<2>> StageResetProperties;
		FString AssetFunctionName;
		bool bStage = false;
		bool bRebuiltComponent = false;
	};

	/** Why the property editor wouldn't let Resolved.Chain[ChainIndex] be set ("is read-only ..."), or empty if it would. */
	static FString GetAccessDenial(const FResolvedConfigPath& Resolved, int32 ChainIndex, const FSetRules& Rules)
	{
		using namespace UE::PropertyEditor;

		const FProperty* Property = Resolved.Chain[ChainIndex];
		if (IsBlueprintReadOnlyOutput(Property))
		{
			return BlueprintReadOnlyOutputDenial;
		}

		const EPythonOnlyAccess PythonAccess = GetPythonOnlyAccess(Property);
		if (PythonAccess == EPythonOnlyAccess::ReadOnly)
		{
			return PythonReadOnlyDenial;
		}

		FCanSetPropertyContext Context;
		Context.Property = Property;
		Context.OwnerStruct = Resolved.ChainContainers[ChainIndex].Struct;
		Context.ContainerMemory = Resolved.ChainContainers[ChainIndex].Memory;
		Context.OwnerObject = Resolved.Owner;
		// The engine counts a placed actor's components as templates (edit-inline objects in the World asset)
		Context.OwnerIsTemplateOverride = !Rules.IsStage();
		// PythonReadWrite exposes the property without flags; the edit gates still apply, as for Python (FWriteScope)
		Context.bIgnorePropertyFlags = PythonAccess == EPythonOnlyAccess::ReadWrite;

		const FPropertyAccessResult Result = CheckCanSetProperty(Context);
		switch (Result.Denial)
		{
			case EPropertyAccessDenial::Allowed:
				return FString();
			case EPropertyAccessDenial::ReadOnly:
				return ReadOnlyDenial;
			case EPropertyAccessDenial::CannotEditTemplate:
				return InstanceOnlyDenial;
			case EPropertyAccessDenial::CannotEditInstance:
				return GetDefaultsOnlyDenial(Rules.GetAssetFunctionName());
			case EPropertyAccessDenial::AccessProtected:
				return ProtectedDenial;
			case EPropertyAccessDenial::CannotEditChange:
				return TEXT("can't be edited now (CanEditChange)");
			case EPropertyAccessDenial::DisabledByEditCondition:
				return FString::Printf(TEXT("is disabled by its EditCondition '%s'"), *Result.Detail);
			case EPropertyAccessDenial::PermissionListFiltered:
				return TEXT("is hidden by the property permission list");
			default:
				return TEXT("can't be edited");
		}
	}

	/** The number of elements of a container value, or INDEX_NONE for any other value. */
	static int32 GetNumElements(const FProperty* Property, const void* Value)
	{
		if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
		{
			return FScriptArrayHelper(ArrayProperty, Value).Num();
		}

		if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
		{
			return FScriptMapHelper(MapProperty, Value).Num();
		}

		if (const FSetProperty* SetProperty = CastField<FSetProperty>(Property))
		{
			return FScriptSetHelper(SetProperty, Value).Num();
		}

		return INDEX_NONE;
	}

	/** Parses Text as exactly one JSON value of any type. Raises and returns null otherwise. */
	static TSharedPtr<FJsonValue> ParseJsonValue(const TCHAR* FunctionName, const FString& Text)
	{
		// The reader only takes an object or an array at the root, so read the value as the only element of an array
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(TEXT("[") + Text + TEXT("]"));
		TArray<TSharedPtr<FJsonValue>> Values;
		if (!FJsonSerializer::Deserialize(Reader, Values))
		{
			RaiseError(FString::Printf(TEXT("%s: Value is not valid JSON (pass json.dumps(value)): %s"), FunctionName, *Reader->GetErrorMessage()));
			return nullptr;
		}

		if (Values.Num() != 1 || !Values[0].IsValid())
		{
			RaiseError(FString::Printf(TEXT("%s: Value must be one JSON value, not %d (pass json.dumps(value))"), FunctionName, Values.Num()));
			return nullptr;
		}

		return Values[0];
	}

	static const TCHAR* GetJsonTypeName(EJson Type)
	{
		switch (Type)
		{
			case EJson::Null:
				return TEXT("null");
			case EJson::String:
				return TEXT("string");
			case EJson::Number:
				return TEXT("number");
			case EJson::Boolean:
				return TEXT("boolean");
			case EJson::Array:
				return TEXT("list");
			case EJson::Object:
				return TEXT("object");
			default:
				return TEXT("value");
		}
	}

	/** The field of Struct that the JSON converter matches to Key (its authored name, ignoring case), or null. */
	static const FProperty* FindJsonField(const UStruct* Struct, const FString& Key)
	{
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			if (Struct->GetAuthoredNameForField(*It).Equals(Key, ESearchCase::IgnoreCase))
			{
				return *It;
			}
		}

		return nullptr;
	}

	/** Whether the JSON converter reads a JSON object for Struct other than as its fields. */
	static bool IsOpaqueJsonStruct(const UScriptStruct* Struct)
	{
		return Struct == FInstancedStruct::StaticStruct()
			|| Struct == FInstancedPropertyBag::StaticStruct()
			|| Struct == FJsonObjectWrapper::StaticStruct();
	}

	/** The keys of the JSON objects in a value, checked as the converter matches them to fields. Paths are the setter's. */
	struct FJsonKeyScan
	{
		explicit FJsonKeyScan(int64 InSkipFlags)
			: SkipFlags(InSkipFlags)
		{
		}

		/** Scans JsonValue, a value of Property at Path, and stops at the first refused key. */
		void Scan(const TSharedPtr<FJsonValue>& JsonValue, const FProperty* Property, const FString& Path, int32 Depth = 0, bool bStaticArrayElement = false)
		{
			if (!JsonValue.IsValid() || JsonValue->IsNull() || Depth > MaxStructDepth || !RefusedPath.IsEmpty())
			{
				return;
			}

			const TArray<TSharedPtr<FJsonValue>>* JsonArray = nullptr;
			const TSharedPtr<FJsonObject>* JsonObject = nullptr;

			if (Property->ArrayDim > 1 && !bStaticArrayElement)
			{
				// A static array takes a JSON array of its elements, any other value for its first element
				if (JsonValue->TryGetArray(JsonArray))
				{
					for (int32 Index = 0; Index < JsonArray->Num(); ++Index)
					{
						Scan((*JsonArray)[Index], Property, FString::Printf(TEXT("%s[%d]"), *Path, Index), Depth + 1, true);
					}
				}
				else
				{
					Scan(JsonValue, Property, Path, Depth, true);
				}
			}
			else if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
			{
				ScanElements(JsonValue, ArrayProperty->Inner, Path, Depth);
			}
			else if (const FSetProperty* SetProperty = CastField<FSetProperty>(Property))
			{
				ScanElements(JsonValue, SetProperty->ElementProp, Path, Depth);
			}
			else if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
			{
				if (JsonValue->TryGetObject(JsonObject))
				{
					for (const auto& Pair : (*JsonObject)->Values)
					{
						Scan(Pair.Value, MapProperty->ValueProp, FString::Printf(TEXT("%s[%s]"), *Path, *FString(Pair.Key)), Depth + 1);
					}
				}
			}
			else if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
			{
				Scan(JsonValue, OptionalProperty->GetValueProperty(), Path, Depth + 1);
			}
			else if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
			{
				// Any other value is the struct's text form, which FindRefusedFieldChange checks
				if (JsonValue->TryGetObject(JsonObject))
				{
					ScanFields(**JsonObject, StructProperty->Struct, Path, Depth);
				}
			}
			else if (Property->IsA<FObjectPropertyBase>() && JsonValue->Type == EJson::Object)
			{
				// The converter makes a new object from it
				SetIfEmpty(OpaquePath, Path);
			}
		}

		/** Path of the first key naming a field that neither its flags nor PythonReadWrite let a script set; empty if none. */
		FString RefusedPath;

		/** The struct of the field RefusedPath names. */
		const UStruct* RefusedStruct = nullptr;

		/** Path of the first key naming a PythonReadWrite field, which the converter's flags check would skip; empty if none. */
		FString PythonFieldPath;

		/** Path of the first JSON object the scan doesn't look into (an object, instanced struct or property bag); empty if none. */
		FString OpaquePath;

	private:
		static void SetIfEmpty(FString& OutPath, const FString& Path)
		{
			if (OutPath.IsEmpty())
			{
				OutPath = Path;
			}
		}

		void ScanElements(const TSharedPtr<FJsonValue>& JsonValue, const FProperty* ElementProperty, const FString& Path, int32 Depth)
		{
			const TArray<TSharedPtr<FJsonValue>>* JsonArray = nullptr;
			if (JsonValue->TryGetArray(JsonArray))
			{
				for (int32 Index = 0; Index < JsonArray->Num(); ++Index)
				{
					Scan((*JsonArray)[Index], ElementProperty, FString::Printf(TEXT("%s[%d]"), *Path, Index), Depth + 1);
				}
			}
		}

		void ScanFields(const FJsonObject& JsonObject, const UScriptStruct* Struct, const FString& Path, int32 Depth)
		{
			if (IsOpaqueJsonStruct(Struct))
			{
				SetIfEmpty(OpaquePath, Path);
				return;
			}

			for (const auto& Pair : JsonObject.Values)
			{
				// Keys starting with '_' are the converter's own (_ClassName)
				const FString Key(Pair.Key);
				const FProperty* Field = Key.StartsWith(TEXT("_")) ? nullptr : FindJsonField(Struct, Key);

				// The converter reports the others as unmatched keys
				if (Field == nullptr || Field->HasAnyPropertyFlags(SkipFlags))
				{
					continue;
				}

				const FString FieldPath = Path + TEXT(".") + Key;
				if (GetPythonOnlyAccess(Field) == EPythonOnlyAccess::ReadWrite)
				{
					SetIfEmpty(PythonFieldPath, FieldPath);
				}
				else if (!Field->HasAnyPropertyFlags(CPF_Edit | CPF_BlueprintVisible))
				{
					RefusedPath = FieldPath;
					RefusedStruct = Struct;
					return;
				}

				Scan(Pair.Value, Field, FieldPath, Depth + 1);
				if (!RefusedPath.IsEmpty())
				{
					return;
				}
			}
		}

		int64 SkipFlags = 0;
	};

	/** Converts JsonValue into Value, a value of Property at Path. Raises and returns false if it doesn't fit. */
	static bool ConvertJsonValue(const TCHAR* FunctionName, const FString& Path, const TSharedPtr<FJsonValue>& JsonValue, FProperty* Property, void* Value, const FSetRules& Rules)
	{
		const int64 SkipFlags = GetSkipFlags(Rules.IsStage());

		// The keys of JSON objects must name fields that can be set, by their flags or by PythonReadWrite
		FJsonKeyScan KeyScan(SkipFlags);
		KeyScan.Scan(JsonValue, Property, Path);
		if (!KeyScan.RefusedPath.IsEmpty())
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' is not a field of %s that can be set"), FunctionName, *KeyScan.RefusedPath, *GetNameSafe(KeyScan.RefusedStruct)));
			return false;
		}

		// The converter matches keys only to fields with CheckFlags, which a PythonReadWrite field lacks; then the scan is the check
		int64 CheckFlags = CPF_Edit | CPF_BlueprintVisible;
		if (!KeyScan.PythonFieldPath.IsEmpty())
		{
			if (!KeyScan.OpaquePath.IsEmpty())
			{
				RaiseError(FString::Printf(TEXT("%s: the Python-only field '%s' can't be set in the same value as '%s', whose JSON object isn't checked; set them by separate paths"),
					FunctionName, *KeyScan.PythonFieldPath, *KeyScan.OpaquePath));
				return false;
			}

			CheckFlags = 0;
		}

		FText FailReason;
		TArray<FJsonImportDiagnostic> Diagnostics;
		// The details panel clamps to ClampMin/ClampMax; a script value outside them raises instead
		const bool bConverted = FJsonObjectConverter::JsonValueToUProperty(JsonValue, Property, Value, CheckFlags, SkipFlags, false, &FailReason, nullptr, &Diagnostics,
			EJsonObjectImportFlags::EnforceDeclaredBounds);

		if (!Diagnostics.IsEmpty())
		{
			// The diagnostic's path is relative to the value: "Field", "[2]" or "[Key].Field"
			const FJsonImportDiagnostic& Diagnostic = Diagnostics[0];
			FString At = Path;
			if (!Diagnostic.Path.IsEmpty())
			{
				At += Diagnostic.Path.StartsWith(TEXT("[")) ? Diagnostic.Path : TEXT(".") + Diagnostic.Path;
			}

			switch (Diagnostic.Kind)
			{
				case EJsonImportDiagnosticKind::UnmatchedKey:
					RaiseError(FString::Printf(TEXT("%s: '%s' is not a field of %s that can be set"), FunctionName, *At, *GetNameSafe(Diagnostic.Struct)));
					break;
				case EJsonImportDiagnosticKind::TypeMismatch:
					RaiseError(FString::Printf(TEXT("%s: '%s' (%s) can't be set from a JSON %s"), FunctionName, *At,
						Diagnostic.Property ? *Diagnostic.Property->GetCPPType() : TEXT("value"), GetJsonTypeName(Diagnostic.ActualType)));
					break;
				default:
					RaiseError(FString::Printf(TEXT("%s: '%s' is out of range: %s"), FunctionName, *At, *Diagnostic.Message));
					break;
			}
			return false;
		}

		if (!bConverted)
		{
			RaiseError(FString::Printf(TEXT("%s: the JSON value doesn't fit '%s' (%s): %s"), FunctionName, *Path, *Property->GetCPPType(), *FailReason.ToString()));
			return false;
		}

		return true;
	}

	/** Converts a path segment to a value of a map's key property. Returns false if KeyText isn't a valid key. */
	static bool ConvertMapKey(const FProperty* KeyProperty, const FString& KeyText, void* OutKey)
	{
		if (const FStrProperty* StrProperty = CastField<FStrProperty>(KeyProperty))
		{
			StrProperty->SetPropertyValue(OutKey, KeyText);
			return true;
		}

		if (const FNameProperty* NameProperty = CastField<FNameProperty>(KeyProperty))
		{
			NameProperty->SetPropertyValue(OutKey, FName(*KeyText));
			return true;
		}

		return KeyProperty->ImportText_Direct(*KeyText, OutKey, nullptr, PPF_None) != nullptr;
	}

	/** Replaces the value at Path with NewValue, or adds NewKey with NewValue when the path ends at a new map key. */
	static void WriteValue(const FResolvedConfigPath& Path, const void* NewValue, const void* NewKey)
	{
		if (Path.NewMapKey.IsSet())
		{
			FScriptMapHelper MapHelper(CastFieldChecked<FMapProperty>(Path.Property), Path.Value);
			MapHelper.AddPair(NewKey, NewValue);
		}
		else
		{
			Path.Property->CopyCompleteValue(Path.Value, NewValue);
		}
	}

	/** Stage components (not PIE copies) whose archetype is Template and whose value at Path still equals the template's. */
	static TArray<UObject*> FindInheritingInstances(UObject* Template, const FString& Path, const FResolvedConfigPath& TemplatePath)
	{
		TArray<UObject*> Instances;
		Template->GetArchetypeInstances(Instances);

		TArray<UObject*> InheritingInstances;
		for (UObject* Instance : Instances)
		{
			if (!IsValid(Instance) || Instance->IsTemplate() || Instance->GetArchetype() != Template
				|| Instance->GetPackage()->HasAnyPackageFlags(PKG_PlayInEditor))
			{
				continue;
			}

			// For a new map key, both resolve to the map, which must be the same
			FResolvedConfigPath InstancePath;
			FString Error;
			if (ResolveConfigPath(Instance, Path, InstancePath, Error, EResolveFlags::AllowNewMapKey)
				&& InstancePath.Property == TemplatePath.Property
				&& InstancePath.NewMapKey.IsSet() == TemplatePath.NewMapKey.IsSet()
				&& TemplatePath.Property->Identical(InstancePath.Value, TemplatePath.Value, PPF_DeepComparison))
			{
				InheritingInstances.Add(Instance);
			}
		}

		return InheritingInstances;
	}

	/** The first field under Struct, at any depth, that differs between OldValue and NewValue and that Rules refuse, with OutReason; null if none. */
	static const FProperty* FindRefusedFieldChange(const UStruct* Struct, const void* OldValue, const void* NewValue, const FSetRules& Rules, FString& OutReason, int32 Depth = 0)
	{
		if (Depth > MaxStructDepth)
		{
			return nullptr;
		}

		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			for (int32 Index = 0; Index < It->ArrayDim; ++Index)
			{
				const void* OldField = It->ContainerPtrToValuePtr<void>(OldValue, Index);
				const void* NewField = It->ContainerPtrToValuePtr<void>(NewValue, Index);
				if (It->Identical(OldField, NewField, PPF_DeepComparison))
				{
					continue;
				}

				OutReason = Rules.GetFieldDenial(*It);
				if (!OutReason.IsEmpty())
				{
					return *It;
				}

				// A struct with native identity (FSoftObjectPath) is one value: its fields are internal
				const FStructProperty* FieldStruct = CastField<FStructProperty>(*It);
				if (FieldStruct && (FieldStruct->Struct->StructFlags & STRUCT_IdenticalNative) == 0)
				{
					if (const FProperty* NestedField = FindRefusedFieldChange(FieldStruct->Struct, OldField, NewField, Rules, OutReason, Depth + 1))
					{
						return NestedField;
					}
				}
			}
		}

		return nullptr;
	}

	/**
	 * Sets the value at Path under Root from the JSON text Json, in one transaction. Root is the asset's config, one of its
	 * subobjects or a component template (placed stages follow through config template propagation, or here for
	 * components), or with ESetFlags::Stage the same on a placed stage, when Blueprint may be null.
	 * RootName describes Root in errors. Returns false if it raised.
	 */
	static bool SetPropertyAtPath(const TCHAR* FunctionName, UDisplayClusterBlueprint* Blueprint, UObject* Root, const FString& RootName,
		const FString& Path, const FString& Json, ESetFlags Flags = ESetFlags::None)
	{
		FResolvedConfigPath Resolved;
		FString Error;
		const bool bResolved = ResolveConfigPath(Root, Path, Resolved, Error, EResolveFlags::AllowNewMapKey);

		const UActorComponent* Component = Cast<UActorComponent>(Root);
		const FSetRules Rules(FunctionName, EnumHasAnyFlags(Flags, ESetFlags::Stage), Component && Component->IsCreatedByConstructionScript());

		// Also when the path fails past such a property (Cluster.Nodes.Node_0)
		for (const FProperty* ChainProperty : Resolved.Chain)
		{
			const FString DedicatedDenial = Rules.GetDedicatedDenial(ChainProperty);
			if (!DedicatedDenial.IsEmpty())
			{
				RaiseError(FString::Printf(TEXT("%s: '%s' %s"), FunctionName, *Path, *DedicatedDenial));
				return false;
			}
		}

		if (!bResolved)
		{
			RaiseError(FString::Printf(TEXT("%s: path '%s' doesn't resolve on %s: %s"), FunctionName, *Path, *RootName, *Error));
			return false;
		}

		// A path through the stage's config into another object (its time step) ends in what its construction script copies from the asset
		if (Rules.IsStage() && Root->IsA<UDisplayClusterConfigurationData_Base>() && !Resolved.Owner->IsA<UDisplayClusterConfigurationData_Base>())
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' can't be set on a stage: it is in a %s, which the stage takes from its asset; use %s"),
				FunctionName, *Path, *Resolved.Owner->GetClass()->GetName(), *Rules.GetAssetFunctionName()));
			return false;
		}

		for (int32 ChainIndex = 0; ChainIndex < Resolved.Chain.Num(); ++ChainIndex)
		{
			FString Denial = GetAccessDenial(Resolved, ChainIndex, Rules);
			if (Denial.IsEmpty())
			{
				Denial = Rules.GetInstanceDataDenial(Resolved.Chain[ChainIndex]);
			}

			if (!Denial.IsEmpty())
			{
				RaiseError(FString::Printf(TEXT("%s: '%s' can't be set: %s %s"), FunctionName, *Path, *Resolved.Chain[ChainIndex]->GetName(), *Denial));
				return false;
			}
		}

		const TSharedPtr<FJsonValue> JsonValue = ParseJsonValue(FunctionName, Json);
		if (!JsonValue.IsValid())
		{
			return false;
		}

		const FMapProperty* NewKeyMap = Resolved.NewMapKey.IsSet() ? CastField<FMapProperty>(Resolved.Property) : nullptr;
		FProperty* ValueProperty = NewKeyMap ? NewKeyMap->ValueProp : Resolved.Property;

		FPropertyValue NewKey(NewKeyMap ? NewKeyMap->KeyProp : nullptr);
		if (NewKeyMap && !ConvertMapKey(NewKeyMap->KeyProp, Resolved.NewMapKey.GetValue(), NewKey.Get()))
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' is not a valid key of %s"), FunctionName, *Resolved.NewMapKey.GetValue(), *NewKeyMap->GetName()));
			return false;
		}

		// A struct starts from its current value, so that a JSON object sets only the fields it names; containers are replaced
		FPropertyValue NewValue(ValueProperty);
		if (NewKeyMap == nullptr && ValueProperty->IsA<FStructProperty>())
		{
			ValueProperty->CopyCompleteValue(NewValue.Get(), Resolved.Value);
		}

		if (!ConvertJsonValue(FunctionName, Path, JsonValue, ValueProperty, NewValue.Get(), Rules))
		{
			return false;
		}

		const FProperty* EndMember = Resolved.Chain.Last();
		if (EndMember->HasAnyPropertyFlags(CPF_EditFixedSize)
			&& (NewKeyMap != nullptr || (Resolved.Property == EndMember && GetNumElements(ValueProperty, NewValue.Get()) != GetNumElements(ValueProperty, Resolved.Value))))
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' can't be set: %s has a fixed number of elements"), FunctionName, *Path, *EndMember->GetName()));
			return false;
		}

		if (NewKeyMap == nullptr)
		{
			// A struct written whole (Cluster.PrimaryNode, or CameraSettings on a stage) must not change a field the path couldn't name
			const FStructProperty* StructProperty = CastField<FStructProperty>(ValueProperty);
			if (StructProperty && (StructProperty->Struct->StructFlags & STRUCT_IdenticalNative) == 0)
			{
				FString Reason;
				if (const FProperty* Field = FindRefusedFieldChange(StructProperty->Struct, Resolved.Value, NewValue.Get(), Rules, Reason))
				{
					RaiseError(FString::Printf(TEXT("%s: '%s' would change %s, which %s"), FunctionName, *Path, *Field->GetName(), *Reason));
					return false;
				}
			}
		}

		if (EnumHasAnyFlags(Flags, ESetFlags::ValidateOnly))
		{
			return true;
		}

		if (NewKeyMap == nullptr && ValueProperty->Identical(Resolved.Value, NewValue.Get(), PPF_DeepComparison))
		{
			return true;
		}

		// Config objects copy the change to the stages themselves (UDisplayClusterConfigurationData_Base); components don't
		TArray<UObject*> Instances;
		if (EnumHasAnyFlags(Flags, ESetFlags::Component))
		{
			Instances = FindInheritingInstances(Root, Path, Resolved);
		}

		FScopedTransaction Transaction(FText::Format(LOCTEXT("SetPropertyAtPath", "Set {0}"), FText::FromString(Path)), !GIsTransacting);

		// The instances' PostEditChange reruns their actors' construction scripts, which keep component values that differ
		// from the template, so the instances must hold the new value by then
		EditResolvedValue(Resolved, [&Resolved, &NewValue, &NewKey, &Instances, &Path]()
		{
			WriteValue(Resolved, NewValue.Get(), NewKey.Get());

			for (UObject* Instance : Instances)
			{
				FResolvedConfigPath InstancePath;
				FString InstanceError;
				if (ResolveConfigPath(Instance, Path, InstancePath, InstanceError, EResolveFlags::AllowNewMapKey))
				{
					Instance->Modify();
					WriteValue(InstancePath, NewValue.Get(), NewKey.Get());
				}
			}
		});

		// A stage's edit dirties only its level (through Modify)
		if (!Rules.IsStage())
		{
			FDisplayClusterConfiguratorUtils::MarkDisplayClusterBlueprintAsModified(Blueprint, false);
			Blueprint->MarkPackageDirty();
		}
		return true;
	}

	/** The asset's config, or null with an error raised when Blueprint is null or has no compiled config. */
	static UDisplayClusterConfigurationData* GetConfigOrRaise(const TCHAR* FunctionName, UDisplayClusterBlueprint* Blueprint)
	{
		if (Blueprint == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: Blueprint is null"), FunctionName));
			return nullptr;
		}

		UDisplayClusterConfigurationData* Config = Blueprint->GetOrLoadConfig();
		if (Config == nullptr || !IsValid(Config->Cluster))
		{
			RaiseError(FString::Printf(TEXT("%s: %s has no cluster configuration; compile the asset first"), FunctionName, *Blueprint->GetPathName()));
			return nullptr;
		}

		return Config;
	}

	static bool IsHostUsed(const UDisplayClusterConfigurationCluster* Cluster, const FString& Host)
	{
		for (const TPair<FString, TObjectPtr<UDisplayClusterConfigurationClusterNode>>& NodePair : Cluster->Nodes)
		{
			if (IsValid(NodePair.Value) && NodePair.Value->Host == Host)
			{
				return true;
			}
		}

		return false;
	}

	/**
	 * The template the Blueprint editor edits for ComponentName: an editable native component or one added in Blueprint.
	 * Raises and returns null if there is none, or the component is added in a parent Blueprint.
	 */
	static UActorComponent* FindComponentTemplateOrRaise(const TCHAR* FunctionName, UDisplayClusterBlueprint* Blueprint, const FString& ComponentName)
	{
		TArray<FString> Names;

		const AActor* DefaultActor = Blueprint->GeneratedClass ? Cast<AActor>(Blueprint->GeneratedClass->GetDefaultObject(false)) : nullptr;
		if (DefaultActor != nullptr)
		{
			TInlineComponentArray<UActorComponent*> NativeComponents;
			DefaultActor->GetComponents(NativeComponents);
			for (UActorComponent* Component : NativeComponents)
			{
				if (Component == nullptr || FComponentEditorUtils::GetPropertyForEditableNativeComponent(Component) == nullptr)
				{
					continue;
				}

				const FName VariableName = FComponentEditorUtils::FindVariableNameGivenComponentInstance(Component);
				const FString Name = VariableName.IsNone() ? Component->GetName() : VariableName.ToString();
				if (Name.Equals(ComponentName, ESearchCase::IgnoreCase))
				{
					return Component;
				}
				Names.Add(Name);
			}
		}

		if (Blueprint->SimpleConstructionScript != nullptr)
		{
			for (USCS_Node* Node : Blueprint->SimpleConstructionScript->GetAllNodes())
			{
				if (Node == nullptr || Node->ComponentTemplate == nullptr)
				{
					continue;
				}

				const FString Name = Node->GetVariableName().ToString();
				if (Name.Equals(ComponentName, ESearchCase::IgnoreCase))
				{
					return Node->ComponentTemplate;
				}
				Names.Add(Name);
			}
		}

		TArray<UBlueprint*> Hierarchy;
		UBlueprint::GetBlueprintHierarchyFromClass(Blueprint->GeneratedClass, Hierarchy);
		for (const UBlueprint* Parent : Hierarchy)
		{
			if (Parent != Blueprint && Parent->SimpleConstructionScript != nullptr && Parent->SimpleConstructionScript->FindSCSNode(FName(*ComponentName)) != nullptr)
			{
				RaiseError(FString::Printf(TEXT("%s: the component '%s' is added in %s; set it on that asset"), FunctionName, *ComponentName, *Parent->GetPathName()));
				return nullptr;
			}
		}

		RaiseError(FString::Printf(TEXT("%s: %s has no component '%s' (its components: %s)"), FunctionName, *Blueprint->GetName(), *ComponentName,
			Names.IsEmpty() ? TEXT("none") : *FString::Join(Names, TEXT(", "))));
		return nullptr;
	}

	/** The stage's own config, or null with an error raised when RootActor isn't a placed stage with a config of its own and a cluster. */
	static UDisplayClusterConfigurationData* GetStageConfigOrRaise(const TCHAR* FunctionName, ADisplayClusterRootActor* RootActor)
	{
		UDisplayClusterConfigurationData* StageConfig = nullptr;
		UDisplayClusterConfigurationData* AssetConfig = nullptr;
		if (!GetStageAndAssetConfigs(FunctionName, RootActor, StageConfig, AssetConfig))
		{
			return nullptr;
		}

		if (!IsValid(StageConfig->Cluster))
		{
			RaiseError(FString::Printf(TEXT("%s: %s has no cluster configuration (recompile its nDisplay asset)"), FunctionName, *RootActor->GetName()));
			return nullptr;
		}

		return StageConfig;
	}

	/**
	 * The component of a placed stage that the level editor can edit, named like FindComponentTemplateOrRaise names it.
	 * Construction script components are skipped: each rerun makes them again. Raises and returns null if there is none.
	 */
	static UActorComponent* FindStageComponentOrRaise(const TCHAR* FunctionName, ADisplayClusterRootActor* RootActor, const FString& ComponentName)
	{
		TArray<FString> Names;

		TInlineComponentArray<UActorComponent*> Components;
		RootActor->GetComponents(Components);
		for (UActorComponent* Component : Components)
		{
			if (!FComponentEditorUtils::CanEditComponentInstance(Component, nullptr, false))
			{
				continue;
			}

			const FName VariableName = FComponentEditorUtils::FindVariableNameGivenComponentInstance(Component);
			const FString Name = VariableName.IsNone() ? Component->GetName() : VariableName.ToString();
			if (Name.Equals(ComponentName, ESearchCase::IgnoreCase) || Component->GetName().Equals(ComponentName, ESearchCase::IgnoreCase))
			{
				return Component;
			}
			Names.Add(Name);
		}

		RaiseError(FString::Printf(TEXT("%s: %s has no component '%s' that can be edited (its components: %s)"), FunctionName, *RootActor->GetName(), *ComponentName,
			Names.IsEmpty() ? TEXT("none") : *FString::Join(Names, TEXT(", "))));
		return nullptr;
	}
}

void UDisplayClusterConfiguratorEditorSubsystem::SetConfigProperty(UDisplayClusterBlueprint* Blueprint, const FString& PropertyPath, const FString& Value)
{
	using namespace UE::DisplayClusterConfigurator::PropertySetters;

	const TCHAR* FunctionName = TEXT("SetConfigProperty");
	if (UDisplayClusterConfigurationData* Config = GetConfigOrRaise(FunctionName, Blueprint))
	{
		SetPropertyAtPath(FunctionName, Blueprint, Config, FString::Printf(TEXT("the config of %s"), *Blueprint->GetName()), PropertyPath, Value);
	}
}

void UDisplayClusterConfiguratorEditorSubsystem::SetNodeProperty(UDisplayClusterBlueprint* Blueprint, const FString& NodeId, const FString& PropertyPath, const FString& Value)
{
	using namespace UE::DisplayClusterConfigurator::PropertySetters;

	const TCHAR* FunctionName = TEXT("SetNodeProperty");
	UDisplayClusterConfigurationData* Config = GetConfigOrRaise(FunctionName, Blueprint);
	if (Config == nullptr)
	{
		return;
	}

	UDisplayClusterConfigurationClusterNode* Node = Config->Cluster->Nodes.FindRef(NodeId).Get();
	if (!IsValid(Node))
	{
		RaiseError(FString::Printf(TEXT("%s: %s has no cluster node '%s'"), FunctionName, *Blueprint->GetName(), *NodeId));
		return;
	}

	SetPropertyAtPath(FunctionName, Blueprint, Node, FString::Printf(TEXT("node '%s'"), *NodeId), PropertyPath, Value);
}

void UDisplayClusterConfiguratorEditorSubsystem::SetViewportProperty(UDisplayClusterBlueprint* Blueprint, const FString& ViewportId, const FString& PropertyPath, const FString& Value)
{
	using namespace UE::DisplayClusterConfigurator::PropertySetters;

	const TCHAR* FunctionName = TEXT("SetViewportProperty");
	UDisplayClusterConfigurationData* Config = GetConfigOrRaise(FunctionName, Blueprint);
	if (Config == nullptr)
	{
		return;
	}

	UDisplayClusterConfigurationViewport* Viewport = UE::DisplayClusterConfiguratorReferenceFixup::FindViewportInCluster(Config->Cluster, ViewportId);
	if (!IsValid(Viewport))
	{
		RaiseError(FString::Printf(TEXT("%s: %s has no viewport '%s'"), FunctionName, *Blueprint->GetName(), *ViewportId));
		return;
	}

	SetPropertyAtPath(FunctionName, Blueprint, Viewport, FString::Printf(TEXT("viewport '%s'"), *ViewportId), PropertyPath, Value);
}

void UDisplayClusterConfiguratorEditorSubsystem::SetHostProperty(UDisplayClusterBlueprint* Blueprint, const FString& Host, const FString& PropertyPath, const FString& Value)
{
	using namespace UE::DisplayClusterConfigurator::PropertySetters;

	const TCHAR* FunctionName = TEXT("SetHostProperty");
	UDisplayClusterConfigurationData* Config = GetConfigOrRaise(FunctionName, Blueprint);
	if (Config == nullptr)
	{
		return;
	}

	UDisplayClusterConfigurationCluster* Cluster = Config->Cluster;
	if (Host.IsEmpty() || !IsHostUsed(Cluster, Host))
	{
		RaiseError(FString::Printf(TEXT("%s: no cluster node of %s uses the host '%s'"), FunctionName, *Blueprint->GetName(), *Host));
		return;
	}

	const FString RootName = FString::Printf(TEXT("host '%s'"), *Host);
	UDisplayClusterConfigurationHostDisplayData* HostData = Cluster->HostDisplayData.FindRef(Host);
	if (IsValid(HostData))
	{
		SetPropertyAtPath(FunctionName, Blueprint, HostData, RootName, PropertyPath, Value);
		return;
	}

	// The Output Mapping view creates a host's layout lazily: check the change on a default layout, then create the layout with it
	if (!SetPropertyAtPath(FunctionName, Blueprint, GetMutableDefault<UDisplayClusterConfigurationHostDisplayData>(), RootName, PropertyPath, Value, ESetFlags::ValidateOnly))
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("SetHostProperty", "Set Host Property"), !GIsTransacting);
	Cluster->Modify();
	HostData = UE::DisplayClusterConfiguratorClusterUtils::FindOrCreateHostDisplayData(Cluster, Host);
	if (HostData == nullptr)
	{
		Transaction.Cancel();
		RaiseError(FString::Printf(TEXT("%s: creating the layout of host '%s' failed"), FunctionName, *Host));
		return;
	}

	if (!SetPropertyAtPath(FunctionName, Blueprint, HostData, RootName, PropertyPath, Value))
	{
		Transaction.Cancel();
	}
}

void UDisplayClusterConfiguratorEditorSubsystem::SetComponentProperty(UDisplayClusterBlueprint* Blueprint, const FString& ComponentName, const FString& PropertyPath, const FString& Value)
{
	using namespace UE::DisplayClusterConfigurator::PropertySetters;

	const TCHAR* FunctionName = TEXT("SetComponentProperty");
	if (Blueprint == nullptr)
	{
		RaiseError(FString::Printf(TEXT("%s: Blueprint is null"), FunctionName));
		return;
	}

	if (UActorComponent* Template = FindComponentTemplateOrRaise(FunctionName, Blueprint, ComponentName))
	{
		SetPropertyAtPath(FunctionName, Blueprint, Template, FString::Printf(TEXT("component '%s'"), *ComponentName), PropertyPath, Value, ESetFlags::Component);
	}
}

void UDisplayClusterConfiguratorEditorSubsystem::SetStageConfigProperty(ADisplayClusterRootActor* RootActor, const FString& PropertyPath, const FString& Value)
{
	using namespace UE::DisplayClusterConfigurator::PropertySetters;

	const TCHAR* FunctionName = TEXT("SetStageConfigProperty");
	if (UDisplayClusterConfigurationData* StageConfig = GetStageConfigOrRaise(FunctionName, RootActor))
	{
		SetPropertyAtPath(FunctionName, nullptr, StageConfig, FString::Printf(TEXT("the config of %s"), *RootActor->GetName()), PropertyPath, Value, ESetFlags::Stage);
	}
}

void UDisplayClusterConfiguratorEditorSubsystem::SetStageNodeProperty(ADisplayClusterRootActor* RootActor, const FString& NodeId, const FString& PropertyPath, const FString& Value)
{
	using namespace UE::DisplayClusterConfigurator::PropertySetters;

	const TCHAR* FunctionName = TEXT("SetStageNodeProperty");
	UDisplayClusterConfigurationData* StageConfig = GetStageConfigOrRaise(FunctionName, RootActor);
	if (StageConfig == nullptr)
	{
		return;
	}

	UDisplayClusterConfigurationClusterNode* Node = StageConfig->Cluster->Nodes.FindRef(NodeId).Get();
	if (!IsValid(Node))
	{
		RaiseError(FString::Printf(TEXT("%s: %s has no cluster node '%s'"), FunctionName, *RootActor->GetName(), *NodeId));
		return;
	}

	SetPropertyAtPath(FunctionName, nullptr, Node, FString::Printf(TEXT("node '%s' of %s"), *NodeId, *RootActor->GetName()), PropertyPath, Value, ESetFlags::Stage);
}

void UDisplayClusterConfiguratorEditorSubsystem::SetStageViewportProperty(ADisplayClusterRootActor* RootActor, const FString& ViewportId, const FString& PropertyPath, const FString& Value)
{
	using namespace UE::DisplayClusterConfigurator::PropertySetters;

	const TCHAR* FunctionName = TEXT("SetStageViewportProperty");
	UDisplayClusterConfigurationData* StageConfig = GetStageConfigOrRaise(FunctionName, RootActor);
	if (StageConfig == nullptr)
	{
		return;
	}

	UDisplayClusterConfigurationViewport* Viewport = UE::DisplayClusterConfiguratorReferenceFixup::FindViewportInCluster(StageConfig->Cluster, ViewportId);
	if (!IsValid(Viewport))
	{
		RaiseError(FString::Printf(TEXT("%s: %s has no viewport '%s'"), FunctionName, *RootActor->GetName(), *ViewportId));
		return;
	}

	SetPropertyAtPath(FunctionName, nullptr, Viewport, FString::Printf(TEXT("viewport '%s' of %s"), *ViewportId, *RootActor->GetName()), PropertyPath, Value, ESetFlags::Stage);
}

void UDisplayClusterConfiguratorEditorSubsystem::SetStageComponentProperty(ADisplayClusterRootActor* RootActor, const FString& ComponentName, const FString& PropertyPath, const FString& Value)
{
	using namespace UE::DisplayClusterConfigurator::PropertySetters;

	const TCHAR* FunctionName = TEXT("SetStageComponentProperty");
	if (GetStageConfigOrRaise(FunctionName, RootActor) == nullptr)
	{
		return;
	}

	if (UActorComponent* Component = FindStageComponentOrRaise(FunctionName, RootActor, ComponentName))
	{
		SetPropertyAtPath(FunctionName, nullptr, Component, FString::Printf(TEXT("component '%s' of %s"), *ComponentName, *RootActor->GetName()), PropertyPath, Value, ESetFlags::Stage);
	}
}

#undef LOCTEXT_NAMESPACE
