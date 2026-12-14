// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VVMULangUtils.h"
#include "Containers/UnrealString.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "Modules/ModuleManager.h"
#include "ULangUEUtils.h"
#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "VVMULangNames.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMVerse.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/VVMVerseStruct.h"
#include "uLang/Common/Misc/Optional.h"
#include "uLang/Common/Text/CppMangling.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/Diagnostics/Glitch.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/SourceProject/SourceProject.h"
#include "uLang/Syntax/VstNode.h"

namespace Verse
{

namespace uLangUtils
{

namespace Private
{
FProperty* FindPropertyByName(
	uLang::CDiagnostics* Diagnostics,
	const uLang::CDataDefinition* DataDefinition,
	UStruct* Struct)
{
	const uLang::CDataDefinition* BaseDataDefinition = DataDefinition->GetBaseOverriddenDefinition().GetPrototypeDefinition();
	FName MangledName = Verse::Names::VersePropToUEFName(Diagnostics, DataDefinition->GetIrNode(), BaseDataDefinition->GetName().AsStringView(), BaseDataDefinition->GetName().AsStringView());
	return Struct->FindPropertyByName(MangledName);
}
} // namespace Private

void ImportAsResolve(
	uLang::CDiagnostics* Diagnostics,
	const uLang::CSemanticProgram* Program,
	const uLang::CDefinition* Definition,
	const uLang::CScope* Scope,
	const uLang::CScope* ParametricScope,
	UClass* TypeClass,
	TImportAs<UObject>& ImportAs)
{
	check(Diagnostics);
	check(Program);
	check(Definition);
	check(Scope);
	check(ParametricScope);

#if WITH_VERSE_VM
	// For the hybrid definitions (task), we have to ignore @import_as
	if (IsHybridNativeDefinition(Program, Definition))
	{
		ImportAs.Results = EImportAsResults::NA;
		return;
	}
#endif

	const bool bIsEnum = TypeClass == UEnum::StaticClass();
	const bool bIsModule = Definition->IsA<uLang::CModule>();

	// If VNI is disabled, with a few exceptions, we assume all types are native backed
	const bool bIsVNIEnabled = ParametricScope->GetPackage()->_bEnableVNI;

	// Try to fetch the @import_as attribute value first.  We need this regardless of VNI being enabled or not.
	uLang::TOptional<CUTF8String> MaybeImportPath;
	bool bIsUHTImport = false;
	if (const uLang::CClass* ImportAsAttribute = Program->_import_as_attribute.Get())
	{
		MaybeImportPath = ParametricScope->ScopeAsDefinition()->GetAttributes().GetAttributeTextValue(ImportAsAttribute, *Program);

		if (MaybeImportPath.IsSet())
		{
			ImportAs.ImportPath = FULangConversionUtils::ULangStrToFString(*MaybeImportPath);

			// Check to see if this is a blueprint
			ImportAs.bIsBlueprint = MaybeImportPath->ToStringView().EndsWith("_C");

			// For VNI enabled packages, we key off of the import name starting with "/*" to know it is a UHT type.
			// Only the VNI compiler really cares about the contents of the import
			bIsUHTImport = ImportAs.ImportPath.StartsWith(TEXT("/*"));
		}
	}

	// If we didn't get an @import_as
	bool bAssumedIsNative = false;
	if (!MaybeImportPath.IsSet())
	{

		// If VNI is enabled, then this is not an import
		if (bIsVNIEnabled)
		{
			ImportAs.Results = EImportAsResults::NA;
			return;
		}

		// If this isn't native, then this is not an import.
		// Modules are optionally backed by UHT types, so we have to check
		// regardless.
		if (!bIsModule && !Definition->IsNative())
		{
			return;
		}

		// This is a UHT import
		bAssumedIsNative = true;
		bIsUHTImport = true;

		// Unlike VNI compile, we don't need to fetch the cpp_name attribute.
	}

	// If this is a UHT type import generated the expected name
	bool bIsVNI = false;
	FString AlternateImportPath;
	if (bIsUHTImport)
	{
		FUtf8StringView VersePackageName = FULangConversionUtils::ULangStrToFUtf8StringView(Scope->GetPackage()->_Name);
		EVersePackageType PackageType;
		FString PackagePath = FString(Verse::Names::GetUPackagePath(VersePackageName, &PackageType));
		uLang::UTF8Char ModuleSeparator = PackageType == EVersePackageType::VNI ? '_' : '-';
		if (bIsEnum)
		{
			FString ParentPath;
			if (const uLang::CScope* ParentScope = ParametricScope->GetParentScope())
			{
				ParentPath = FULangConversionUtils::ULangStrToFString(ParentScope->GetScopePath(ModuleSeparator, uLang::CScope::EPathMode::PackageRelative));
				if (!ParentPath.IsEmpty())
				{
					ParentPath += '_';
				}
			}
			FString ObjectName = FULangConversionUtils::ULangStrToFString(ParametricScope->GetScopeName().AsStringView());
			ImportAs.ImportPath = FString::Format(TEXT("{0}.{1}{2}"), {PackagePath, ParentPath, ObjectName});
			AlternateImportPath = FString::Format(TEXT("{0}.{1}E{2}"), {PackagePath, ParentPath, ObjectName});
		}
		else if (bIsModule)
		{
			FString ObjectName = FULangConversionUtils::ULangStrToFString(ParametricScope->GetScopePath(ModuleSeparator, uLang::CScope::EPathMode::PackageRelative));
			if (ObjectName.IsEmpty())
			{
				ObjectName = TEXT("_Root");
			}
			ImportAs.ImportPath = FString::Format(TEXT("{0}.{1}"), {PackagePath, ObjectName});
		}
		else
		{
			FString ObjectName = FULangConversionUtils::ULangStrToFString(ParametricScope->GetScopePath(ModuleSeparator, uLang::CScope::EPathMode::PackageRelative));
			ImportAs.ImportPath = FString::Format(TEXT("{0}.{1}"), {PackagePath, ObjectName});
		}
		bIsVNI = PackageType == EVersePackageType::VNI;
	}

	// For now, disallow import_as in non-native packages if it's not a class defined in data
	if (!ImportAs.bIsBlueprint && !Scope->GetPackage()->_bAllowNative)
	{
		Diagnostics->AppendGlitch(
			{uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("The package %s does not allow importing types: `%s`.", *Scope->GetPackage()->_Name, Definition->AsNameCString())},
			{Definition->GetIrNode()});
	}

	// Strip the import prefix -- 'U', 'A', 'F', etc. (which is there because it is needed for VNI)
	if (!ImportAs.bIsBlueprint)
	{
		FString ObjectName = ::FPackageName::ObjectPathToObjectName(ImportAs.ImportPath);
		FString PackageName = ::FPackageName::ObjectPathToPackageName(ImportAs.ImportPath);
		FString ModuleName = ::FPackageName::GetShortName(PackageName);

		if (!::FPackageName::IsScriptPackage(PackageName) && !bIsVNI)
		{
			auto Utf8ImportPath = StringCast<UTF8CHAR>(*ImportAs.ImportPath);
			Diagnostics->AppendGlitch(
				{uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("`import_as` is only allowed to import blueprint generated classes and native types. `%s` isn't either a bp class or a native one.",
						Utf8ImportPath.Get())},
				{Definition->GetIrNode()});
		}
		else if (!FModuleManager::Get().ModuleExists(*ModuleName))
		{
			auto Utf8ObjectName = StringCast<UTF8CHAR>(*ObjectName);
			auto Utf8ModuleName = StringCast<UTF8CHAR>(*ModuleName);
			Diagnostics->AppendGlitch(
				{uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("`%s` is declared as an import but the specified C++ module `%s` does not exist -- did you make a typo?",
						Utf8ObjectName.Get(), Utf8ModuleName.Get())},
				{Definition->GetIrNode()});
		}

		// If we are not VNI, we need to strip the first letter off the class name.
		if (!bIsVNI && !bIsEnum)
		{
			ImportAs.ImportPath.RemoveAt(ImportAs.ImportPath.Len() - ObjectName.Len());
		}
	}

	// Find the object
	ImportAs.Type = StaticFindObject(TypeClass, /*Outer =*/nullptr, *ImportAs.ImportPath, EFindObjectFlags::None);
	if (ImportAs.Type == nullptr && !AlternateImportPath.IsEmpty())
	{
		ImportAs.Type = StaticFindObject(TypeClass, /*Outer =*/nullptr, *AlternateImportPath, EFindObjectFlags::None);
		if (ImportAs.Type != nullptr)
		{
			ImportAs.ImportPath = AlternateImportPath;
		}
	}
	if (ImportAs.Type != nullptr)
	{

		// If we are assuming this is UHT native and it isn't, then we reject the find so it gets recreated.
		if (bAssumedIsNative && !Verse::VerseVM::IsUHTGeneratedVerseVNIObject(ImportAs.Type))
		{
			ImportAs.Type = nullptr;
			ImportAs.ImportPath.Reset();
			ImportAs.Results = EImportAsResults::NA;
			return;
		}
		ImportAs.Results = bIsUHTImport ? EImportAsResults::UHTSuccess : EImportAsResults::ScriptSuccess;
		return;
	}

	// This ignores any failure to find an assumed UHT native module when it doesn't actually exist.
	if (bAssumedIsNative && bIsModule)
	{
		ImportAs.ImportPath.Reset();
		ImportAs.Results = EImportAsResults::NA;
		return;
	}

	// We're not able to find the import
	if (bIsUHTImport)
	{
		Diagnostics->AppendGlitch(
			{uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("Unable to find 'import_as_attribute' of UHT class: `%s`.", Definition->AsNameCString())},
			{Definition->GetIrNode()});

		FString PackageName = ::FPackageName::ObjectPathToPackageName(ImportAs.ImportPath);
		UPackage* Package = FindObject<UPackage>(nullptr, *PackageName, EFindObjectFlags::None);
		if (Package == nullptr)
		{
			auto Utf8PackageName = StringCast<UTF8CHAR>(*PackageName);
			Diagnostics->AppendGlitch(
				{uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("    Package '%s' does not exist.", Utf8PackageName.Get())},
				{Definition->GetIrNode()});
		}
		else
		{
			auto Utf8PackageName = StringCast<UTF8CHAR>(*PackageName);
			Diagnostics->AppendGlitch(
				{uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("    The following UHT types exist in the package '%s'.", Utf8PackageName.Get())},
				{Definition->GetIrNode()});
			Diagnostics->AppendGlitch(
				{uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("    Please verify the UHT type exists and the name and module name are correct.")},
				{Definition->GetIrNode()});

			TArray<UObject*> ObjectsInPackage;
			GetObjectsWithPackage(Package, ObjectsInPackage);
			for (UObject* Candidate : ObjectsInPackage)
			{
				if (Verse::VerseVM::IsUHTGeneratedVerseVNIObject(Candidate))
				{
					auto Utf8TypeName = StringCast<UTF8CHAR>(*Candidate->GetClass()->GetFName().ToString());
					auto Utf8Name = StringCast<UTF8CHAR>(*Candidate->GetFName().ToString());
					Diagnostics->AppendGlitch(
						{uLang::EDiagnostic::ErrAssembler_Internal,
							uLang::CUTF8String("        Possible %s candidate: '%s'.", Utf8TypeName.Get(), Utf8Name.Get())},
						{Definition->GetIrNode()});
				}
			}
		}
		ImportAs.Results = EImportAsResults::Failure;
		return;
	}
	else if (!bIsEnum)
	{
		ImportAs.Results = EImportAsResults::ScriptDelay;
		return;
	}
	else
	{
		Diagnostics->AppendGlitch(
			{uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("Unable to find 'import_as_attribute' type: `%s`.", Definition->AsNameCString())},
			{Definition->GetIrNode()});
		ImportAs.Results = EImportAsResults::Failure;
		return;
	}
}

FProperty* ValidateImportAsProperty(
	uLang::CDiagnostics* Diagnostics,
	const uLang::CDefinition* ClassDefinition,
	const uLang::CDataDefinition* DataDefinition,
	const FString& ImportPath,
	UStruct* Struct,
	TFunction<bool(FProperty* Property)> Validator)
{
	check(Diagnostics);
	check(DataDefinition);

	if (Struct == nullptr)
	{
		Diagnostics->AppendGlitch(
			{uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("The imported type: `%s(%s)` contains the property `%s` which isn't allowed", ClassDefinition->AsNameCString(),
					FULangConversionUtils::FStringToULangStr(ImportPath).AsCString(), DataDefinition->AsNameCString())},
			{DataDefinition->GetIrNode()});
		return nullptr;
	}

	// TEMPORARY: Ignore any non-verse imports
	if (Cast<UVerseClass>(Struct) == nullptr && Cast<UVerseStruct>(Struct) == nullptr)
	{
		return nullptr;
	}

	// Only validate properties that aren't overridden???
	if (DataDefinition->GetOverriddenDefinition() != nullptr)
	{
		return nullptr;
	}

	FProperty* ExistingProperty = Private::FindPropertyByName(Diagnostics, DataDefinition, Struct);
	if (ExistingProperty == nullptr)
	{
		Diagnostics->AppendGlitch(
			{uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("The imported type: `%s` does not contain the required property `%s`", ClassDefinition->AsNameCString(), DataDefinition->AsNameCString())},
			{DataDefinition->GetIrNode()});
		return nullptr;
	}

	if (!Validator(ExistingProperty))
	{
		Diagnostics->AppendGlitch(
			{uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("The imported type: `%s` does not have the required property type for the property `%s`", ClassDefinition->AsNameCString(), DataDefinition->AsNameCString())},
			{DataDefinition->GetIrNode()});
		return nullptr;
	}

	return ExistingProperty;
}

// Returning TRUE will force all references to be flagged at compile time for explicit runtime instancing. Otherwise, reference values will instead be dynamically evaluated at runtime for instancing.
bool ShouldUseInstancedReferenceSemantics(const uLang::SBuildParams& BuildParams)
{
	// Keeping the code below behind this CVar for now..
	if (!Verse::CVarUseDynamicSubobjectInstancing.GetValueOnAnyThread())
	{
		return true;
	}

	// Relax instanced reference semantics only if at or above the target release version.
	if (VerseFN::UploadedAtFNVersion::RelaxInstancedReferenceSemantics(BuildParams._UploadedAtFNVersion))
	{
		return false;
	}

	return true;
}

bool IsHybridNativeDefinition(const uLang::CSemanticProgram* Program, const uLang::CDefinition* Definition)
{
	check(Program);
	check(Definition);

	const uLang::CClass* TaskClass = Program->GetTaskClass();
	if (TaskClass != nullptr && Definition == TaskClass)
	{
		return true;
	}
	return false;
}

template <typename PredicateType>
static const uLang::CFunction* FindSceneEventOnReceive(const uLang::CClass& Class, PredicateType&& Predicate)
{
	for (const uLang::CClass* CurrentClass = &Class; CurrentClass; CurrentClass = CurrentClass->_Superclass)
	{
		for (const uLang::TSRef<uLang::CDefinition>& Definition : CurrentClass->GetDefinitions())
		{
			const uLang::CFunction* Function = Definition->AsNullable<uLang::CFunction>();
			if (Function && Predicate(*Function))
			{
				const uLang::CFunction* BaseFunction = Function->GetBaseOverriddenDefinition().GetPrototypeDefinition();
				if (uLang::GetQualifiedNameString(*BaseFunction) == "(/Verse.org/SceneGraph/component:)OnReceive")
				{
					return Function->GetPrototypeDefinition();
				}
			}
		}
	}
	return nullptr;
}

bool DoesClassOverrideSceneEventOnReceive(const uLang::CClass& Class)
{
	return FindSceneEventOnReceive(Class, [](const uLang::CFunction& Function) {
		return Function.GetOverriddenDefinition() != nullptr;
	}) != nullptr;
}

bool IsSceneEventOnReceiveClientRunnable(const uLang::CClass& Class)
{
	// Find the most derived implementation of OnReceive, if one exists.
	const uLang::CFunction* Function = FindSceneEventOnReceive(Class, [](const uLang::CFunction&) {
		return true;
	});
	return Function && (Function->IsNative() || Function->_EnclosingScope.CanAccessEpicInternal() || Function->CanBeCalledFromPredicts());
}

#if WITH_VERSE_VM
TArray<FTopLevelAssetPath> ConvertClassPathsFromULang(const uLang::TArray<uLang::CUTF8String>& ClassPaths)
{
	TArray<FTopLevelAssetPath> Result;
	Result.Reserve(ClassPaths.Num());
	for (const uLang::CUTF8String& ClassPath : ClassPaths)
	{
		Result.Emplace(FULangConversionUtils::ULangStrToFString(ClassPath));
	}
	return Result;
}

FImportAsDependencies ConvertImportAsDependenciesFromULang(const Vst::Package& VstPackage)
{
	const uLang::TArray<Vst::Package::SImportAsPrefabDependencies>& Prefabs = *VstPackage._AssetImportAsDependencies;
	FImportAsDependencies Dependencies;
	Dependencies.Prefabs.Reserve(Prefabs.Num());
	for (const Vst::Package::SImportAsPrefabDependencies& Prefab : Prefabs)
	{
		Dependencies.Prefabs.Add(FTopLevelAssetPath(FULangConversionUtils::ULangStrToFString(Prefab._PrefabPath)),
			FImportAsClassImports{
				.InstancedClasses = ConvertClassPathsFromULang(Prefab._InstancedClasses),
				.ReferencedClasses = ConvertClassPathsFromULang(Prefab._ReferencedClasses),
			});
	}
	return Dependencies;
}

uLang::TArray<uLang::CUTF8String> ConvertClassPathsToULang(const TArray<FTopLevelAssetPath>& ClassPaths)
{
	uLang::TArray<uLang::CUTF8String> Result;
	Result.Reserve(ClassPaths.Num());
	for (const FTopLevelAssetPath& ClassPath : ClassPaths)
	{
		Result.Add(FULangConversionUtils::FStringToULangStr(ClassPath.ToString()));
	}
	return Result;
}

void ConvertImportAsDependenciesToULang(const FImportAsDependencies& Dependencies, uLang::CSourcePackage& OutPackage)
{
	uLang::TArray<uLang::CSourcePackage::SImportAsPrefabDependencies> Result;
	Result.Reserve(Dependencies.Prefabs.Num());
	for (const TPair<FTopLevelAssetPath, FImportAsClassImports>& PrefabPair : Dependencies.Prefabs)
	{
		uLang::CSourcePackage::SImportAsPrefabDependencies& Prefab = Result.AddDefaulted_GetRef();
		Prefab._PrefabPath = FULangConversionUtils::FStringToULangStr(PrefabPair.Key.ToString());
		Prefab._InstancedClasses = ConvertClassPathsToULang(PrefabPair.Value.InstancedClasses);
		Prefab._ReferencedClasses = ConvertClassPathsToULang(PrefabPair.Value.ReferencedClasses);
	}
	OutPackage._AssetImportAsDependencies = uLang::Move(Result);
}
#endif // WITH_VERSE_VM

} // namespace uLangUtils

namespace Private
{
// Truncates names that would not fit in an FName and replaces the tail with a hash of it.
static uLang::CUTF8String MakeValidFNameString(const uLang::CUTF8String& TypeNameStr)
{
	// Because this name will be used to actually create an `FName` in the current BPVM generator,
	// we must truncate here if that is the case - we generate a UUID for the rest of the name.
	// This should hopefully still remain human-readable for debugging purposes while still allowing for
	// the code generation to work until we switch over to the new Verse VM, which won't make use of `FName`s,
	// thus side-stepping this limitation entirely.
	const int32 TypeNameLen = TypeNameStr.ByteLen();
	const int32 VerseDeadPrefixLen = Verse::Names::GetVerseDeadPrefix().Len();
	const int32 VerseAssetRegistryPrefixLen = TEXTVIEW("/57d33309-4498-b9ec-3e12-be82f7f6f93f/_Verse/_Root").Len();

	// Reserve some spare characters just in case someone decides to somehow add more to the name without taking this
	// limitation into account.
	const int32 Padding = 16;
	const int32 ExcessLen = TypeNameLen + VerseDeadPrefixLen + VerseAssetRegistryPrefixLen + Padding - NAME_SIZE;
	if (ExcessLen <= 0)
	{
		return TypeNameStr;
	}

	// x2 since each byte is represented in 2-byte hex character literal, add padding for the `VERSE_DEAD_` prefix that could be added
	// when the type gets obliterated, along with padding for the prefix that the asset registry adds to the name as well,
	// and add 1 to be safely under the limit.
	constexpr int32 Sha256ByteLength = sizeof(FSHA256Signature::Signature);
	const int32 NumCharsToTruncate = ExcessLen + (Sha256ByteLength * 2) + 1;
	const uLang::CUTF8StringView NameToHash = TypeNameStr.ToStringView().SubViewEnd(NumCharsToTruncate);
	FSHA256Signature HashResult;
	const bool bHashed = FPlatformMisc::GetSHA256Signature(NameToHash.Data(), static_cast<uint32>(NameToHash.ByteLen()), HashResult);
	check(bHashed);

	uLang::CUTF8StringBuilder TruncatedTypeName;
	TruncatedTypeName.Append(TypeNameStr.ToStringView().SubViewTrimEnd(NumCharsToTruncate));
	for (uint8 Byte : HashResult.Signature)
	{
		TruncatedTypeName.AppendFormat("%02x", Byte);
	}
	return TruncatedTypeName.MoveToString();
}

uLang::CUTF8String GenerateValidFNameStringFromType(const uLang::CTypeBase* Type)
{
	Type = &uLang::SemanticTypeUtils::Canonicalize(*Type);

	// Note that the module is intentionally not being used to qualify the name since structurally
	// similar tuple types across modules will be the same.
	// Name is mangled for potential use as a valid C++ identifier
	return MakeValidFNameString(uLang::CppMangling::Mangle(Type->AsLinkableCode()));
}

uLang::CUTF8String GenerateQualifiedFNameStringFromType(const uLang::CTypeBase* Type)
{
	uLang::TArray<const uLang::CFlowType*> VisitedFlowTypes;
	const uLang::CUTF8String QualifiedCode = uLang::SemanticTypeUtils::Canonicalize(*Type).AsCodeRecursive(uLang::ETypeSyntaxPrecedence::Min, VisitedFlowTypes, /*bLinkable*/ true, uLang::ETypeStringFlag::Qualified);
	return MakeValidFNameString(uLang::CppMangling::Mangle(QualifiedCode));
}
} // namespace Private

} // namespace Verse
