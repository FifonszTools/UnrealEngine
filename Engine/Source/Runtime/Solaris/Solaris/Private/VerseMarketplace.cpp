// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseMarketplace.h"

#include "HAL/FileManager.h"

#include "ISolarisModule.h"

#include "Misc/CommandLine.h"
#include "Misc/StringBuilder.h"

#include "rapidjson/writer.h"

#include "SolarisCVars.h"

#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/Diagnostics/Glitch.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Toolchain/CommandLine.h"

#include "ULangUEUtils.h"

#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "UObject/VerseStringProperty.h"

#include "VerseContentScope.h"

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "VerseVM/Inline/VVMEnterVMInline.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMGlobalProgram.h"
#endif
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMNativeString.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMVerseClass.h"

#include "VVMULangNames.h"

#include <cmath>
#include <cstdio>

#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
namespace Verse {
using FAllocationContext = std::nullptr_t;
using FRunningContext = std::nullptr_t;
}
#endif

namespace {
namespace Private {
using namespace uLang;
using namespace Verse;

struct FArchiveOutputStream
{
	using Ch = FUtf8String::ElementType;

	explicit FArchiveOutputStream(FArchive& Archive)
		: Archive{Archive}
	{
	}

	void Put(Ch Arg)
	{
		char Char = static_cast<char>(Arg);
		Archive << Char;
	}

	void Flush()
	{
		Archive.Flush();
	}

private:
	FArchive& Archive;
};

AUTORTFM_DISABLE static UPackage* GetUPackage(FUtf8StringView PackageName, EVersePackageType* PackageType)
{
	FString PackagePath(Names::GetUPackagePath(PackageName, PackageType));
	return FindPackage(nullptr, *PackagePath);
}

AUTORTFM_DISABLE static UPackage* GetUPackage(const CAstPackage& AstPackage, EVersePackageType* PackageType)
{
	FUtf8StringView PackageName = FULangConversionUtils::ULangStrToFUtf8StringView(AstPackage._Name);
	return GetUPackage(PackageName, PackageType);
}

AUTORTFM_DISABLE static UClass* GetUClass(UPackage* Package, EVersePackageType PackageType, const CScope& Scope)
{
	UTF8CHAR Separator = PackageType == EVersePackageType::VNI ? UTF8CHAR('_') : UTF8CHAR('-');
	FString ClassPath = FULangConversionUtils::ULangStrToFString(Scope.GetScopePath(
		Separator,
		CScope::EPathMode::PackageRelative));
	return FindObject<UClass>(Package, *ClassPath);
}

AUTORTFM_DISABLE static UFunction* GetUFunction(const UClass* Class, const CFunction& Function, CDiagnostics& Diagnostics)
{
	FName FunctionName = Names::VerseFuncToUEFName(
		&Diagnostics,
		Function.GetAstNode(),
		Function.GetDecoratedName());
	return Class->FindFunctionByName(FunctionName);
}

AUTORTFM_DISABLE static UFunction* GetUFunction(const UClass* Class, FStringView DecoratedName)
{
	FName FunctionName = Names::VerseFuncToUEFName(DecoratedName);
	return Class->FindFunctionByName(FunctionName);
}

AUTORTFM_DISABLE static FName GetFName(const CDefinition& Definition, CDiagnostics& Diagnostics)
{
	const CDefinition* BaseDefinition = Definition.GetBaseOverriddenDefinition().GetPrototypeDefinition();
	return Names::VersePropToUEFName(
		&Diagnostics, Definition.GetIrNode(),
		Definition.AsNameStringView(),
		GetCrcNameString(*BaseDefinition));
}

AUTORTFM_DISABLE static FName GetFName(const CLogicalScope& EnclosingScope, const char* Name, CDiagnostics& Diagnostics)
{
	CSymbol Symbol = EnclosingScope.GetSymbols()->AddChecked(Name);
	if (SmallDefinitionArray Definitions = EnclosingScope.FindDefinitions(Symbol); Definitions.Num() > 0)
	{
		const CDefinition* Definition = Definitions[0];
		return GetFName(*Definition, Diagnostics);
	}
	Diagnostics.AppendGlitch(SGlitchResult(
		EDiagnostic::ErrToolchain_Injection,
		CUTF8String("Failed to find %s", Name)));
	return {};
}

int64 GetNativeInt64(FProperty* Property, UObject* Object)
{
	FInt64Property* Int64Property = CastFieldChecked<FInt64Property>(Property);
	return Int64Property->GetSignedIntPropertyValue_InContainer(Object);
}

bool GetNativeBool(FProperty* Property, UObject* Object)
{
	FBoolProperty* BoolProperty = CastFieldChecked<FBoolProperty>(Property);
	return BoolProperty->GetPropertyValue_InContainer(Object);
}

template <typename TWriter>
void WriteString(TWriter& Writer, const FUtf8String& String)
{
	Writer.String(*String, String.Len());
}

template <typename TWriter>
void WriteString(TWriter& Writer, const FNativeString& String)
{
	Writer.String(*String, String.Len());
}

template <typename TWriter>
void WriteString(TWriter& Writer, const CUTF8String& String)
{
	FUtf8StringView StringView = FULangConversionUtils::ULangStrToFUtf8StringView(String);
	Writer.String(StringView.GetData(), StringView.Len());
}

FUtf8String ToString(const FNativeString& String)
{
	return FUtf8String::ConstructFromPtrSize(*String, String.Len());
}

UObject* GetNativeUObject(FProperty* Property, UObject* Object)
{
	FObjectProperty* ObjectProperty = CastFieldChecked<FObjectProperty>(Property);
	return ObjectProperty->GetObjectPropertyValue_InContainer(Object);
}

UObject* GetNativeRefUObject(FProperty* Property, UObject* Object)
{
	return GetNativeUObject(Property, Object);
}

#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
UObject* GetRefUObject(FAllocationContext Context, FProperty* Property, UObject* Object)
{
	return GetNativeRefUObject(Property, Object);
}

FNativeString Invoke(UObject* Object, UFunction* Function, UObject* Arg)
{
	struct
	{
		UObject* Arg;
		FNativeString Result;
	} Parms{Arg};
	Object->ProcessEvent(Function, &Parms);
	return ::MoveTemp(Parms.Result);
}
#endif

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
AUTORTFM_DISABLE UObject* GetRefUObject(FAllocationContext Context, FProperty* Property, UObject* Object)
{
	FVRestValueProperty* RestValueProperty = CastFieldChecked<FVRestValueProperty>(Property);
	// Note, this correct for fields of `message` type, but may not be for
	// other types (`any`, `type`, function types).
	return RestValueProperty->GetPropertyValuePtr_InContainer(Object)->Get(Context).StaticCast<VRef>().Get(Context).AsUObject();
}

AUTORTFM_DISABLE VValue Invoke(FRunningContext Context, VValue Callee, UObject* Arg)
{
	FOpResult OpResult{FOpResult::Error};
	Context.EnterVM([&] {
		VFunction& Function = Callee.StaticCast<VFunction>();
		OpResult = Function.Invoke(Context, VValue{Arg});
	});
	V_DIE_UNLESS(OpResult.IsReturn());
	return OpResult.Value;
}

template <typename TWriter>
AUTORTFM_DISABLE void WriteString(TWriter& Writer, VValue Value)
{
	::TOptional<FUtf8String> String = Value.StaticCast<VArrayBase>().AsOptionalUtf8String();
	V_DIE_UNLESS(String);
	Writer.String(**String, String->Len());
}

AUTORTFM_DISABLE FUtf8String ToString(VValue Value)
{
	::TOptional<FUtf8String> String = Value.StaticCast<VArrayBase>().AsOptionalUtf8String();
	V_DIE_UNLESS(String);
	return *String;
}
#endif

template <typename TWriter>
void WriteMessage(TWriter& Writer, const Verse::Marketplace::FMessage& Arg)
{
	Writer.StartObject();
	Writer.Key(UTF8TEXT("key"));
	::Private::WriteString(Writer, Arg.Key);
	Writer.Key(UTF8TEXT("text"));
	::Private::WriteString(Writer, Arg.Text);
	Writer.EndObject();
}
	
template <typename TWriter>
void WriteEntitlement(TWriter& Writer, const Verse::Marketplace::FEntitlement& Arg)
{
	Writer.StartObject();
	Writer.Key(UTF8TEXT("path"));
	::Private::WriteString(Writer, Arg.Path);
	Writer.Key(UTF8TEXT("icon"));
	::Private::WriteString(Writer, Arg.Icon);
	Writer.Key(UTF8TEXT("name"));
	::Private::WriteMessage(Writer, Arg.Name);
	Writer.Key(UTF8TEXT("description"));
	::Private::WriteMessage(Writer, Arg.Description);
	Writer.Key(UTF8TEXT("shortDescription"));
	::Private::WriteMessage(Writer, Arg.ShortDescription);
	Writer.Key(UTF8TEXT("maxCount"));
	Writer.Int64(Arg.MaxCount);
	Writer.Key(UTF8TEXT("consumable"));
	Writer.Bool(Arg.bConsumable);
	Writer.Key(UTF8TEXT("paidRandomItem"));
	Writer.Bool(Arg.bPaidRandomItem);
	Writer.Key(UTF8TEXT("paidArea"));
	Writer.Bool(Arg.bPaidArea);
	Writer.Key(UTF8TEXT("consequentialToGameplay"));
	Writer.Bool(Arg.bConsequentialToGameplay);
	Writer.EndObject();
}

struct AUTORTFM_DISABLE FImpl
{
	explicit FImpl(
		const CSemanticProgram& Program,
		CDiagnostics& Diagnostics,
		const CClass& EntitlementDefinition,
		const CClass& MessageDefinition,
		const CClass& HasIconDefinition,
		const CClass& HasDescriptionDefinition,
#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
		UObject* LocalizeObject,
		UFunction* LocalizeFunction)
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		VValue LocalizeFunction)
#endif
		: Program{Program}
		, Diagnostics{Diagnostics}
		, KeyName{GetFName(MessageDefinition, "Key", Diagnostics)}
		, IconName{GetFName(HasIconDefinition, "Icon", Diagnostics)}
		, AssetForEditorName{"AssetForEditor"}
		, NameName{GetFName(HasDescriptionDefinition, "Name", Diagnostics)}
		, DescriptionName{GetFName(HasDescriptionDefinition, "Description", Diagnostics)}
		, ShortDescriptionName{GetFName(HasDescriptionDefinition, "ShortDescription", Diagnostics)}
		, MaxCountName{GetFName(EntitlementDefinition, "MaxCount", Diagnostics)}
		, ConsumableName{GetFName(EntitlementDefinition, "Consumable", Diagnostics)}
		, PaidRandomItemName{GetFName(EntitlementDefinition, "PaidRandomItem", Diagnostics)}
		, PaidAreaName{GetFName(EntitlementDefinition, "PaidArea", Diagnostics)}
		, ConsequentialToGameplayName{GetFName(EntitlementDefinition, "ConsequentialToGameplay", Diagnostics)}
#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
		, LocalizeObject{LocalizeObject}
		, LocalizeFunction{LocalizeFunction}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		, LocalizeFunction{LocalizeFunction}
#endif
	{
	}

	::TMap<FUtf8String, ::TArray<Verse::Marketplace::FEntitlement>> GetEntitlements(FRunningContext Context)
	{
		::TMap<FUtf8String, ::TArray<Verse::Marketplace::FEntitlement>> Entitlements;
		AppendEntitlements(Context, Program, Entitlements);
		return Entitlements;
	}

private:
	void AppendEntitlements(FRunningContext Context, const CLogicalScope& LogicalScope, ::TMap<FUtf8String, ::TArray<Verse::Marketplace::FEntitlement>>& Entitlements)
	{
		::TOptional<FUtf8StringView> PackageName;
		if (CAstPackage* Package = LogicalScope.GetPackage())
		{
			if (Package->_Role == EPackageRole::Source)
			{
				// Add an entry to `Entitlements` for each encountered package, even
				// if the package does not contain any entitlements.
				PackageName = FULangConversionUtils::ULangStrToFUtf8StringView(Package->_Name);
				Entitlements.FindOrAdd(FUtf8String(*PackageName));
			}
		}
		for (const uLang::TSRef<CDefinition>& Definition : LogicalScope.GetDefinitions())
		{
			switch(Definition->GetKind())
			{
			case CDefinition::EKind::Class:
			{
				if (!PackageName)
				{
					break;
				}
				::TOptional<Verse::Marketplace::FEntitlement> Entitlement = GetEntitlement(Context, Definition->AsChecked<CClass>());
				if (!Entitlement)
				{
					break;
				}
				Entitlements.FindOrAdd(FUtf8String(*PackageName)).Emplace(*Entitlement);
				break;
			}
			case CDefinition::EKind::Module:
				AppendEntitlements(Context, Definition->AsChecked<CModule>(), Entitlements);
				break;
			default:
				break;
			}
		}
	}

	::TOptional<Verse::Marketplace::FEntitlement> GetEntitlement(FRunningContext Context, const CClass& ClassDefinition)
	{
		const CAstPackage* AstPackage = ClassDefinition.GetPackage();
		ULANG_ASSERT(AstPackage);
		if (!SemanticTypeUtils::IsConcreteEntitlement(ClassDefinition, AstPackage->_UploadedAtFNVersion))
		{
			return {};
		}
		EVersePackageType PackageType;
		UPackage* Package = GetUPackage(*AstPackage, &PackageType);
		if (!Package)
		{
			Diagnostics.AppendGlitch(
				SGlitchResult(
					EDiagnostic::ErrToolchain_Injection,
					CUTF8String("Failed to find `entitlement` subclass %s's UPackage", ClassDefinition.AsNameCString())),
				ClassDefinition.GetAstNode());
			return {};
		}
		UClass* Class = GetUClass(Package, PackageType, ClassDefinition);
		if (!Class)
		{
			Diagnostics.AppendGlitch(
				SGlitchResult(
					EDiagnostic::ErrToolchain_Injection,
					CUTF8String("Failed to find `entitlement` subclass %s's UClass", ClassDefinition.AsNameCString())),
				ClassDefinition.GetAstNode());
			return {};
		}
		UObject* Object = Class->GetDefaultObject();
		return GetEntitlement(Context, ClassDefinition, Class, Object);
	}

	Verse::Marketplace::FEntitlement GetEntitlement(FRunningContext Context, const CClass& ClassDefinition, UClass* Class, UObject* Object)
	{
		int32 NameMaxLength = Verse::MarketplaceNameMaxLength;
		int32 DescriptionMaxLength = Verse::MarketplaceDescriptionMaxLength;
		int32 ShortDescriptionMaxLength = Verse::MarketplaceShortDescriptionMaxLength;
		uint32_t UploadedAtFNVersion = ClassDefinition.GetPackage()->_UploadedAtFNVersion;
		bool EnforceMarketplaceMessageMaxLength = VerseFN::UploadedAtFNVersion::EnforceMarketplaceMessageMaxLength(UploadedAtFNVersion);

		Verse::Marketplace::FEntitlement Result;

		CUTF8String Path = ClassDefinition.GetScopePath('/', CScope::EPathMode::PackageRelative);
		FUtf8StringView PathView = FULangConversionUtils::ULangStrToFUtf8StringView(Path);
		Result.Path = PathView;

		if (FProperty* Property = Class->FindPropertyByName(IconName))
		{
			if (UObject* IconObject = ::Private::GetRefUObject(Context, Property, Object))
			{
				// The verse asset's path, read off AssetForEditor. An unset path is written as None, as the FName path read here
				// before was.
				if (FProperty* AssetForEditorProperty = IconObject->GetClass()->FindPropertyByName(AssetForEditorName))
				{
					const FSoftObjectPtr& AssetForEditor = CastFieldChecked<FSoftObjectProperty>(AssetForEditorProperty)->GetPropertyValue_InContainer(IconObject);
					const FSoftObjectPath& IconPath = AssetForEditor.ToSoftObjectPath();
					TStringBuilder<FName::StringBufferSize> AssetPath;
					if (IconPath.IsNull())
					{
						FName(NAME_None).AppendString(AssetPath);
					}
					else
					{
						IconPath.AppendString(AssetPath);
					}
					const auto Utf8AssetPath = StringCast<UTF8CHAR>(AssetPath.GetData(), AssetPath.Len());
					Result.Icon = FUtf8String(FUtf8StringView(Utf8AssetPath.Get(), Utf8AssetPath.Length()));
				}
			}
		}

		if (FProperty* Property = Class->FindPropertyByName(NameName))
		{
			if (UObject* NameObject = ::Private::GetRefUObject(Context, Property, Object))
			{
				Result.Name = GetMessage(Context, NameObject);
				if (EnforceMarketplaceMessageMaxLength && Result.Name.Text.Len() > NameMaxLength)
				{
					Diagnostics.AppendGlitch(
						SGlitchResult(
							EDiagnostic::ErrToolchain_Injection,
							CUTF8String(
								"`entitlement` `Name` is limited to %" PRId32 " characters.  %s's `Name` has %" PRId32 " characters.",
								NameMaxLength,
								ClassDefinition.AsNameCString(),
								Result.Name.Text.Len())),
						ClassDefinition.GetAstNode());
				}
			}
		}

		if (FProperty* Property = Class->FindPropertyByName(DescriptionName))
		{
			if (UObject* DescriptionObject = ::Private::GetRefUObject(Context, Property, Object))
			{
				Result.Description = GetMessage(Context, DescriptionObject);
				if (EnforceMarketplaceMessageMaxLength && Result.Description.Text.Len() > DescriptionMaxLength)
				{
					Diagnostics.AppendGlitch(
						SGlitchResult(
							EDiagnostic::ErrToolchain_Injection,
							CUTF8String(
								"`entitlement` `Description` is limited to %" PRId32 " characters.  %s's `Description` has %" PRId32 " characters.",
								DescriptionMaxLength,
								ClassDefinition.AsNameCString(),
								Result.Description.Text.Len())),
						ClassDefinition.GetAstNode());
				}
			}
		}

		if (FProperty* Property = Class->FindPropertyByName(ShortDescriptionName))
		{
			if (UObject* ShortDescriptionObject = ::Private::GetRefUObject(Context, Property, Object))
			{
				Result.ShortDescription = GetMessage(Context, ShortDescriptionObject);
				if (EnforceMarketplaceMessageMaxLength && Result.ShortDescription.Text.Len() > ShortDescriptionMaxLength)
				{
					Diagnostics.AppendGlitch(
						SGlitchResult(
							EDiagnostic::ErrToolchain_Injection,
							CUTF8String(
								"`entitlement` `ShortDescription` is limited to %" PRId32 " characters.  %s's `ShortDescription` has %" PRId32 " characters.",
								ShortDescriptionMaxLength,
								ClassDefinition.AsNameCString(),
								Result.ShortDescription.Text.Len())),
						ClassDefinition.GetAstNode());
				}
			}
		}

		if (FProperty* Property = Class->FindPropertyByName(MaxCountName))
		{
			Result.MaxCount = ::Private::GetNativeInt64(Property, Object);
		}

		if (FProperty* Property = Class->FindPropertyByName(ConsumableName))
		{
			Result.bConsumable = ::Private::GetNativeBool(Property, Object);
		}

		if (FProperty* Property = Class->FindPropertyByName(PaidRandomItemName))
		{
			Result.bPaidRandomItem = ::Private::GetNativeBool(Property, Object);
		}

		if (FProperty* Property = Class->FindPropertyByName(PaidAreaName))
		{
			Result.bPaidArea = ::Private::GetNativeBool(Property, Object);
		}

		if (FProperty* Property = Class->FindPropertyByName(ConsequentialToGameplayName))
		{
			Result.bConsequentialToGameplay = ::Private::GetNativeBool(Property, Object);
		}
		
		return Result;
	}

	decltype(auto) Localize(FRunningContext Context, UObject* Message)
	{
#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
		return ::Private::Invoke(LocalizeObject, LocalizeFunction, Message);
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		return ::Private::Invoke(Context, LocalizeFunction, Message);
#endif
	}

	Verse::Marketplace::FMessage GetMessage(FRunningContext Context, UObject* Message)
	{
		Verse::Marketplace::FMessage Result;
		if (FProperty* Property = Message->GetClass()->FindPropertyByName(KeyName))
		{
			FVerseStringProperty* StringProperty = CastFieldChecked<FVerseStringProperty>(Property);
			const Verse::FNativeString& String = StringProperty->GetPropertyValue_InContainer(Message);
			Result.Key = FUtf8String::ConstructFromPtrSize(*String, String.Len());
		}
		auto Text = Localize(Context, Message);
		Result.Text = ::Private::ToString(Text);
		return Result;
	}

	const CSemanticProgram& Program;

	CDiagnostics& Diagnostics;

	FName KeyName;

	FName IconName;

	FName AssetForEditorName;

	FName NameName;

	FName DescriptionName;

	FName ShortDescriptionName;

	FName MaxCountName;

	FName ConsumableName;

	FName PaidRandomItemName;

	FName PaidAreaName;

	FName ConsequentialToGameplayName;

#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
	UObject* LocalizeObject;

	UFunction* LocalizeFunction;
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	VValue LocalizeFunction;
#endif
};

AUTORTFM_DISABLE void WriteMarketplaceEntitlementsToFile(
	const FString& DLCName,
	const ::TMap<FUtf8String, ::TArray<Verse::Marketplace::FEntitlement>>& Entitlements,
	const FString& EntitlementsFileName,
	uLang::CDiagnostics& Diagnostics);

}
}

void FVerseMarketplace::operator()(const uLang::CSemanticProgram& Program, uLang::CDiagnostics& Diagnostics) const
{
	using namespace uLang;
	using namespace Verse;

	const CClass* EntitlementDefinition = Program.FindDefinitionByVersePath<CClass>("/UnrealEngine.com/Marketplace/entitlement");
	if (!EntitlementDefinition)
	{
		return;
	}

	const CClass* MessageDefinition = Program.FindDefinitionByVersePath<CClass>("/Verse.org/Verse/message");
	if (!MessageDefinition)
	{
		Diagnostics.AppendGlitch(SGlitchResult(
			EDiagnostic::ErrToolchain_Injection,
			"Failed to find `message` class"));
		return;
	}

	const CClass* HasIconDefinition = Program.FindDefinitionByVersePath<CClass>("/Verse.org/Assets/has_icon");
	if (!HasIconDefinition)
	{
		Diagnostics.AppendGlitch(SGlitchResult(
			EDiagnostic::ErrToolchain_Injection,
			"Failed to find `has_icon` interface"));
		return;
	}

	const CClass* HasDescriptionDefinition = Program.FindDefinitionByVersePath<CClass>("/Verse.org/Presentation/has_description");
	if (!HasDescriptionDefinition)
	{
		Diagnostics.AppendGlitch(SGlitchResult(
			EDiagnostic::ErrToolchain_Injection,
			"Failed to find `has_description` interface"));
		return;
	}

	const CFunction* LocalizeDefinition = Program.FindDefinitionByVersePath<CFunction>("/Verse.org/Verse/Localize");
	if (!LocalizeDefinition)
	{
		Diagnostics.AppendGlitch(SGlitchResult(
			EDiagnostic::ErrToolchain_Injection,
			"Failed to find `Localize` function"));
		return;
	}
	const CModulePart* LocalizeModulePart = LocalizeDefinition->GetModulePart();
	const CAstPackage* LocalizeAstPackage = LocalizeModulePart->GetPackage();
	EVersePackageType LocalizePackageType;
#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
	UPackage* LocalizePackage = ::Private::GetUPackage(*LocalizeAstPackage, &LocalizePackageType);
	if (!LocalizePackage)
	{
		Diagnostics.AppendGlitch(
			SGlitchResult(EDiagnostic::ErrToolchain_Injection, "Failed to find `Localize`'s UPackage"),
			LocalizeDefinition->GetAstNode());
		return;
	}
	UClass* LocalizeClass = ::Private::GetUClass(LocalizePackage, LocalizePackageType, *LocalizeModulePart);
	if (!LocalizeClass)
	{
		Diagnostics.AppendGlitch(
			SGlitchResult(EDiagnostic::ErrToolchain_Injection, CUTF8String("Failed to find `Localize`'s module UClass")),
			LocalizeDefinition->GetAstNode());
		return;
	}
	UFunction* LocalizeFunction = ::Private::GetUFunction(LocalizeClass, *LocalizeDefinition, Diagnostics);
	if (!LocalizeFunction)
	{
		Diagnostics.AppendGlitch(
			SGlitchResult(EDiagnostic::ErrToolchain_Injection, "Failed to find `Localize` UFunction"),
			LocalizeDefinition->GetAstNode());
		return;
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	VPackage* LocalizePackage = GlobalProgram->LookupPackage(FULangConversionUtils::ULangStrToFUtf8StringView(LocalizeAstPackage->_Name));
	if (!LocalizePackage)
	{
		Diagnostics.AppendGlitch(
			SGlitchResult(EDiagnostic::ErrToolchain_Injection, "Failed to find `Localize`'s VPackage"),
			LocalizeDefinition->GetAstNode());
		return;
	}
	VValue LocalizeFunction = LocalizePackage->LookupDefinition("(/Verse.org/Verse:)(/Verse.org/Verse:)Localize(:(/Verse.org/Verse:)message)");
	if (!LocalizeFunction)
	{
		Diagnostics.AppendGlitch(
			SGlitchResult(EDiagnostic::ErrToolchain_Injection, "Failed to find `Localize`'s VValue"),
			LocalizeDefinition->GetAstNode());
		return;
	}
#endif

	::Private::FImpl Impl{
		Program,
		Diagnostics,
		*EntitlementDefinition,
		*MessageDefinition,
		*HasIconDefinition,
		*HasDescriptionDefinition,
#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
		LocalizeClass->GetDefaultObject(),
		LocalizeFunction};
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		LocalizeFunction};
#endif
	verse::FTransientContentScopeGuard TransientContentScopeGuard(nullptr);
#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
	FRunningContext Context = nullptr;
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	FRunningContext Context{FRunningContextPromise{}};
#endif
	::TMap<FUtf8String, ::TArray<Verse::Marketplace::FEntitlement>> Entitlements = Impl.GetEntitlements(Context);
	for (auto&& [_, PackageEntitlements] : Entitlements)
	{
		Diagnostics.AppendEntitlementSubclasses(PackageEntitlements.Num());
	}

	ISolarisModule& Solaris = ISolarisModule::Get();
	Solaris.OnEntitlementsLinked().Broadcast(Entitlements);

	FString DLCName;
	if (!FParse::Value(FCommandLine::Get(), TEXT("DLCNAME="), DLCName))
	{
		return;
	}
	FString EntitlementsFileName;
	if (!FParse::Value(FCommandLine::Get(), TEXT("VerseEntitlementsFile="), EntitlementsFileName))
	{
		return;
	}

	::Private::WriteMarketplaceEntitlementsToFile(DLCName, Entitlements, EntitlementsFileName, Diagnostics);
}

void ::Private::WriteMarketplaceEntitlementsToFile(
	const FString& DLCName, 
	const ::TMap<FUtf8String, ::TArray<Verse::Marketplace::FEntitlement>>& Entitlements,
	const FString& EntitlementsFileName,
	uLang::CDiagnostics& Diagnostics)
{
	TUniquePtr<FArchive> EntitlementsFile{IFileManager::Get().CreateFileWriter(*EntitlementsFileName, 0)};
	if (!EntitlementsFile)
	{
		Diagnostics.AppendGlitch(SGlitchResult(
			EDiagnostic::ErrToolchain_Injection,
			CUTF8String("Failed to open entitlements file %s", *EntitlementsFileName)));
		return;
	}
	::Private::FArchiveOutputStream Stream{*EntitlementsFile};
	rapidjson::Writer<
		::Private::FArchiveOutputStream,
		rapidjson::UTF8<FUtf8String::ElementType>,
		rapidjson::UTF8<FUtf8String::ElementType>,
		rapidjson::CrtAllocator,
		rapidjson::kWriteNanAndInfFlag> Writer{Stream};
	Writer.StartObject();
	Writer.Key(UTF8TEXT("version"));
	Writer.Int64(0);
	Writer.Key(UTF8TEXT("entitlements"));
	Writer.StartArray();
	for (const auto& [PackageName, PackageEntitlements] : Entitlements)
	{
		if (Verse::FPackageName::GetMountPointName(UTF8_TO_TCHAR(*PackageName)) != DLCName)
		{
			continue;
		}
		for (const Verse::Marketplace::FEntitlement& Entitlement : PackageEntitlements)
		{
			::Private::WriteEntitlement(Writer, Entitlement);
		}
	}
	Writer.EndArray();
	Writer.EndObject();

	EntitlementsFile->Close();
}
