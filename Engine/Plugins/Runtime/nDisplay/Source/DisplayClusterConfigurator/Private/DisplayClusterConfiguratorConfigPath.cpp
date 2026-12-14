// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DisplayClusterConfiguratorConfigPath.h"

#include "Blueprints/DisplayClusterBlueprintGeneratedClass.h"
#include "DisplayClusterConfigurationTypes.h"
#include "DisplayClusterConfigurationTypes_Base.h"
#include "DisplayClusterRootActor.h"
#include "DisplayClusterScriptErrors.h"
#include "UObject/UnrealType.h"

namespace UE::DisplayClusterConfigurator::ConfigPath
{
	/** A C++ property name compared to a path segment, which may be snake_case ("enable_inner_frustums" for bEnableInnerFrustums). */
	static bool DoesPropertyNameMatch(const FProperty* Property, const FString& Segment)
	{
		const FString Name = Property->GetName();
		if (Name.Equals(Segment, ESearchCase::IgnoreCase))
		{
			return true;
		}

		auto Normalize = [](FString InName, bool bStripBoolPrefix)
		{
			if (bStripBoolPrefix && InName.Len() > 1 && InName[0] == TCHAR('b') && FChar::IsUpper(InName[1]))
			{
				InName.RightChopInline(1);
			}

			InName.ReplaceInline(TEXT("_"), TEXT(""));
			return InName.ToLower();
		};

		const bool bIsBool = Property->IsA<FBoolProperty>();
		return Normalize(Name, bIsBool) == Normalize(Segment, false);
	}

	/** Splits "A.B[2].C" into A, B, 2, C. */
	static TArray<FString> SplitPath(const FString& Path)
	{
		FString Normalized = Path;
		Normalized.ReplaceInline(TEXT("["), TEXT("."));
		Normalized.ReplaceInline(TEXT("]"), TEXT(""));

		TArray<FString> Segments;
		Normalized.ParseIntoArray(Segments, TEXT("."), false);
		return Segments;
	}

	bool IsConfigDataProperty(const FProperty* Property)
	{
		return Property != nullptr
			&& !Property->HasAnyPropertyFlags(CPF_Transient | CPF_Config | CPF_Deprecated)
			&& Property->GetFName() != UDisplayClusterConfigurationData_Base::GetExportedObjectsMemberName();
	}

	/** Why Segment names no config data property of Struct: no such property, or one IsConfigDataProperty excludes. */
	static FString GetMissingPropertyError(const UStruct* Struct, const FString& Segment)
	{
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			if (!DoesPropertyNameMatch(*It, Segment))
			{
				continue;
			}

			const TCHAR* Reason = TEXT("internal");
			if (It->HasAnyPropertyFlags(CPF_Transient))
			{
				Reason = TEXT("transient");
			}
			else if (It->HasAnyPropertyFlags(CPF_Deprecated))
			{
				Reason = TEXT("deprecated");
			}
			else if (It->HasAnyPropertyFlags(CPF_Config))
			{
				Reason = TEXT("an ini setting");
			}

			return FString::Printf(TEXT("'%s' of %s is %s, not saved config data"), *It->GetName(), *Struct->GetName(), Reason);
		}

		return FString::Printf(TEXT("'%s' is not a property of %s"), *Segment, *Struct->GetName());
	}

	FString GetMapKeyText(const FProperty* KeyProperty, const void* KeyValue)
	{
		if (CastField<FStrProperty>(KeyProperty))
		{
			return *static_cast<const FString*>(KeyValue);
		}

		if (CastField<FNameProperty>(KeyProperty))
		{
			return static_cast<const FName*>(KeyValue)->ToString();
		}

		FString KeyText;
		KeyProperty->ExportTextItem_Direct(KeyText, KeyValue, nullptr, nullptr, PPF_None);
		return KeyText;
	}

	UObject* GetConfigSubobject(const FProperty* Property, const void* Value, const UObject* Root)
	{
		const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
		UObject* Object = ObjectProperty ? ObjectProperty->GetObjectPropertyValue(Value) : nullptr;
		return (Object && Root && Object->IsIn(Root)) ? Object : nullptr;
	}

	bool ResolveConfigPath(UObject* Root, const FString& Path, FResolvedConfigPath& OutResolved, FString& OutError, EResolveFlags Flags)
	{
		OutResolved = FResolvedConfigPath();

		const TArray<FString> Segments = SplitPath(Path);
		if (Root == nullptr || Segments.IsEmpty())
		{
			OutError = TEXT("the path is empty");
			return false;
		}

		// Resolved in place, so that a failure leaves what resolved before the failing segment
		OutResolved.Owner = Root;
		void* Container = Root;
		const UStruct* Struct = Root->GetClass();
		FProperty*& Property = OutResolved.Property;
		void*& Value = OutResolved.Value;

		for (int32 SegmentIndex = 0; SegmentIndex < Segments.Num(); ++SegmentIndex)
		{
			const FString& Segment = Segments[SegmentIndex];
			if (Segment.IsEmpty())
			{
				OutError = TEXT("it has an empty segment");
				return false;
			}

			// A subobject value: continue in the subobject
			if (Property != nullptr)
			{
				if (UObject* Subobject = GetConfigSubobject(Property, Value, Root))
				{
					OutResolved.Owner = Subobject;
					Container = Subobject;
					Struct = Subobject->GetClass();
					OutResolved.Chain.Reset();
					OutResolved.ChainContainers.Reset();
					Property = nullptr;
					Value = nullptr;
				}
			}

			if (Property == nullptr || CastField<FStructProperty>(Property))
			{
				// A property of the current class or struct
				FProperty* FoundProperty = nullptr;
				for (TFieldIterator<FProperty> It(Struct); It; ++It)
				{
					if (IsConfigDataProperty(*It) && DoesPropertyNameMatch(*It, Segment))
					{
						FoundProperty = *It;
						break;
					}
				}

				if (FoundProperty == nullptr)
				{
					OutError = GetMissingPropertyError(Struct, Segment);
					return false;
				}

				OutResolved.Chain.Add(FoundProperty);
				OutResolved.ChainContainers.Add({ Struct, Container });
				Property = FoundProperty;
				Value = Property->ContainerPtrToValuePtr<void>(Container);
			}
			else if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
			{
				FScriptArrayHelper ArrayHelper(ArrayProperty, Value);
				const int32 Index = Segment.IsNumeric() ? FCString::Atoi(*Segment) : INDEX_NONE;
				if (!ArrayHelper.IsValidIndex(Index))
				{
					OutError = FString::Printf(TEXT("'%s' is not an index of %s (%d elements)"), *Segment, *ArrayProperty->GetName(), ArrayHelper.Num());
					return false;
				}

				Property = ArrayProperty->Inner;
				Value = ArrayHelper.GetRawPtr(Index);
			}
			else if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
			{
				FScriptMapHelper MapHelper(MapProperty, Value);
				void* ElementValue = nullptr;
				for (int32 Index = 0; Index < MapHelper.GetMaxIndex(); ++Index)
				{
					if (MapHelper.IsValidIndex(Index) && GetMapKeyText(MapProperty->KeyProp, MapHelper.GetKeyPtr(Index)) == Segment)
					{
						ElementValue = MapHelper.GetValuePtr(Index);
						break;
					}
				}

				if (ElementValue == nullptr)
				{
					// Property and Value stay the map
					if (EnumHasAnyFlags(Flags, EResolveFlags::AllowNewMapKey) && SegmentIndex == Segments.Num() - 1)
					{
						OutResolved.NewMapKey = Segment;
						break;
					}

					OutError = FString::Printf(TEXT("'%s' is not a key of %s"), *Segment, *MapProperty->GetName());
					return false;
				}

				Property = MapProperty->ValueProp;
				Value = ElementValue;
			}
			else
			{
				OutError = FString::Printf(TEXT("'%s' follows %s, which has no fields, keys or indices"), *Segment, *Property->GetName());
				return false;
			}

			// Descend into a struct value for the next segment
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
			{
				Container = Value;
				Struct = StructProperty->Struct;
			}
		}

		if (Property == nullptr || Value == nullptr)
		{
			OutError = TEXT("it doesn't name a property");
			return false;
		}

		// Copying a subobject pointer (or a container of them) would make the stage share the asset's objects.
		// Structs holding instanced media objects are copied shallowly, as the root actor's construction script does.
		const bool bIsSubobjectValue = GetConfigSubobject(Property, Value, Root) != nullptr
			|| Property->HasAnyPropertyFlags(CPF_InstancedReference)
			|| (!Property->IsA<FStructProperty>() && Property->HasAnyPropertyFlags(CPF_ContainsInstancedReference));
		if (bIsSubobjectValue || OutResolved.Chain.IsEmpty())
		{
			OutError = TEXT("it ends at a config object, not a value; add the name of one of its properties");
			return false;
		}

		return true;
	}

	void EditResolvedValue(const FResolvedConfigPath& Path, TFunctionRef<void()> Write)
	{
		if (!ensure(Path.Owner != nullptr && !Path.Chain.IsEmpty()))
		{
			return;
		}

		FEditPropertyChain PropertyChain;
		for (FProperty* ChainProperty : Path.Chain)
		{
			PropertyChain.AddTail(ChainProperty);
		}
		PropertyChain.SetActiveMemberPropertyNode(Path.Chain[0]);
		PropertyChain.SetActivePropertyNode(Path.Chain.Last());

		Path.Owner->Modify();
		Path.Owner->PreEditChange(PropertyChain);

		Write();

		FPropertyChangedEvent ChangedEvent(Path.Chain.Last(), EPropertyChangeType::ValueSet);
		FPropertyChangedChainEvent ChainEvent(PropertyChain, ChangedEvent);
		Path.Owner->PostEditChangeChainProperty(ChainEvent);
	}

	bool GetStageAndAssetConfigs(const TCHAR* FunctionName, ADisplayClusterRootActor* RootActor, UDisplayClusterConfigurationData*& OutStageConfig, UDisplayClusterConfigurationData*& OutAssetConfig)
	{
		using UE::DisplayCluster::Script::RaiseError;

		OutStageConfig = nullptr;
		OutAssetConfig = nullptr;

		if (RootActor == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: RootActor is null"), FunctionName));
			return false;
		}

		if (Cast<UDisplayClusterBlueprintGeneratedClass>(RootActor->GetClass()) == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: %s is not an instance of an nDisplay asset"), FunctionName, *RootActor->GetName()));
			return false;
		}

		if (RootActor->IsTemplate())
		{
			RaiseError(FString::Printf(TEXT("%s: %s is the asset's default object, not a placed stage"), FunctionName, *RootActor->GetName()));
			return false;
		}

		OutStageConfig = RootActor->GetConfigData();
		OutAssetConfig = RootActor->GetDefaultConfigDataFromAsset();
		if (OutStageConfig == nullptr || OutAssetConfig == nullptr || OutStageConfig == OutAssetConfig)
		{
			RaiseError(FString::Printf(TEXT("%s: %s has no config of its own (recompile its nDisplay asset)"), FunctionName, *RootActor->GetName()));
			return false;
		}

		return true;
	}
}
