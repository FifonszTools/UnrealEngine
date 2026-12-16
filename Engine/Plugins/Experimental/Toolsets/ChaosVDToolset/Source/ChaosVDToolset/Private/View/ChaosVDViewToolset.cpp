// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVDViewToolset.h"

#include "Algo/AllOf.h"
#include "ChaosVDSettingsManager.h"
#include "ChaosVDTabsIDs.h"
#include "ChaosVDToolsetShared.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Docking/TabManager.h"
#include "Scripting/ChaosVDScriptingLibrary.h"
#include "Settings/ChaosVDCoreSettings.h"
#include "ShowFlags.h"
#include "Subsystems/SubsystemCollection.h"
#include "ToolsetRegistry/UToolsetRegistry.h"
#include "ToolsetRegistry/ToolsetRegistrySubsystem.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/Docking/SDockTab.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ChaosVDViewToolset)

namespace UE::ChaosVDToolset::ViewTools
{
	const TCHAR* NoWindowError = TEXT("No CVD window is open. Open one with CvdShowFrame or the Chaos Visual Debugger menu.");
	const TCHAR* ViewportOptions = TEXT("FollowSelected, TranslucentSelection, FrameRateOverride");

	bool IsCvdWindowOpen()
	{
		return FGlobalTabmanager::Get()->FindExistingLiveTab(FChaosVDTabID::ChaosVisualDebuggerTab).IsValid();
	}

	bool ParseBool(const FString& Text, bool& bOutValue)
	{
		if (Text.Equals(TEXT("true"), ESearchCase::IgnoreCase) || Text == TEXT("1") || Text.Equals(TEXT("on"), ESearchCase::IgnoreCase))
		{
			bOutValue = true;
			return true;
		}
		if (Text.Equals(TEXT("false"), ESearchCase::IgnoreCase) || Text == TEXT("0") || Text.Equals(TEXT("off"), ESearchCase::IgnoreCase))
		{
			bOutValue = false;
			return true;
		}
		return false;
	}

	/** Non-abstract CVD settings classes, sorted by name. */
	TArray<UClass*> GetSettingsClasses()
	{
		TArray<UClass*> Derived;
		GetDerivedClasses(UChaosVDSettingsObjectBase::StaticClass(), Derived, /* bRecursive = */ true);
		TArray<UClass*> Classes;
		for (UClass* Class : Derived)
		{
			if (Class && !Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
			{
				Classes.Add(Class);
			}
		}
		Classes.Sort([](const UClass& A, const UClass& B) { return A.GetName() < B.GetName(); });
		return Classes;
	}

	TArray<FString> GetClassNames(TConstArrayView<UClass*> Classes, const FString& Filter)
	{
		TArray<FString> Names;
		for (const UClass* Class : Classes)
		{
			if (Filter.IsEmpty() || Class->GetName().Contains(Filter))
			{
				Names.Add(Class->GetName());
			}
		}
		return Names;
	}

	UClass* FindSettingsClass(const FString& Name, FString& OutError)
	{
		const bool bHasPrefix = Name.Len() > 1 && Name[0] == TEXT('U') && FChar::IsUpper(Name[1]);
		const FString ShortName = bHasPrefix ? Name.RightChop(1) : Name;
		const TArray<UClass*> Classes = GetSettingsClasses();
		for (UClass* Class : Classes)
		{
			if (Class->GetName().Equals(ShortName, ESearchCase::IgnoreCase))
			{
				return Class;
			}
		}

		TArray<FString> Candidates = GetClassNames(Classes, ShortName);
		if (Candidates.IsEmpty())
		{
			Candidates = GetClassNames(Classes, FString());
		}
		OutError = FString::Printf(TEXT("Unknown settings class '%s'. Did you mean: %s?"), *Name, *FString::Join(Candidates, TEXT(", ")));
		return nullptr;
	}

	/** Properties a user can change in the CVD menus, plus the private config flags behind them. */
	bool IsExposedProperty(const FProperty* Property)
	{
		return Property->HasAnyPropertyFlags(CPF_Config | CPF_Edit) && !Property->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated);
	}

	/** Exposed properties of a settings class, or every member of a struct. */
	TArray<const FProperty*> GetExposedProperties(const UStruct* Struct, bool bSettingsClass)
	{
		TArray<const FProperty*> Properties;
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			if (!bSettingsClass || IsExposedProperty(*It))
			{
				Properties.Add(*It);
			}
		}
		return Properties;
	}

	TArray<FString> GetPropertyNames(TConstArrayView<const FProperty*> Properties)
	{
		TArray<FString> Names;
		for (const FProperty* Property : Properties)
		{
			Names.Add(Property->GetName());
		}
		return Names;
	}

	const FProperty* FindPropertyIgnoreCase(TConstArrayView<const FProperty*> Properties, const FString& Name)
	{
		const FProperty* const* Found = Properties.FindByPredicate([&Name](const FProperty* Property) { return Property->GetName().Equals(Name, ESearchCase::IgnoreCase); });
		return Found ? *Found : nullptr;
	}

	struct FFlag
	{
		FString Name;
		uint64 Mask = 0;
	};

	/** Number of entries of an enum without the generated _MAX. */
	int32 NumRealEnums(const UEnum* Enum)
	{
		return Enum->NumEnums() - (Enum->ContainsExistingMax() ? 1 : 0);
	}

	/** The flag enum of a Bitmask property, or null when the property is not a bitmask. */
	const UEnum* GetBitmaskEnum(const FProperty* Property)
	{
		if (!Property->IsA<FNumericProperty>() || !Property->HasMetaData(TEXT("Bitmask")))
		{
			return nullptr;
		}
		const FString& EnumPath = Property->GetMetaData(TEXT("BitmaskEnum"));
		if (EnumPath.IsEmpty())
		{
			return nullptr;
		}
		if (const UEnum* Enum = FindObject<UEnum>(nullptr, *EnumPath))
		{
			return Enum;
		}

		// The metadata can name the wrong module; the enum name alone is unique enough for settings flags.
		FString EnumName = EnumPath;
		EnumPath.Split(TEXT("."), nullptr, &EnumName, ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		return FindFirstObject<UEnum>(*EnumName, EFindFirstObjectOptions::NativeFirst);
	}

	TArray<FFlag> GetFlags(const UEnum* Enum)
	{
		const bool bValuesAreMasks = Enum->HasMetaData(TEXT("UseEnumValuesAsMaskValuesInEditor"));
		TArray<FFlag> Flags;
		for (int32 Index = 0; Index < NumRealEnums(Enum); ++Index)
		{
			if (Enum->HasMetaData(TEXT("Hidden"), Index))
			{
				continue;
			}
			const int64 Value = Enum->GetValueByIndex(Index);
			const uint64 Mask = bValuesAreMasks ? static_cast<uint64>(Value) : (Value >= 0 && Value < 64 ? uint64(1) << Value : 0);
			if (Mask != 0)
			{
				Flags.Add({ Enum->GetNameStringByIndex(Index), Mask });
			}
		}
		return Flags;
	}

	TArray<FString> GetFlagNames(TConstArrayView<FFlag> Flags)
	{
		TArray<FString> Names;
		for (const FFlag& Flag : Flags)
		{
			Names.Add(Flag.Name);
		}
		return Names;
	}

	FString FormatFlags(TConstArrayView<FFlag> Flags, uint64 Value)
	{
		TArray<FString> Names;
		uint64 Remaining = Value;
		for (const FFlag& Flag : Flags)
		{
			if ((Value & Flag.Mask) == Flag.Mask)
			{
				Names.Add(Flag.Name);
				Remaining &= ~Flag.Mask;
			}
		}
		if (Remaining != 0)
		{
			Names.Add(FString::Printf(TEXT("%llu"), Remaining));
		}
		return Names.IsEmpty() ? FString(TEXT("None")) : FString::Join(Names, TEXT("|"));
	}

	/** Parses "A|B" (absolute) or "+A -B" (relative to Current) flag text. */
	bool ParseFlags(TConstArrayView<FFlag> Flags, const FString& Text, uint64 Current, uint64& OutValue, FString& OutError)
	{
		TArray<FString> Tokens;
		Text.Replace(TEXT("|"), TEXT(" ")).Replace(TEXT(","), TEXT(" ")).ParseIntoArrayWS(Tokens);
		if (Tokens.IsEmpty())
		{
			OutError = TEXT("The value is empty; pass flag names such as \"A|B\", \"+A -B\", or None to clear every flag.");
			return false;
		}
		const bool bRelative = Tokens.ContainsByPredicate([](const FString& Token) { return Token.StartsWith(TEXT("+")) || Token.StartsWith(TEXT("-")); });

		uint64 Value = bRelative ? Current : 0;
		for (const FString& Token : Tokens)
		{
			const bool bRemove = Token.StartsWith(TEXT("-"));
			const FString Name = (bRemove || Token.StartsWith(TEXT("+"))) ? Token.RightChop(1) : Token;
			if (Name.Equals(TEXT("None"), ESearchCase::IgnoreCase))
			{
				continue;
			}

			uint64 Mask = 0;
			if (const FFlag* Flag = Flags.FindByPredicate([&Name](const FFlag& Candidate) { return Candidate.Name.Equals(Name, ESearchCase::IgnoreCase); }))
			{
				Mask = Flag->Mask;
			}
			else if (Name.IsNumeric())
			{
				Mask = FCString::Strtoui64(*Name, nullptr, 10);
			}
			else
			{
				OutError = FString::Printf(TEXT("Unknown flag '%s'. Flags: %s."), *Name, *FString::Join(GetFlagNames(Flags), TEXT(", ")));
				return false;
			}
			Value = bRemove ? (Value & ~Mask) : (Value | Mask);
		}
		OutValue = Value;
		return true;
	}

	/** The enum of an enum property (enum class or TEnumAsByte), or null. */
	const UEnum* GetPropertyEnum(const FProperty* Property)
	{
		if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
		{
			return EnumProperty->GetEnum();
		}
		if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
		{
			return ByteProperty->GetIntPropertyEnum();
		}
		return nullptr;
	}

	const FNumericProperty* GetEnumUnderlyingProperty(const FProperty* Property)
	{
		if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
		{
			return EnumProperty->GetUnderlyingProperty();
		}
		return CastField<FNumericProperty>(Property);
	}

	TArray<FString> GetEnumOptions(const UEnum* Enum)
	{
		TArray<FString> Options;
		for (int32 Index = 0; Index < NumRealEnums(Enum); ++Index)
		{
			if (!Enum->HasMetaData(TEXT("Hidden"), Index))
			{
				Options.Add(Enum->GetNameStringByIndex(Index));
			}
		}
		return Options;
	}

	FString GetValueText(const UObject* Owner, const FProperty* Property, const void* ValuePtr)
	{
		if (const UEnum* FlagEnum = GetBitmaskEnum(Property))
		{
			return FormatFlags(GetFlags(FlagEnum), CastField<FNumericProperty>(Property)->GetUnsignedIntPropertyValue(ValuePtr));
		}
		if (const UEnum* Enum = GetPropertyEnum(Property))
		{
			return Enum->GetNameStringByValue(GetEnumUnderlyingProperty(Property)->GetSignedIntPropertyValue(ValuePtr));
		}
		if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
		{
			return BoolProperty->GetPropertyValue(ValuePtr) ? TEXT("True") : TEXT("False");
		}
		FString Text;
		Property->ExportText_Direct(Text, ValuePtr, ValuePtr, const_cast<UObject*>(Owner), PPF_None);
		return Text;
	}

	/** Writes Text into the value at ValuePtr. On failure the value may be partly written; callers pass a copy. */
	bool SetValueText(UObject* Owner, const FProperty* Property, void* ValuePtr, const FString& Text, FString& OutError)
	{
		if (const UEnum* FlagEnum = GetBitmaskEnum(Property))
		{
			const FNumericProperty* Numeric = CastField<FNumericProperty>(Property);
			uint64 Value = 0;
			if (!ParseFlags(GetFlags(FlagEnum), Text, Numeric->GetUnsignedIntPropertyValue(ValuePtr), Value, OutError))
			{
				return false;
			}
			Numeric->SetIntPropertyValue(ValuePtr, Value);
			return true;
		}
		if (const UEnum* Enum = GetPropertyEnum(Property))
		{
			for (int32 Index = 0; Index < NumRealEnums(Enum); ++Index)
			{
				if (Enum->GetNameStringByIndex(Index).Equals(Text, ESearchCase::IgnoreCase) || Enum->GetDisplayNameTextByIndex(Index).ToString().Equals(Text, ESearchCase::IgnoreCase))
				{
					GetEnumUnderlyingProperty(Property)->SetIntPropertyValue(ValuePtr, Enum->GetValueByIndex(Index));
					return true;
				}
			}
			OutError = FString::Printf(TEXT("'%s' is not a %s option. Options: %s."), *Text, *Enum->GetName(), *FString::Join(GetEnumOptions(Enum), TEXT(", ")));
			return false;
		}
		if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
		{
			bool bValue = false;
			if (!ParseBool(Text, bValue))
			{
				OutError = FString::Printf(TEXT("'%s' is not a bool; use true or false."), *Text);
				return false;
			}
			BoolProperty->SetPropertyValue(ValuePtr, bValue);
			return true;
		}
		if (Property->ImportText_Direct(*Text, ValuePtr, Owner, PPF_None) == nullptr)
		{
			OutError = FString::Printf(TEXT("Could not parse '%s' as %s."), *Text, *Property->GetCPPType());
			return false;
		}
		return true;
	}

	TSharedRef<FJsonObject> DescribeProperty(const UObject* Owner, const FProperty* Property)
	{
		const void* ValuePtr = Property->ContainerPtrToValuePtr<void>(Owner);
		TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
		Entry->SetStringField(TEXT("Name"), Property->GetName());
		Entry->SetStringField(TEXT("Type"), Property->GetCPPType());
		Entry->SetStringField(TEXT("Value"), GetValueText(Owner, Property, ValuePtr));
		if (const UEnum* FlagEnum = GetBitmaskEnum(Property))
		{
			Entry->SetArrayField(TEXT("Flags"), Private::MakeStringArrayJson(GetFlagNames(GetFlags(FlagEnum))));
		}
		else if (const UEnum* Enum = GetPropertyEnum(Property))
		{
			Entry->SetArrayField(TEXT("Options"), Private::MakeStringArrayJson(GetEnumOptions(Enum)));
		}
		else if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
		{
			Entry->SetArrayField(TEXT("Members"), Private::MakeStringArrayJson(GetPropertyNames(GetExposedProperties(StructProperty->Struct, /* bSettingsClass = */ false))));
		}
		return Entry;
	}
}

void UChaosVDViewToolset::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Collection.InitializeDependency<UToolsetRegistrySubsystem>();
	UToolsetRegistry::RegisterToolsetClass(UChaosVDViewToolset::StaticClass());
	bToolsetRegistered = UToolsetRegistry::IsToolsetClassRegistered(UChaosVDViewToolset::StaticClass());
}

void UChaosVDViewToolset::Deinitialize()
{
	if (bToolsetRegistered)
	{
		UToolsetRegistry::UnregisterToolsetClass(UChaosVDViewToolset::StaticClass());
		bToolsetRegistered = false;
	}
	Super::Deinitialize();
}

bool UChaosVDViewToolset::IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const
{
	return Provider->IsRestricted();
}

FString UChaosVDViewToolset::CvdListSettings(const FString& ClassFilter, const FString& PropertyFilter)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::ViewTools;

	const TArray<UClass*> Classes = GetSettingsClasses();
	TArray<TSharedPtr<FJsonValue>> ClassEntries;
	for (UClass* Class : Classes)
	{
		if (!ClassFilter.IsEmpty() && !Class->GetName().Contains(ClassFilter))
		{
			continue;
		}

		const UObject* Settings = FChaosVDSettingsManager::Get().GetSettingsObject(Class);
		if (!Settings)
		{
			continue;
		}

		TArray<TSharedPtr<FJsonValue>> PropertyEntries;
		for (const FProperty* Property : GetExposedProperties(Class, /* bSettingsClass = */ true))
		{
			if (PropertyFilter.IsEmpty() || Property->GetName().Contains(PropertyFilter))
			{
				PropertyEntries.Add(MakeShared<FJsonValueObject>(DescribeProperty(Settings, Property)));
			}
		}
		if (PropertyEntries.IsEmpty() && !PropertyFilter.IsEmpty())
		{
			continue;
		}

		const TSharedRef<FJsonObject> ClassEntry = MakeShared<FJsonObject>();
		ClassEntry->SetStringField(TEXT("Class"), Class->GetName());
		ClassEntry->SetArrayField(TEXT("Properties"), PropertyEntries);
		ClassEntries.Add(MakeShared<FJsonValueObject>(ClassEntry));
	}

	if (ClassEntries.IsEmpty())
	{
		return Private::MakeErrorJson(FString::Printf(TEXT("No settings match class '%s' and property '%s'. Classes: %s."),
			*ClassFilter, *PropertyFilter, *FString::Join(GetClassNames(Classes, FString()), TEXT(", "))));
	}

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetArrayField(TEXT("Classes"), ClassEntries);
	return Private::SerializeJsonObject(Root);
}

FString UChaosVDViewToolset::CvdSetSetting(const FString& SettingsClass, const FString& Property, const FString& Value)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::ViewTools;

	FString Error;
	UClass* Class = FindSettingsClass(SettingsClass, Error);
	if (!Class)
	{
		return Private::MakeErrorJson(Error);
	}
	UObject* Settings = FChaosVDSettingsManager::Get().GetSettingsObject(Class);
	if (!Settings)
	{
		return Private::MakeErrorJson(FString::Printf(TEXT("CVD has no settings object for %s."), *Class->GetName()));
	}

	TArray<FString> PathParts;
	Property.ParseIntoArray(PathParts, TEXT("."));
	if (PathParts.IsEmpty())
	{
		return Private::MakeErrorJson(TEXT("Property is empty."));
	}

	const FProperty* TopProperty = nullptr;
	const FProperty* LeafProperty = nullptr;
	void* LeafPtr = Settings;
	TArray<const FProperty*> Candidates = GetExposedProperties(Class, /* bSettingsClass = */ true);
	for (int32 PartIndex = 0; PartIndex < PathParts.Num(); ++PartIndex)
	{
		const FProperty* Found = FindPropertyIgnoreCase(Candidates, PathParts[PartIndex]);
		if (!Found)
		{
			const FString Owner = PartIndex == 0 ? Class->GetName() : PathParts[PartIndex - 1];
			return Private::MakeErrorJson(FString::Printf(TEXT("%s has no property '%s'. Properties: %s."),
				*Owner, *PathParts[PartIndex], *FString::Join(GetPropertyNames(Candidates), TEXT(", "))));
		}

		LeafPtr = Found->ContainerPtrToValuePtr<void>(LeafPtr);
		LeafProperty = Found;
		TopProperty = TopProperty ? TopProperty : Found;

		if (PartIndex + 1 < PathParts.Num())
		{
			const FStructProperty* StructProperty = CastField<FStructProperty>(Found);
			if (!StructProperty)
			{
				return Private::MakeErrorJson(FString::Printf(TEXT("'%s' is not a struct; it has no member '%s'."), *PathParts[PartIndex], *PathParts[PartIndex + 1]));
			}
			Candidates = GetExposedProperties(StructProperty->Struct, /* bSettingsClass = */ false);
		}
	}
	check(TopProperty && LeafProperty);

	const FString OldValue = GetValueText(Settings, LeafProperty, LeafPtr);

	// Parse into a copy so a bad value never reaches the settings object or its saved config.
	void* Scratch = LeafProperty->AllocateAndInitializeValue();
	LeafProperty->CopyCompleteValue(Scratch, LeafPtr);
	const bool bParsed = SetValueText(Settings, LeafProperty, Scratch, Value, Error);
	if (bParsed)
	{
		FProperty* ChangedProperty = const_cast<FProperty*>(TopProperty);
		Settings->PreEditChange(ChangedProperty);
		LeafProperty->CopyCompleteValue(LeafPtr, Scratch);
		FPropertyChangedEvent ChangedEvent(ChangedProperty, EPropertyChangeType::ValueSet);
		Settings->PostEditChangeProperty(ChangedEvent);
	}
	LeafProperty->DestroyAndFreeValue(Scratch);
	if (!bParsed)
	{
		return Private::MakeErrorJson(Error);
	}

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("Class"), Class->GetName());
	Root->SetStringField(TEXT("Property"), Property);
	Root->SetStringField(TEXT("OldValue"), OldValue);
	Root->SetStringField(TEXT("Value"), GetValueText(Settings, LeafProperty, LeafPtr));
	return Private::SerializeJsonObject(Root);
}

FString UChaosVDViewToolset::CvdGetViewState(const FString& ShowFlagFilter)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::ViewTools;

	const bool bWindowOpen = IsCvdWindowOpen();
	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetBoolField(TEXT("bWindowOpen"), bWindowOpen);

	TArray<TSharedPtr<FJsonValue>> Channels;
	TArray<TSharedPtr<FJsonValue>> Tracks;
	if (bWindowOpen)
	{
		for (const FString& ChannelName : UChaosVDScriptingLibrary::GetDataChannelNames())
		{
			const TSharedRef<FJsonObject> Channel = MakeShared<FJsonObject>();
			Channel->SetStringField(TEXT("Name"), ChannelName);
			Channel->SetBoolField(TEXT("bEnabled"), UChaosVDScriptingLibrary::IsDataChannelEnabled(ChannelName));
			Channels.Add(MakeShared<FJsonValueObject>(Channel));
		}

		for (const FChaosVDScriptingSolverTrack& SolverTrack : UChaosVDScriptingLibrary::GetSolverTracks())
		{
			const TSharedRef<FJsonObject> Track = MakeShared<FJsonObject>();
			Track->SetNumberField(TEXT("SolverId"), SolverTrack.SolverId);
			Track->SetStringField(TEXT("Name"), SolverTrack.Name.ToString());
			Track->SetBoolField(TEXT("bIsServer"), SolverTrack.bIsServer);
			Track->SetBoolField(TEXT("bVisible"), SolverTrack.bVisible);
			Tracks.Add(MakeShared<FJsonValueObject>(Track));
		}

		const TSharedRef<FJsonObject> Viewport = MakeShared<FJsonObject>();
		Viewport->SetBoolField(TEXT("bFollowSelected"), UChaosVDScriptingLibrary::IsFollowingSelectedObject());
		Viewport->SetBoolField(TEXT("bTranslucentSelection"), UChaosVDScriptingLibrary::IsTranslucentSelectionAllowed());
		Viewport->SetBoolField(TEXT("bFrameRateOverride"), UChaosVDScriptingLibrary::IsPlaybackFrameRateOverridden());
		Viewport->SetNumberField(TEXT("FrameRateOverride"), UChaosVDScriptingLibrary::GetPlaybackFrameRateOverride());
		Root->SetObjectField(TEXT("Viewport"), Viewport);
	}
	Root->SetArrayField(TEXT("DataChannels"), Channels);
	Root->SetArrayField(TEXT("SolverTracks"), Tracks);

	TArray<TSharedPtr<FJsonValue>> ShowFlags;
	if (!ShowFlagFilter.IsEmpty())
	{
		for (uint32 FlagIndex = 0;; ++FlagIndex)
		{
			const FString FlagName = FEngineShowFlags::FindNameByIndex(FlagIndex);
			if (FlagName.IsEmpty())
			{
				break;
			}
			if (!FlagName.Contains(ShowFlagFilter))
			{
				continue;
			}
			const TSharedRef<FJsonObject> Flag = MakeShared<FJsonObject>();
			Flag->SetStringField(TEXT("Name"), FlagName);
			if (bWindowOpen)
			{
				Flag->SetBoolField(TEXT("bEnabled"), UChaosVDScriptingLibrary::IsViewportShowFlagEnabled(FlagName));
			}
			ShowFlags.Add(MakeShared<FJsonValueObject>(Flag));
		}
	}
	Root->SetArrayField(TEXT("ShowFlags"), ShowFlags);
	return Private::SerializeJsonObject(Root);
}

FString UChaosVDViewToolset::CvdSetDataChannel(const FString& Channel, bool bEnabled)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::ViewTools;

	if (!IsCvdWindowOpen())
	{
		return Private::MakeErrorJson(NoWindowError);
	}

	const TArray<FString> Names = UChaosVDScriptingLibrary::GetDataChannelNames();
	const FString* Found = Names.FindByPredicate([&Channel](const FString& Name) { return Name.Equals(Channel, ESearchCase::IgnoreCase); });
	if (!Found)
	{
		return Private::MakeErrorJson(Names.IsEmpty()
			? FString(TEXT("The CVD window has no target session with data channels; connect to a live session or start a recording first."))
			: FString::Printf(TEXT("Unknown data channel '%s'. Channels: %s."), *Channel, *FString::Join(Names, TEXT(", "))));
	}

	if (!UChaosVDScriptingLibrary::SetDataChannelEnabled(*Found, bEnabled))
	{
		return Private::MakeErrorJson(FString::Printf(TEXT("Data channel '%s' cannot change state."), **Found));
	}

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("Channel"), *Found);
	Root->SetBoolField(TEXT("bRequested"), true);
	return Private::SerializeJsonObject(Root);
}

FString UChaosVDViewToolset::CvdSetSolverTrackVisible(int32 SolverId, bool bVisible)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::ViewTools;

	if (!IsCvdWindowOpen())
	{
		return Private::MakeErrorJson(NoWindowError);
	}

	const TArray<FChaosVDScriptingSolverTrack> Tracks = UChaosVDScriptingLibrary::GetSolverTracks();
	if (!Tracks.ContainsByPredicate([SolverId](const FChaosVDScriptingSolverTrack& Track) { return Track.SolverId == SolverId; }))
	{
		TArray<FString> Ids;
		for (const FChaosVDScriptingSolverTrack& Track : Tracks)
		{
			Ids.Add(FString::Printf(TEXT("%d (%s)"), Track.SolverId, *Track.Name.ToString()));
		}
		return Private::MakeErrorJson(FString::Printf(TEXT("The CVD window has no solver track %d. Tracks: %s."), SolverId, *FString::Join(Ids, TEXT(", "))));
	}

	if (!UChaosVDScriptingLibrary::SetSolverTrackVisible(SolverId, bVisible))
	{
		return Private::MakeErrorJson(FString::Printf(TEXT("The CVD window did not change the visibility of solver track %d."), SolverId));
	}
	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("SolverId"), SolverId);
	Root->SetBoolField(TEXT("bVisible"), bVisible);
	return Private::SerializeJsonObject(Root);
}

FString UChaosVDViewToolset::CvdSetShowFlag(const FString& Flag, bool bEnabled)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::ViewTools;

	const int32 FlagIndex = FEngineShowFlags::FindIndexByName(*Flag);
	if (FlagIndex == INDEX_NONE)
	{
		return Private::MakeErrorJson(FString::Printf(TEXT("Unknown show flag '%s'. List flags with CvdGetViewState(ShowFlagFilter)."), *Flag));
	}
	if (!IsCvdWindowOpen())
	{
		return Private::MakeErrorJson(NoWindowError);
	}

	const FString FlagName = FEngineShowFlags::FindNameByIndex(FlagIndex);
	UChaosVDScriptingLibrary::SetViewportShowFlag(FlagName, bEnabled);
	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("Flag"), FlagName);
	Root->SetBoolField(TEXT("bEnabled"), UChaosVDScriptingLibrary::IsViewportShowFlagEnabled(FlagName));
	return Private::SerializeJsonObject(Root);
}

FString UChaosVDViewToolset::CvdSetViewportOption(const FString& Option, const FString& Value)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::ViewTools;

	const bool bFollow = Option.Equals(TEXT("FollowSelected"), ESearchCase::IgnoreCase);
	const bool bTranslucent = Option.Equals(TEXT("TranslucentSelection"), ESearchCase::IgnoreCase);
	const bool bFrameRate = Option.Equals(TEXT("FrameRateOverride"), ESearchCase::IgnoreCase);
	if (!bFollow && !bTranslucent && !bFrameRate)
	{
		return Private::MakeErrorJson(FString::Printf(TEXT("Unknown viewport option '%s'. Options: %s."), *Option, ViewportOptions));
	}

	// For FrameRateOverride a whole number above 1 is a frame rate; true, false, 1 and 0 turn the override on or off,
	// keeping its current rate, as they do for the other options.
	bool bValue = false;
	int32 FrameRate = 0;
	const bool bIsWholeNumber = !Value.IsEmpty() && Algo::AllOf(Value, [](TCHAR Character) { return FChar::IsDigit(Character); });
	if (bFrameRate && bIsWholeNumber && FCString::Atoi(*Value) > 1)
	{
		FrameRate = FCString::Atoi(*Value);
		bValue = true;
	}
	else if (!ParseBool(Value, bValue))
	{
		return Private::MakeErrorJson(FString::Printf(TEXT("'%s' is not a valid value for %s; use true or false%s."), *Value, *Option, bFrameRate ? TEXT(", or a frame rate") : TEXT("")));
	}

	if (!IsCvdWindowOpen())
	{
		return Private::MakeErrorJson(NoWindowError);
	}

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	if (bFollow)
	{
		UChaosVDScriptingLibrary::SetFollowSelectedObject(bValue);
		Root->SetStringField(TEXT("Option"), TEXT("FollowSelected"));
		Root->SetBoolField(TEXT("Value"), UChaosVDScriptingLibrary::IsFollowingSelectedObject());
	}
	else if (bTranslucent)
	{
		UChaosVDScriptingLibrary::SetAllowTranslucentSelection(bValue);
		Root->SetStringField(TEXT("Option"), TEXT("TranslucentSelection"));
		Root->SetBoolField(TEXT("Value"), UChaosVDScriptingLibrary::IsTranslucentSelectionAllowed());
	}
	else
	{
		UChaosVDScriptingLibrary::SetPlaybackFrameRateOverride(bValue, FrameRate);
		Root->SetStringField(TEXT("Option"), TEXT("FrameRateOverride"));
		Root->SetNumberField(TEXT("Value"), UChaosVDScriptingLibrary::IsPlaybackFrameRateOverridden() ? UChaosVDScriptingLibrary::GetPlaybackFrameRateOverride() : 0);
	}
	return Private::SerializeJsonObject(Root);
}
