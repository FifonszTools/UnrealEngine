// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseUObjectGenerator.h"
#include "Misc/PackageName.h"
#include "SolarisRuntime.h"
#include "SolarisUtilLibrary.h"
#include "UObject/CoreRedirects.h"
#include "UObject/PropertyOptional.h"
#include "UObject/PropertyTypeName.h"
#include "VerseAsset.h"
#include "SolarisCoreDelegates.h"
#include "VerseContentScope.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/TypeAlias.h"
#include "ULangUEUtils.h"
#include "UObject/OverridableManager.h"
#include "VerseVM/VVMExecutionBlock.h"
#include "VerseVM/VVMInstantiationContext.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseFunction.h"
#include "VerseVM/VVMVerseStruct.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VVMAssembler.h"
#include "UObject/UObjectHash.h"
#include "Serialization/ArchiveReplaceObjectRef.h"

#if WITH_EDITORONLY_DATA
#include "UObject/PropertyStateTracking.h"
#endif

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM

DEFINE_LOG_CATEGORY(LogVerseUObjectGenerator);

#define VERSE_UOBJECT_GENERATOR_LOG_LEVEL Verbose

inline static const FName NAME_OriginalType(ANSITEXTVIEW("OriginalType"));

namespace Verse
{
FUObjectGenerator::FUObjectGenerator(const TSharedPtr<FSolarisRuntime>& InTargetRuntime, const uLang::TSRef<uLang::CDiagnostics>& InDiagnostics, uint32_t InUploadedAtFNVersion)
	: TargetRuntime(InTargetRuntime)
	, Diagnostics(InDiagnostics)
	, UploadedAtFNVersion(InUploadedAtFNVersion)
{
	TaskInfos.Reserve(128);
	TaskInfoLookup.Reserve(128);
}

FUObjectGenerator::~FUObjectGenerator()
{
	// If the generator wasn't passed to the target runtime, we are going to leave a bunch of class definitions
	// without their ARO pointers set.  So iterate through the classes and make sure we have at least bound.
	for (FTaskInfo& TaskInfo : TaskInfos)
	{
		LastChanceInit(TaskInfo);
	}
}

void FUObjectGenerator::LastChanceInit(FUObjectGenerator::FTaskInfo& TaskInfo)
{
	if (EnumHasAnyFlags(TaskInfo.Tasks, ETaskMask::Link) &&
		!EnumHasAnyFlags(TaskInfo.CompletedTasks, ETaskMask::Link))
	{
		TaskInfo.CompletedTasks |= ETaskMask::Link;
		if (UStruct* AsStruct = Cast<UStruct>(TaskInfo.Object))
		{
			USolarisUtilLibrary::FlushCallSiteCaches();
			AsStruct->DestroyChildPropertiesAndResetPropertyLinks();
		}
		if (UClass* AsClass = Cast<UClass>(TaskInfo.Object))
		{
			UClass* SuperClass = AsClass->GetSuperClass();

			// If a blueprint fails to load and this Verse class derives from it, then we need to force the super to a known value.
			// TODO: Consider never leaving the super not set.  Can be changed when the blueprint resolves.
			if (SuperClass == nullptr)
			{
				SuperClass = UObject::StaticClass();
				AsClass->SetSuperStruct(SuperClass);
			}
			LastChanceInit(SuperClass);
			AsClass->SetPropertiesSize(SuperClass->GetPropertiesSize());
			AsClass->Bind();
		}
	}
}

void FUObjectGenerator::LastChanceInit(UObject* Object)
{
	if (int32* Existing = TaskInfoLookup.Find(Object))
	{
		LastChanceInit(TaskInfos[*Existing]);
	}
}

bool FUObjectGenerator::IsGeneratingType(UObject* Object)
{
	if (int32* Existing = TaskInfoLookup.Find(Object))
	{
		return EnumHasAnyFlags(TaskInfos[*Existing].Tasks, ETaskMask::Link | ETaskMask::ImportAs);
	}
	return false;
}

void FUObjectGenerator::BeginCompilationUnit(uLang::EPackageRole PackageRole)
{
	bCurrentCompilationUnitIsExternal = PackageRole == uLang::EPackageRole::External;
	bCurrentCompilationUnitIsSource = PackageRole == uLang::EPackageRole::Source;
}

bool FUObjectGenerator::BeginPackageCompile(FName VersePackageName)
{
	if (bCurrentCompilationUnitIsSource)
	{
		UE_LOGF(LogVerseUObjectGenerator, Log, "Generating UE types for Verse package %ls.", *WriteToString<32>(VersePackageName));

		if (CompiledPackages.Contains(VersePackageName))
		{
			// Names are compared as FNames, so `P0` and `p0` collide.
			Diagnostics->AppendGlitch(uLang::SGlitchResult(
				uLang::EDiagnostic::ErrSemantic_AmbiguousDefinition,
				uLang::CUTF8String("Two `Source` packages cannot share the name `%s`. Give each package a "
								   "distinct name; sharing a path is allowed.",
					FULangConversionUtils::FStringToULangStr(VersePackageName.ToString()).AsCString())));
			return false;
		}
		CompiledPackages.Emplace(VersePackageName, PackageInfos.Num());
		PackageInfos.Add(PackageInfo{});
		PackageInfo& Info = PackageInfos.Last();
		Info.Name = VersePackageName;
		if (TargetRuntime)
		{
			TArray<UObject*> OldTypes;
			TargetRuntime->GatherAllGeneratedTypesForPackage(VersePackageName, OldTypes);
			Info.OldTypes.Reserve(OldTypes.Num());
			for (UObject* Type : OldTypes)
			{
				Info.OldTypes.Emplace(Type);
			}
			TargetRuntime->ReleaseDebugData(VersePackageName);
		}
	}

#if WITH_EDITORONLY_DATA
	if (bCurrentCompilationUnitIsExternal)
	{
		// The first time a build pulls in an external cooked package, add redirects for its contents.
		// (External uncooked packages should already have redirects from when they were first compiled.)
		// TODO: Should this information be stored in UVerseDigest in the cooked package itself, rather than recomputed here?
		if (TargetRuntime && !TargetRuntime->HasRedirects(VersePackageName))
		{
			check(!ExternalPackages.Contains(VersePackageName))
			ExternalPackages.Emplace(VersePackageName);
		}
	}
#endif
	return true;
}

bool FUObjectGenerator::PrepareStaleType(UObject* Object)
{
	if (UVerseClass* Class = Cast<UVerseClass>(Object))
	{
		if (Class->IsUHTNative())
		{
			return false;
		}
#if WITH_VERSE_COMPILER && WITH_EDITORONLY_DATA
		Class->PreviousPathName = Class->GetPathName();
#endif // WITH_VERSE_COMPILER && WITH_EDITORONLY_DATA
	}
	else if (UVerseStruct* Struct = Cast<UVerseStruct>(Object))
	{
		if (Struct->IsUHTNative())
		{
			return false;
		}
	}
	else
	{
		return false;
	}

#if WITH_EDITORONLY_DATA
	if (UField* Field = Cast<UField>(Object))
	{
		UE::FPropertyTypeNameBuilder OriginalNameBuilder;
		OriginalNameBuilder.AddPath(Field);
		Field->SetMetaData(NAME_OriginalType, *WriteToString<256>(OriginalNameBuilder.Build()));
	}
#endif
	return true;
}

void FUObjectGenerator::UpdateStaleTypeFlags(UObject* StaleType)
{
	if (UVerseClass* VerseClass = Cast<UVerseClass>(StaleType))
	{
		VerseClass->ClassFlags |= (CLASS_NewerVersionExists | CLASS_Hidden | CLASS_HideDropDown | CLASS_Deprecated);
	}
}
 

void FUObjectGenerator::RenameStaleType(UObject* StaleType)
{
	if (ensure(PrepareStaleType(StaleType)))
	{
		StaleTypes.Emplace(StaleType->GetName(), StaleType);
		check(StaleType->GetOuter() == StaleType->GetPackage());
		Verse::Names::MakeTypeDead(StaleType, StaleType->GetOuter());
	}
}

void FUObjectGenerator::ResetUHTType(UStruct * UHTType)
{
	UVerseClass* AsVerseClass = Cast<UVerseClass>(UHTType);
	if (AsVerseClass == nullptr || !AsVerseClass->IsUHTNative())
	{
		return;
	}

	StaleUHTClasses.Emplace(AsVerseClass->ResetUHTNative());
}

void FUObjectGenerator::AddNewType(UObject* NewType)
{
	FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(NewType->GetOutermost()->GetFName());
	int32* Index = CompiledPackages.Find(VersePackageName);
	checkf(Index != nullptr, TEXT("Expected to find package \"%s\"(%s) but it isn't a known package"), *VersePackageName.ToString(), *NewType->GetOutermost()->GetFName().ToString());

	PackageInfo& Info = PackageInfos[*Index];
	Info.NewTypes.Add(NewType);
}

void FUObjectGenerator::AddUHTType(UObject* UHTType)
{
	FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(UHTType->GetOutermost()->GetFName());
	if (int32* Index = CompiledPackages.Find(VersePackageName))
	{
		PackageInfos[*Index].UHTTypes.Add(UHTType);
	}
}

void FUObjectGenerator::RollbackChanges()
{
	// Obliterate all the new types
	for (PackageInfo& Info : PackageInfos)
	{
		for (UObject* Type : Info.NewTypes)
		{
			if (PrepareStaleType(Type))
			{
				UpdateStaleTypeFlags(Type);
				Verse::Names::MakeTypeDead(Type, GetTransientPackage());
			}
		}
	}

	// Restore the old types
	for (StaleType& StaleType : StaleTypes)
	{
		// TODO: We have had an instance of tuple already in the transient package trying to be renamed back to the original name but we have an object already with the original name.
		//
		// --> Renaming an object (VerseStruct /Engine/Transient.VERSE_DEAD_tuple_L_R_135) on top of an existing object (VerseStruct /Engine/Transient.tuple_L_R) is not allowed
		//
		// 1) Nether of these types should exist in the transient package.  
		// 2) When a type is marked dead as part of a compile, it isn't immediately moved to the transient package, so VERSE_DEAD_tuple_L_R_135 (originally called "tuple_L_R") should not have
		//    existed in the transient package.
		// 3) Why does there exist a new type already in the transient package that this class doesn't know about.
		if (StaleType.Type->GetOuter() == GetTransientPackage())
		{
			UObject* ExistingObject = StaticFindObject(/*Class=*/ nullptr, StaleType.Type->GetOuter(), *StaleType.OriginalName, EFindObjectFlags::ExactClass);
			if (ExistingObject != nullptr)
			{
				UE_LOGF(LogVerseUObjectGenerator, Warning, "Rollback will resulting in renaming an object (%ls) on top of an existing object (%ls) which is not allowed and should not happen", *StaleType.Type->GetFullName(), *ExistingObject->GetFullName());
				continue;
			}
		}

		const bool bRenameSuccess = StaleType.Type->Rename(*StaleType.OriginalName, nullptr, REN_DoNotDirty | REN_DontCreateRedirectors | REN_NonTransactional);
	}

	// Restore old UHT types
	for (UVerseClass::FStaleClassInfo& StaleClass : ReverseIterate(StaleUHTClasses))
	{
		UVerseClass* VerseClass = StaleClass.SourceClass;
		VerseClass->DisplayNameToUENameFunctionMap = StaleClass.DisplayNameToUENameFunctionMap;
		VerseClass->FunctionMangledNames = StaleClass.FunctionMangledNames;
		VerseClass->TaskClasses = StaleClass.TaskClasses;
		// The restored $Block may not be empty
		VerseClass->SolClassFlags &= ~VCLASS_EmptyBlock;
		VerseClass->StripVerseGeneratedFunctions(nullptr);

		// Add back the original stripped functions
		UField::FLinkedListBuilder KeepBuilder(ToRawPtr(MutableView(VerseClass->Children)));
		for (const TKeyValuePair<FName, TObjectPtr<UField>>& NameAndField : StaleClass.Children)
		{
			NameAndField.Value->Rename(*NameAndField.Key.ToString(), VerseClass, REN_DoNotDirty | REN_DontCreateRedirectors | REN_NonTransactional);
			KeepBuilder.AppendNoTerminate(*NameAndField.Value);
		}
	}
}

void FUObjectGenerator::CommitChanges()
{
	// Finish obliterating the stale types.  These have already been prepared
	for (StaleType& StaleType : StaleTypes)
	{
		UpdateStaleTypeFlags(StaleType.Type);
		Verse::Names::MakeTypeDead(StaleType.Type, GetTransientPackage());
	}

	// Update the packages
#if WITH_EDITORONLY_DATA
	for (TPair<FName, ExternalPackageInfo>& ExternalPackage : ExternalPackages)
	{
		TargetRuntime->AddRedirects(ExternalPackage.Key, ExternalPackage.Value.Redirects);
	}
#endif
	for (PackageInfo& Info : PackageInfos)
	{
		// Go through any old types in the existing package and kill them if they already haven't been killed.
		// Oddly, this is only done for classes.
		for (UObject* Type : Info.OldTypes)
		{
			if (UClass* Class = Cast<UClass>(Type))
			{
				if (Class && !Class->HasAnyClassFlags(CLASS_NewerVersionExists))
				{
					PrepareStaleType(Type);
					UpdateStaleTypeFlags(Type);
					Verse::Names::MakeTypeDead(Type, GetTransientPackage());
				}
			}
		}

		// Set the generated types for the package
		if (TargetRuntime)
		{
			TargetRuntime->SetGeneratedTypes(Info.Name, Info.NewTypes, Info.Redirects);
		}
	}
}

void FUObjectGenerator::AddReferencedObjects(FReferenceCollector& Collector)
{
	for (FTaskInfo& TaskInfo : TaskInfos)
	{
		// NOTE: DelayedImportAs and InitCDO will have already been covered by references from the object, and
		// FixupRoots are generated types that have their own TaskInfo (or pre-existing types)
		Collector.AddReferencedObject(TaskInfo.Object);
		Collector.AddReferencedObjects(TaskInfo.StructureFunctions);
		Collector.AddReferencedObject(TaskInfo.Existing);
		if (TaskInfo.DelayedImportAs)
		{
			// Nothing else references the placeholder until a CDO stores it
			Collector.AddReferencedObject(TaskInfo.DelayedImportAs->Placeholder);
		}
	}
	for (PackageInfo& Info : PackageInfos)
	{
		Collector.AddReferencedObjects(Info.OldTypes);
		Collector.AddReferencedObjects(Info.NewTypes);
		Collector.AddReferencedObjects(Info.UHTTypes);
	}
	for (StaleType& StaleType : StaleTypes)
	{
		Collector.AddReferencedObject(StaleType.Type);
	}
	for (UVerseClass::FStaleClassInfo& StaleUHTClass : StaleUHTClasses)
	{
		for (TObjectPtr<UVerseClass>& TaskClass : StaleUHTClass.TaskClasses)
		{
			Collector.AddReferencedObject(TaskClass);
		}
		for (TKeyValuePair<FName, TObjectPtr<UField>>& NameAndField : StaleUHTClass.Children)
		{
			Collector.AddReferencedObject(NameAndField.Value);
		}
	}
}

void FUObjectGenerator::AddAssetRedirector(UPackage* SourcePackage, const uLang::CTypeAlias* SourceTypeAlias, const uLang::CClass* TargetClass, UVerseClass* TargetVerseClassInstance)
{
#if WITH_EDITORONLY_DATA
	if (!ensure(SourcePackage) || !ensure(SourceTypeAlias) || !ensure(TargetClass) || !ensure(TargetVerseClassInstance))
	{
		return;
	}

	UPackage* TargetPackage = TargetVerseClassInstance->GetPackage();
	if (!ensure(TargetPackage))
	{
		return;
	}

	EVersePackageType SourcePackageType;
	const FName VerseSourcePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(SourcePackage->GetFName(), &SourcePackageType);

	// We explicitly only support user package assets and content. This can be expanded in the future.
	// Note that if we want to include VNI, we might need to make some delimiter changes to support it:
	// e.g. use of - vs _ in VNI vs non-VNI packages, etc.
	if (SourcePackageType != EVersePackageType::Assets && SourcePackageType != EVersePackageType::Content)
	{
		return;
	}

	EVersePackageType TargetPackageType;
	const FName VerseTargetPackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(TargetPackage->GetFName(), &TargetPackageType);

	TArray<FCoreRedirect>* Redirects = nullptr;
	if (int32* Index = CompiledPackages.Find(VerseSourcePackageName))
	{
		Redirects = &PackageInfos[*Index].Redirects;
	}
	else if (ExternalPackageInfo* Info = ExternalPackages.Find(VerseSourcePackageName))
	{
		Redirects = &Info->Redirects;
	}
	else
	{
		return;
	}

	constexpr char PathSeperator = '-';
	const FString FromBaseName = FULangConversionUtils::ULangStrToFString(SourceTypeAlias->GetPath(PathSeperator, uLang::CScope::EPathMode::PackageRelative));
	const FString ToBaseName = FULangConversionUtils::ULangStrToFString(TargetClass->GetParametricTypeScope().GetScopePath(PathSeperator, uLang::CScope::EPathMode::PackageRelative));

	const TStringBuilder<Names::DefaultNameLength> SourcePackageName(InPlace, SourcePackage->GetFName());
	const TStringBuilder<Names::DefaultNameLength> TargetPackageName(InPlace, TargetPackage->GetFName());

	// Class Redirect
	{
		const TStringBuilder<Names::DefaultNameLength> SourceTypeBaseName(InPlace, SourcePackageName, '.', FromBaseName);
		const TStringBuilder<Names::DefaultNameLength> TargetTypeBaseName(InPlace, TargetPackageName, '.', ToBaseName);

		const FCoreRedirect CoreRedirect{ ECoreRedirectFlags::Type_Class, FString(SourceTypeBaseName), FString(TargetTypeBaseName) };
		Redirects->Add(CoreRedirect);
	}

	// CDO Redirect
	{
		// CDO's are part of the top level asset package
		const TStringBuilder<Names::DefaultNameLength> SourceTypeBaseNameCDO(InPlace, SourcePackageName, '.', "Default__", FromBaseName);
		const TStringBuilder<Names::DefaultNameLength> TargetTypeBaseNameCDO(InPlace, TargetPackageName, '.', "Default__", ToBaseName);

		const FCoreRedirect CoreRedirectCDO{ ECoreRedirectFlags::Type_Object, FString(SourceTypeBaseNameCDO), FString(TargetTypeBaseNameCDO) };
		Redirects->Add(CoreRedirectCDO);
	}

	if (UVerseClass* FromVerseClassInstance = FindObject<UVerseClass>(SourcePackage, *FromBaseName))
	{
		AssetRedirectorsToReinstance.Emplace(FromVerseClassInstance, TargetVerseClassInstance);
	}
#endif
}

FUObjectGenerator::FTaskInfo& FUObjectGenerator::GetOrAddTaskInfo(UObject* Object)
{
	check(TaskPlan.IsEmpty());
	if (int32* Existing = TaskInfoLookup.Find(Object))
	{
		return TaskInfos[*Existing];
	}
	else
	{
		TaskInfoLookup.Add(Object, TaskInfos.Num());
		TaskInfos.Add({});
		FTaskInfo& TaskInfo = TaskInfos.Last();
		TaskInfo.Object = Object;
		return TaskInfo;
	}
}

void FUObjectGenerator::AddDelayedImportAsDependency(const FTaskInfo& ImportAsTaskInfo, UObject* Object, int DelayedImportAsIndex, ETaskMask ImportAsDelayTask)
{
	ensure(Object != nullptr);
	FTaskInfo& TaskInfo = GetOrAddTaskInfo(Object);
	TaskInfo.DelayedImportAsDependencies.AddUnique(DelayedImportAsIndex);
	SetImportAsDelayTasks(&TaskInfo, ImportAsDelayTask);
}

void FUObjectGenerator::AddName(UPackage* Package, ECoreRedirectFlags Kind, const FString& MangledName, const FString& BaseName)
{
	// Verse previously put each individual content and asset class in its own package.
	// Redirect their old names to support uncooked data that was authored using them.

#if WITH_EDITORONLY_DATA
	EVersePackageType PackageType;
	FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(Package->GetFName(), &PackageType);
	if (PackageType != EVersePackageType::VNI)
	{
		TArray<FCoreRedirect>* Redirects = nullptr;
		if (int32* Index = CompiledPackages.Find(VersePackageName))
		{
			Redirects = &PackageInfos[*Index].Redirects;
		}
		else if (ExternalPackageInfo* Info = ExternalPackages.Find(VersePackageName))
		{
			Redirects = &Info->Redirects;
		}
		else
		{
			return;
		}

		FString OldMangledName = MangledName.Replace(TEXT("-"), TEXT("_"));

		// Redirect the package "/MountPoint/_Verse[/Assets]/Module_type" to "/MountPoint/_Verse[/Assets]".
		TStringBuilder<Names::DefaultNameLength> OldPackageName(InPlace, Package->GetFName(), '/', OldMangledName);
		TStringBuilder<Names::DefaultNameLength> NewPackageName(InPlace, Package->GetFName());
		Redirects->Emplace(ECoreRedirectFlags::Type_Package, FString(OldPackageName), FString(NewPackageName));

		// Redirect the type "OldPackage.type" to "NewPackage.Module-type".
		TStringBuilder<Names::DefaultNameLength> OldTypeName(InPlace, OldPackageName, '.', BaseName);
		TStringBuilder<Names::DefaultNameLength> NewTypeName(InPlace, NewPackageName, '.', MangledName);
		Redirects->Emplace(Kind, FString(OldTypeName), FString(NewTypeName));

		// TODO SOL-7612: Remove this and resave any internal assets relying on it. Third party assets have never used them.
		if (OldMangledName != MangledName)
		{
			// Redirect the type "NewPackage.Module_type" to "NewPackage.Module-type"
			TStringBuilder<Names::DefaultNameLength> MidTypeName(InPlace, NewPackageName, '.', OldMangledName);
			Redirects->Emplace(Kind, FString(MidTypeName), FString(NewTypeName));
		}

		if (Kind == ECoreRedirectFlags::Type_Class)
		{
			// Redirect the object "OldPackage.Default__type" to "NewPackage.Default__Module-type".
			// Not strictly required alongside the package redirect above, but enables things like validation to work with CDOs by name.
			TStringBuilder<Names::DefaultNameLength> OldCDOName(InPlace, OldPackageName, '.', DEFAULT_OBJECT_PREFIX, BaseName);
			TStringBuilder<Names::DefaultNameLength> NewCDOName(InPlace, NewPackageName, '.', DEFAULT_OBJECT_PREFIX, MangledName);
			Redirects->Emplace(ECoreRedirectFlags::Type_Object, FString(OldCDOName), FString(NewCDOName));

			// TODO SOL-7612: Remove this and resave any internal assets relying on it. Third party assets have never used them.
			if (OldMangledName != MangledName)
			{
				// Redirect the object "NewPackage.Default__Module_type" to "NewPackage.Default__Module-type"
				TStringBuilder<Names::DefaultNameLength> MidCDOName(InPlace, NewPackageName, '.', DEFAULT_OBJECT_PREFIX, OldMangledName);
				Redirects->Emplace(ECoreRedirectFlags::Type_Object, FString(MidCDOName), FString(NewCDOName));
			}
		}
	}
#endif
}

int FUObjectGenerator::AddImportAsTask(const FString& ImportPath, const FDiagnosticLocus& Locus)
{
	if (int32* Existing = DelayedImportAsLookup.Find(ImportPath))
	{
		return *Existing;
	}

	int Index = TaskInfos.Num();
	DelayedImportAsLookup.Add(ImportPath, Index);
	TaskInfos.Add({});
	FTaskInfo& TaskInfo = TaskInfos.Last();
	TaskInfo.Tasks |= ETaskMask::ImportAs;
	TaskInfo.DelayedImportAs.Reset(new FDelayedImportAs);
	TaskInfo.DelayedImportAs->ImportPath = ImportPath;
	TaskInfo.Locus = Locus;
	SetImportAsDelayTasks(&TaskInfo, ETaskMask::ImportAs);

	// Abstract like the former UObject placeholder, but distinct per import so it can be replaced afterwards.
	// RF_Public so reinstancing does not clear it as a private cross-package reference; RF_Transient keeps it
	// out of saved packages.
	const FString PlaceholderName = FString::Printf(TEXT("VerseDelayedImportPlaceholder_%s"), *::FPackageName::ObjectPathToObjectName(ImportPath));
	UClass* Placeholder = NewObject<UClass>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UClass::StaticClass(), FName(*PlaceholderName)), RF_Public | RF_Transient);
	Placeholder->SetSuperStruct(UObject::StaticClass());
	Placeholder->ClassFlags |= CLASS_Abstract | CLASS_Transient | CLASS_Hidden | CLASS_HideDropDown;
	Placeholder->ClassWithin = UObject::StaticClass();
	Placeholder->Bind();
	Placeholder->StaticLink(/*bRelinkExistingProperties*/ true);
	TaskInfo.DelayedImportAs->Placeholder = Placeholder;
	return Index;
}

UClass* FUObjectGenerator::GetDelayedImportPlaceholder(int DelayedImportAsIndex) const
{
	if (!TaskInfos.IsValidIndex(DelayedImportAsIndex) || !TaskInfos[DelayedImportAsIndex].DelayedImportAs)
	{
		return nullptr;
	}
	return TaskInfos[DelayedImportAsIndex].DelayedImportAs->Placeholder;
}

void FUObjectGenerator::AddDelayedImportFixupRoot(int DelayedImportAsIndex, UObject* Root)
{
	check(TaskInfos.IsValidIndex(DelayedImportAsIndex));
	FTaskInfo& TaskInfo = TaskInfos[DelayedImportAsIndex];
	check(TaskInfo.DelayedImportAs.IsValid());
	if (Root)
	{
		TaskInfo.DelayedImportAs->FixupRoots.AddUnique(Root);
	}
}

void FUObjectGenerator::AddBindAndLinkTask(UObject* Object, const FDiagnosticLocus& Locus)
{
	FTaskInfo& TaskInfo = GetOrAddTaskInfo(Object);
	TaskInfo.Tasks |= ETaskMask::Link;
	if (Object->IsA<UClass>())
	{
		TaskInfo.Tasks |= (ETaskMask::InitCDO | ETaskMask::Assemble);
	}
	else if (Object->IsA<UScriptStruct>())
	{
		TaskInfo.Tasks |= ETaskMask::Assemble;
	}
	TaskInfo.Locus = Locus;
}

void FUObjectGenerator::AddAdditionalInitCDODependency(UObject* Object, UObject* Dependency, int DelayedImportAsIndex)
{
	if (DelayedImportAsIndex == INDEX_NONE)
	{
		int32 DependencyTaskIndex;
		{
			const FTaskInfo& DependencyTask = GetOrAddTaskInfo(Dependency);
			DependencyTaskIndex = UE_PTRDIFF_TO_INT32(&DependencyTask - TaskInfos.GetData());
		}
		GetOrAddTaskInfo(Object).AdditionalInitCDODependencies.AddUnique(DependencyTaskIndex);
	}
	else
	{
		GetOrAddTaskInfo(Object).AdditionalInitCDODependencies.AddUnique(DelayedImportAsIndex);
	}
}

bool FUObjectGenerator::AddCustomAttributes(UObject* Object, void* Element, FApplyCustomAttributeArray&& CustomAttributes)
{
	if (CustomAttributes.IsEmpty())
	{
		return false;
	}

	GetOrAddTaskInfo(Object).CustomAttributes.Add(Element, MoveTemp(CustomAttributes));
	return true;
}

void FUObjectGenerator::AddStructureFunction(UObject* Object, UFunction* Function)
{
	GetOrAddTaskInfo(Object).StructureFunctions.Add(Function);
}


void FUObjectGenerator::SetInitCDOFunction(UObject* Object, UFunction* InitCDO)
{
	FTaskInfo& TaskInfo = GetOrAddTaskInfo(Object);
	TaskInfo.InitCDO = InitCDO;

	// Force InitCDO on for UHT imported classes since it wouldn't have been enabled yet.
	if (Object->IsA<UClass>())
	{
		TaskInfo.Tasks |= ETaskMask::InitCDO;
	}
}

void FUObjectGenerator::SetExistingObject(UObject* Object, UObject* Existing)
{
	FTaskInfo& TaskInfo = GetOrAddTaskInfo(Object);
	TaskInfo.Existing = Existing;
	TaskInfo.Tasks |= ETaskMask::Reinstance;
}

void FUObjectGenerator::AddSuperClassPatch(int DelayedImportAsIndex, UClass* Class)
{
	FTaskInfo& TaskInfo = TaskInfos[DelayedImportAsIndex];
	check(TaskInfo.DelayedImportAs.IsValid());
	TaskInfo.DelayedImportAs->SuperClassPatches.Emplace(Class);
	AddDelayedImportAsDependency(TaskInfo, Class, DelayedImportAsIndex, ETaskMask::Link);
}

void FUObjectGenerator::AddFunctionPatch(int DelayedImportAsIndex, UFunction* Function, CodeSkipSizeType Offset)
{
	FTaskInfo& TaskInfo = TaskInfos[DelayedImportAsIndex];
	check(TaskInfo.DelayedImportAs.IsValid());
	TaskInfo.DelayedImportAs->FunctionPatches.Emplace(Function, Offset);
	AddDelayedImportAsDependency(TaskInfo, Function->GetOuter(), DelayedImportAsIndex, ETaskMask::Assemble);
}

void FUObjectGenerator::AddStructPropertyPatch(int DelayedImportAsIndex, FStructProperty* Property)
{
	FTaskInfo& TaskInfo = TaskInfos[DelayedImportAsIndex];
	check(TaskInfo.DelayedImportAs.IsValid());
	TaskInfo.DelayedImportAs->StructPropertyPatches.Emplace(Property);
	AddDelayedImportAsDependency(TaskInfo, Property->GetOwnerUObject(), DelayedImportAsIndex, ETaskMask::Link);
}

void FUObjectGenerator::AddObjectPropertyPatch(int DelayedImportAsIndex, FObjectProperty* Property)
{
	FTaskInfo& TaskInfo = TaskInfos[DelayedImportAsIndex];
	check(TaskInfo.DelayedImportAs.IsValid());
	TaskInfo.DelayedImportAs->ObjectPropertyPatches.Emplace(Property);
}

bool FUObjectGenerator::Link(TArray<FDiagnostic>& OutDiagnostics, ELinkMode LinkMode)
{
	check(TargetRuntime);
	bool bOverallResults = true;
	for (; TaskPlanIndex < TaskPlan.Num(); ++TaskPlanIndex)
	{
		ETaskMask Tasks = TaskPlan[TaskPlanIndex];
		FTaskInfo* TaskInfo = TaskInfoPlan[TaskPlanIndex];

#if !NO_LOGGING
		UE_LOGF(LogVerseUObjectGenerator, VERSE_UOBJECT_GENERATOR_LOG_LEVEL, "Task Execute %d: %ls Tasks: [%ls]", TaskPlanIndex, *GetTaskInfoName(*TaskInfo), *GetTaskMaskString(Tasks));
#endif

		while (Tasks != ETaskMask::None)
		{
			ETaskMask Task = (ETaskMask)((uint8)Tasks & ~((uint8)Tasks - 1));
			Tasks &= ~Task;

			bool bResult = false;
			switch (Task)
			{
			case ETaskMask::ImportAs:
				bResult = ImportAs(*TaskInfo, OutDiagnostics, LinkMode);
				break;

			case ETaskMask::Link:
				bResult = Link(*TaskInfo, OutDiagnostics, LinkMode);
				break;

			case ETaskMask::InitCDO:
				bResult = InitCDO(*TaskInfo, OutDiagnostics, LinkMode);
				break;

			case ETaskMask::Assemble:
				bResult = Assemble(*TaskInfo, OutDiagnostics, LinkMode);
				break;

			case ETaskMask::Reinstance:
				bResult = Reinstance(*TaskInfo, OutDiagnostics, LinkMode);
				break;
			}

			if (!bResult)
			{
				bOverallResults = false;
				if (LinkMode == ELinkMode::Try)
				{
					return false;
				}
				OutDiagnostics.Add(GetDiagnostic(*TaskInfo, Task, false));
			}
			TaskInfo->CompletedTasks |= Task;
		}
	}

	// Enqueue the asset redirectors for reinstancing.
	for (const auto& [AliasClassInstance, TargetClassInstance] : AssetRedirectorsToReinstance)
	{
		if (AliasClassInstance.IsValid() && TargetClassInstance.IsValid())
		{
			TargetRuntime->EnqueueReinstancingTask(AliasClassInstance.Get(), TargetClassInstance.Get());
		}
	}

	if (LinkMode == ELinkMode::Try)
	{
		for (PackageInfo& Info : PackageInfos)
		{
			FString PackagePath = FString(Verse::Names::GetUPackagePath<TCHAR>(Info.Name.ToString()));
			UPackage* Package = FindPackage(nullptr, *PackagePath);
			TArray<TObjectPtr<UObject>> Roots(Info.NewTypes);
			Roots.Append(Info.UHTTypes);
			Verse::NotifyCompiledPackage(nullptr, Package, Roots);
		}
	}

	return bOverallResults;
}

bool FUObjectGenerator::ApplyCustomAttributes(void* Element, FTaskInfo& TaskInfo, TArray<FDiagnostic>& OutDiagnostics)
{
	FApplyCustomAttributeArray* Array = TaskInfo.CustomAttributes.Find(Element);
	if (Array == nullptr)
	{
		return false;
	}

	for (FApplyCustomAttribute& CustomAttribute : *Array)
	{
		CustomAttribute.Apply(OutDiagnostics);
	}
	return true;
}

bool FUObjectGenerator::ImportAs(FTaskInfo& TaskInfo, TArray<FDiagnostic>& OutDiagnostics, ELinkMode LinkMode)
{
	FDelayedImportAs& DelayedImportAs = *TaskInfo.DelayedImportAs;
	FString ModuleName = ::FPackageName::GetShortName(::FPackageName::ObjectPathToPackageName(DelayedImportAs.ImportPath));

	if (LinkMode == ELinkMode::Force)
	{
		FModuleManager::Get().LoadModule(*ModuleName);
	}

	UStruct* Struct = LoadObject<UStruct>(nullptr, *DelayedImportAs.ImportPath);

	if (Struct == nullptr)
	{
		if (FModuleManager::Get().IsModuleLoaded(*ModuleName))
		{
#if WITH_VERSE_COMPILER
			OutDiagnostics.Add({
				{
					uLang::GetDiagnosticInfo(uLang::EDiagnostic::ErrAssembler_UnresolvedLinking).ReferenceCode,
					ELogVerbosity::Error,
					FString::Printf(TEXT("Failed to import `%s` even though its associated C++ module (`%s`) is loaded -- is the object path correct? Did you forget the object name's prefix ('U','F','A', etc.)?"),
						*DelayedImportAs.ImportPath, *ModuleName)
				},
				TaskInfo.Locus
				});
#endif // WITH_VERSE_COMPILER
		}

		if (LinkMode == ELinkMode::Force)
		{
			auto SetPropertyError = [](FProperty* Property)
				{
					UVerseClass* OwnerClass = Cast<UVerseClass>(Property->GetOwnerClass());
					if (ensure(OwnerClass))
					{
						UStruct* OwnerStruct = Property->GetOwnerStruct();
						if (OwnerClass == OwnerStruct)
						{
							OwnerClass->SolClassFlags |= EVerseClassFlags::VCLASS_Err_Incomplete;
						}
						else if (UFunction* OwnerFunc = Cast<UFunction>(OwnerStruct))
						{
							// @TODO: this should be a per-function flag; a class flag is not granular enough
							OwnerClass->SolClassFlags |= EVerseClassFlags::VCLASS_Err_Inoperable;
						}
					}
				};

			if (!DelayedImportAs.StructPropertyPatches.IsEmpty())
			{
				for (FStructProperty* StructProperty : DelayedImportAs.StructPropertyPatches)
				{
					SetPropertyError(StructProperty);
				}
			}

			if (!DelayedImportAs.ObjectPropertyPatches.IsEmpty())
			{
				for (FObjectProperty* ObjectProperty : DelayedImportAs.ObjectPropertyPatches)
				{
					SetPropertyError(ObjectProperty);
				}
			}

			if (!DelayedImportAs.FunctionPatches.IsEmpty())
			{
				for (const FFunctionPatch& Patch : DelayedImportAs.FunctionPatches)
				{
					UVerseClass* OwnerClass = Cast<UVerseClass>(Patch.Function->GetOwnerClass());
					if (ensure(OwnerClass))
					{
						// @TODO: this should be a per-function flag; a class flag is not granular enough
						OwnerClass->SolClassFlags |= EVerseClassFlags::VCLASS_Err_Inoperable;
					}
				}
			}

			if (!DelayedImportAs.SuperClassPatches.IsEmpty())
			{
				UClass* SuperClass = UObject::StaticClass();
				for (UClass* Class : DelayedImportAs.SuperClassPatches)
				{
					Class->SetSuperStruct(SuperClass);
					Class->PropertyLink = SuperClass->PropertyLink;
					Class->ClassConfigName = SuperClass->ClassConfigName;
					if (UVerseClass* AsVerseClass = Cast<UVerseClass>(Class))
					{
						AsVerseClass->SolClassFlags |= EVerseClassFlags::VCLASS_Err_Incomplete;
					}
				}
			}
		}
	}
	else
	{
		TaskInfo.Object = Struct;

		if (!DelayedImportAs.StructPropertyPatches.IsEmpty())
		{
			UScriptStruct* AsScriptStruct = CastChecked<UScriptStruct>(Struct);
			for (FStructProperty* StructProperty : DelayedImportAs.StructPropertyPatches)
			{
				StructProperty->Struct = AsScriptStruct;
			}
		}

		if (!DelayedImportAs.ObjectPropertyPatches.IsEmpty())
		{
			UClass* AsClass = CastChecked<UClass>(Struct);
			for (FObjectProperty* ObjectProperty : DelayedImportAs.ObjectPropertyPatches)
			{
				ObjectProperty->SetPropertyClass(AsClass);
			}
		}

		if (!DelayedImportAs.FunctionPatches.IsEmpty())
		{
			for (const FFunctionPatch& Patch : DelayedImportAs.FunctionPatches)
			{
				if (Patch.Function->Script.IsValidIndex(Patch.Offset) && Patch.Offset + sizeof(UObject*) < (uint32)Patch.Function->Script.Num())
				{
					uint8* PatchPoint = Patch.Function->Script.GetData() + Patch.Offset;
					FMemory::Memcpy(PatchPoint, &Struct, sizeof(Struct));
				}
			}
		}

		// Replace the placeholder stored by link-time code on the recorded classes' CDOs, subobjects and instances
		if (DelayedImportAs.Placeholder && !DelayedImportAs.FixupRoots.IsEmpty())
		{
			TSet<UObject*> Objects;
			for (UObject* Root : DelayedImportAs.FixupRoots)
			{
				UClass* RootClass = Cast<UClass>(Root);
				if (!RootClass)
				{
					// Only classes have instances to scan; a struct root (struct member default) is not covered yet
					UE_LOGF(LogVerseUObjectGenerator, Verbose, "Skipping non-class fixup root %ls for delayed import '%ls'", *Root->GetPathName(), *DelayedImportAs.ImportPath);
					continue;
				}
				TArray<UObject*> RootObjects;
				GetObjectsOfClass(RootClass, RootObjects, /*bIncludeDerivedClasses*/ true, RF_NoFlags, EInternalObjectFlags::Garbage);
				Objects.Append(RootObjects);
			}

			TMap<UObject*, UObject*> Replacements;
			Replacements.Add(DelayedImportAs.Placeholder, Struct);
			for (UObject* Object : Objects)
			{
				FArchiveReplaceObjectRef<UObject> ReplaceAr(Object, Replacements, EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
				if (ReplaceAr.GetCount() > 0)
				{
					UE_LOGF(LogVerseUObjectGenerator, Verbose, "Replaced %lld placeholder reference(s) to delayed import '%ls' in %ls", ReplaceAr.GetCount(), *DelayedImportAs.ImportPath, *Object->GetPathName());
				}
			}
		}

		if (!DelayedImportAs.SuperClassPatches.IsEmpty())
		{
			UClass* SuperClass = CastChecked<UClass>(Struct);
			for (UClass* Class : DelayedImportAs.SuperClassPatches)
			{
				Class->SetSuperStruct(SuperClass);
				Class->PropertyLink = SuperClass->PropertyLink;
				Class->ClassConfigName = SuperClass->ClassConfigName;
			}
		}
	}
	return Struct != nullptr;
}

bool FUObjectGenerator::Link(FTaskInfo& TaskInfo, TArray<FDiagnostic>& OutDiagnostics, ELinkMode LinkMode)
{
	check(TargetRuntime);
	if (UStruct* AsStruct = Cast<UStruct>(TaskInfo.Object))
	{
		UClass* AsClass = Cast<UClass>(AsStruct);

		// Use a redundant SetSuperStruct to make sure the cached super-struct chain is computed correctly.
		// UStruct::SetSuperStruct assumes the full SuperStruct chain is available.
		AsStruct->SetSuperStruct(AsStruct->GetSuperStruct());

		AsStruct->Bind();

		// Relinking accounts for empty classes, and updates the property size to 
		// account for the parent's (UObject's) properties
		AsStruct->StaticLink(/*bRelinkExistingProperties =*/true);

		// If this is a class, inherit the parent class's config name.
		if (AsClass != nullptr)
		{
			AsClass->ClassConfigName = AsClass->GetSuperClass()->ClassConfigName;
		}

		if (EnumHasAnyFlags(TaskInfo.TaskOptions, ETaskOption::MarkFunctionNative))
		{
			if (UFunction* AsFunction = Cast<UFunction>(AsStruct))
			{
				AsFunction->FunctionFlags |= FUNC_Native;
			}
		}

		// Bind() gave every script function UObject::ProcessInternal; functions of BPVerse dialect classes (reflected
		// engine ancestry, see VerseBPVerseDialect.h) get the entry thunk that runs them under the actor's content scope.
		if (!Verse::FBPVerseRuntimeDelegates::InstallEntryThunks.ExecuteIfBound(AsStruct))
		{
			const UFunction* AsFunction = Cast<UFunction>(AsStruct);
			const UVerseClass* OwnerClass = Cast<UVerseClass>(AsFunction ? AsFunction->GetOwnerClass() : AsStruct);
			ensureMsgf(!OwnerClass || !OwnerClass->IsBPVerseDialect(), TEXT("FBPVerseRuntimeDelegates::InstallEntryThunks is not bound, so `%s` gets no BPVerse entry thunk."), *AsStruct->GetPathName());
		}

		// Apply the attributes
		bool bPropertyHasAttributes = false;
		bool bFunctionHasAttributes = false;
		ApplyCustomAttributes(AsStruct, TaskInfo, OutDiagnostics);
		for (FField* Field = AsStruct->ChildProperties; Field != nullptr; Field = Field->Next)
		{
			bPropertyHasAttributes |= ApplyCustomAttributes(Field, TaskInfo, OutDiagnostics);
		}

		for (UField* Field = AsStruct->Children; Field != nullptr; Field = Field->Next)
		{
			bFunctionHasAttributes |= ApplyCustomAttributes(Field, TaskInfo, OutDiagnostics);
		}

		// A function attribute may have made a function an RPC (FUNC_Net, e.g. `@rpc`). UClass::SetUpRuntimeReplicationData
		// builds ClassReps/NetFields once and then early-outs on CLASS_ReplicationDataIsSetUp, so the flag is cleared first
		// to make it rebuild from the flags as they now are, as UFunction::PostLoad does for a loaded FUNC_Net function.
		if (AsClass != nullptr && bFunctionHasAttributes)
		{
			AsClass->ClassFlags &= ~CLASS_ReplicationDataIsSetUp;
		}

		// If a property has attributes, it might have changed replication settings.
		if (AsClass != nullptr && (bPropertyHasAttributes || bFunctionHasAttributes))
		{
			AsClass->SetUpRuntimeReplicationData();
		}

		// NOTE:
		//
		// Traditionally we have waited to create the CDO until we can immediately run the init Verse Method.
		// However, with Verse hot reload, if the following is true, we have a problem:
		//
		// 1) The class contains a function that depends on a @import_as that can't be resolved yet.
		// 2) The package that contains the asset above depends on the Verse scripts being compile.
		// 3) The act of loading the asset causes the *ORIGINAL* _Verse package to be loaded.
		//
		// The problem is that even though the loading of the _Verse package doesn't cause an issue with
		// the UClasses themselves because they have been marked as loaded later in the process by the beacon
		// client, the CDO has yet to be created and will be loaded from the package.  In some versions of the
		// code, this resulted in an assert. 
		//
		// While the assert is unfortunate, we don't want package loading to create the CDO, so we create it here.
		// However, in the future we should have the ability to tell the package loader to ignore requests to 
		// load the _Verse package currently being compiled or has previously been compile unless both new 
		// assets and verse code is being pushed to the server.
		//
		// Also, VNI and UHT classes will have already had their CDOs created.
		UVerseClass* AsVerseClass = Cast<UVerseClass>(AsStruct);
		if (AsVerseClass != nullptr && !AsVerseClass->IsNativeBound())
		{
			AsVerseClass->GetDefaultObject();
		}
	}

	else if (UEnum* AsEnum = Cast<UEnum>(TaskInfo.Object))
	{
		if (UVerseEnum* AsVerseEnum = Cast<UVerseEnum>(AsEnum))
		{
			if (EnumHasAnyFlags(AsVerseEnum->VerseEnumFlags, EVerseEnumFlags::NativeBound))
			{
				IVerseNativeModule::Get().TryBindVniType(TargetRuntime.ToSharedRef(), AsEnum);
			}
		}

		ApplyCustomAttributes(AsEnum, TaskInfo, OutDiagnostics);
	}
	return true;
}

bool FUObjectGenerator::InitCDO(FTaskInfo& TaskInfo, TArray<FDiagnostic>& OutDiagnostics, ELinkMode LinkMode)
{
	if (UClass* AsClass = Cast<UClass>(TaskInfo.Object))
	{
		UVerseClass* VerseClass = Cast<UVerseClass>(AsClass);
		AsClass->ClearFlags(RF_BeingRegenerated);
		UObject* CDO = AsClass->GetDefaultObject();

		if (ensureAlwaysMsgf(CDO, TEXT("Expecting the CDO to be created at this point")))
		{
			// Run the init function if supplied
			if (TaskInfo.InitCDO)
			{
				// The init function is Verse. A build releases its execution block to run it.
				const verse::FScopedAllowExecutionForBuild AllowExecutionForBuild;

				verse::FTransientContentScopeGuard TransientContentScopeGuard(CDO);
				const bool bIsModule = VerseClass && (VerseClass->SolClassFlags & EVerseClassFlags::VCLASS_Module);
				FInstantiationScope InitCtx({.Outer = CDO, .Flags = RF_Public | RF_Transactional | RF_ArchetypeObject | RF_DefaultSubObject, .bModuleTopLevel = bIsModule});

				// #jira SOL-6303: What should we do with a failing transaction?
				AutoRTFM::ETransactionResult TransactionResult = AutoRTFM::Transact([this, CDO, InitCDO = TaskInfo.InitCDO]
				{
					// SOL-8272 - Reset the BPVM runaway detection state so previous runs with a runaway exception don't prevent proper CDO initialization here
					GInitRunaway();
					CDO->ProcessEvent(InitCDO, /*Params =*/nullptr);
				});

				if (TransactionResult == AutoRTFM::ETransactionResult::AbortedByRequest
					|| !TransientContentScopeGuard.GetScope()->ShouldExecuteCodeWithThisScope())
				{
					OutDiagnostics.Add({
						// FDiagnosticInfo
						{
							// ReferenceCode
							uLang::GetDiagnosticInfo(uLang::EDiagnostic::ErrAssembler_RuntimeError).ReferenceCode,
							// Severity
							ELogVerbosity::Error,
							// Message
							TEXT("Runtime error while evaluating module.")
						},
						// FDiagnosticLocus
						TaskInfo.Locus
						});

					// Don't return false, which would prevent dependent link tasks from executing.
					// Because we don't handle certain link tasks not executing robustly, we instead just log and error and continue linking.
				}
				else if (TransactionResult == AutoRTFM::ETransactionResult::Committed && VerseClass)
				{
					VerseClass->NormalizeReplicatedFloatDefaults(CDO);
				}

#if WITH_EDITORONLY_DATA
				if (VerseClass)
				{
					VerseClass->TrackDefaultInitializedProperties(CDO);					
				}
#endif
			}

			// Verse CDO should not need Overridable Serialization enabled as it should just have the whole through its init function if any
			FOverridableManager::Get().Disable(CDO, /*bPropagateToSubObjects*/true);

			if (VerseClass)
			{
				VerseClass->PrePopulateVerseFields(CDO);
			}
		}

		UVerseClass::RenameDefaultSubobjects(CDO);
	}
	return true;
}

bool FUObjectGenerator::Assemble(FTaskInfo& TaskInfo, TArray<FDiagnostic>& OutDiagnostics, ELinkMode LinkMode)
{
	if (UStruct* AsStruct = Cast<UStruct>(TaskInfo.Object))
	{
		// Collect all UObjects referenced by FProperties and bytecode
		AsStruct->CollectBytecodeAndPropertyReferencedObjectsRecursively();
		if (UClass* AsClass = Cast<UClass>(TaskInfo.Object))
		{
			// Assemble the GC token stream
			AsClass->AssembleReferenceTokenStream(/*bForce=*/true);
		}
	}
	return true;
}

bool FUObjectGenerator::Reinstance(FTaskInfo& TaskInfo, TArray<FDiagnostic>& OutDiagnostics, ELinkMode LinkMode)
{
	check(TargetRuntime);

	// Ignore if we don't have an existing point
	if (TaskInfo.Existing == nullptr)
	{
		return true;
	}

	UVerseClass* NewClass = Cast<UVerseClass>(TaskInfo.Object);
	UClass* OldClass = Cast<UClass>(TaskInfo.Existing);
	if (NewClass == nullptr || OldClass == nullptr)
	{
		return true;
	}

	if (NewClass->IsErrIncomplete())
	{
		return false;
	}

	TargetRuntime->EnqueueReinstancingTask(OldClass, NewClass);
	return true;
}

TArray<TArray<FUObjectGenerator::FCycle>> FUObjectGenerator::Plan()
{
	TArray<TArray<FUObjectGenerator::FCycle>> Cycles;

	// The planner uses two lists that will be combined into the final list.  The problem is that any import_as that
	// imports a blueprint will probably load the blueprint.  The issue is that if that blueprint references verse types,
	// then we need to make the best attempt at insuring those verse types have been created.
	//
	// So, the first list will contain all types that do not depend on an imported blueprint followed by those that do.
	// HOWEVER, we currently have no mechanism to guarantee this to always work.  If we have a circular dependency with
	// two import_as blueprints, there will be problems that we can't really surface to the user at this point.  
	TArray<FTaskInfo*> BlueprintTaskInfoPlan;
	TArray<ETaskMask> BlueprintTaskPlan;
	TaskPlan.Reserve(TaskInfos.Num());
	TaskInfoPlan.Reserve(TaskInfos.Num());
	auto AddTask = [this, &BlueprintTaskInfoPlan, &BlueprintTaskPlan](ETaskMask Task, FTaskInfo* TaskInfo)
	{
		bool bLinkBlueprintReference = EnumHasAnyFlags(TaskInfo->ImportAsDelayTasks, Task);
		TArray<FTaskInfo*>& LocalTaskInfoPlan = bLinkBlueprintReference ? BlueprintTaskInfoPlan : TaskInfoPlan;
		TArray<ETaskMask>& LocalTaskPlan = bLinkBlueprintReference ? BlueprintTaskPlan : TaskPlan;

		if (LocalTaskInfoPlan.Num() > 0 && LocalTaskInfoPlan.Last() == TaskInfo)
		{
			LocalTaskPlan.Last() |= Task;
		}
		else
		{
			LocalTaskPlan.Add(Task);
			LocalTaskInfoPlan.Add(TaskInfo);
		}
	};

	// Plan the structures, enumerations, and import_as.  It is important that we link all the structures first.
	for (FTaskInfo& TaskInfo : TaskInfos)
	{
		if (EnumHasAnyFlags(TaskInfo.Tasks, ETaskMask::ImportAs | ETaskMask::Link))
		{
			if (TaskInfo.Object == nullptr || TaskInfo.Object->IsA<UScriptStruct>() || TaskInfo.Object->IsA<UEnum>())
			{
				Plan(TaskInfo, nullptr, nullptr, AddTask, Cycles);
			}
		}
	}

	// Plan the functions.  Functions attached to structures must be link AFTER the structures are linked.
	// For functions attached to classes, we can link them immediately since references to classes aren't
	// important.
	//
	// NOTE: In traditional UE, the following happens:
	//
	// 1) Class is created.  This will always be true for this code.
	// 2) Native functions pointers are registered with the class (just the C++ method addr, not the UFunction).  This is NOT being done ATM.
	// 3) Functions are initialized
	// 4) Remaining aspects of the classes are initialized
	//
	// Doing this in the proper order would eliminate the need to have the special FUNC_Native flag being set post binding.
	// By not setting the flag, the functions must be patched at a later time and then the native flag set.  Without the 
	// flag during binding, it is assumed the function is a script function. 

	for (FTaskInfo& TaskInfo : TaskInfos)
	{

		// We need to process this task info if it is marked for linking OR
		// if it is a UHT native verse class.
		bool bProcess = EnumHasAnyFlags(TaskInfo.Tasks, ETaskMask::Link);
		if (!bProcess)
		{
			UVerseClass* AsVerseClass = Cast<UVerseClass>(TaskInfo.Object);
			bProcess = AsVerseClass != nullptr && AsVerseClass->IsUHTNative();
		}
		if (!bProcess)
		{
			continue;
		}

		// Structure functions are implicit assembly dependencies
		for (UFunction* Function : TaskInfo.StructureFunctions)
		{
			const FTaskInfo* DependencyTaskInfo = Plan(Function, nullptr, nullptr, AddTask, Cycles);
			// We propagate function reference flags to the structure.  This might not be required.
			PropagateBlueprintReference(&TaskInfo, DependencyTaskInfo, ETaskMask::Link);
		}

		if (UStruct* AsStruct = Cast<UStruct>(TaskInfo.Object))
		{
			// Initialize the functions to make sure that any structure they reference are also initialized
			for (UField* Field = AsStruct->Children; Field != nullptr; Field = Field->Next)
			{
				if (int* FieldExisting = TaskInfoLookup.Find(Field))
				{
					FTaskInfo& FieldTaskInfo = TaskInfos[*FieldExisting];
					// We propagate class to functions so that functions aren't initialized too soon
					PropagateBlueprintReference(&FieldTaskInfo, &TaskInfo, ETaskMask::Link);
					Plan(FieldTaskInfo, nullptr, nullptr, AddTask, Cycles);
				}
			}
		}
	}

	// Plan the classes.
	for (FTaskInfo& TaskInfo : TaskInfos)
	{
		// We check both Link and InitCDO since UHT classes will only have InitCDO set.
		if (EnumHasAnyFlags(TaskInfo.Tasks, ETaskMask::Link | ETaskMask::InitCDO))
		{
			if (TaskInfo.Object->IsA<UClass>())
			{
				Plan(TaskInfo, nullptr, nullptr, AddTask, Cycles);
			}
		}
	}

	// Check for anything that wasn't planned before.  This shouldn't happen but is here as a catch all.
	for (FTaskInfo& TaskInfo : TaskInfos)
	{
		if (EnumHasAnyFlags(TaskInfo.Tasks, ETaskMask::Link) && !EnumHasAnyFlags(TaskInfo.CompletedTasks, ETaskMask::Link))
		{
			Plan(TaskInfo, nullptr, nullptr, AddTask, Cycles);
		}
	}

	// Handle the re-instances.
	for (FTaskInfo& TaskInfo : TaskInfos)
	{
		if (EnumHasAnyFlags(TaskInfo.Tasks, ETaskMask::Reinstance))
		{
			AddTask(ETaskMask::Reinstance, &TaskInfo);
		}
	}

	// Merge the blueprint entries
	TaskPlan.Append(MoveTemp(BlueprintTaskPlan));
	TaskInfoPlan.Append(MoveTemp(BlueprintTaskInfoPlan));

#if !NO_LOGGING
	if (!LogVerseUObjectGenerator.IsSuppressed(ELogVerbosity::VERSE_UOBJECT_GENERATOR_LOG_LEVEL))
	{
		for (int Index = 0; Index < TaskPlan.Num(); ++Index)
		{
			ETaskMask Tasks = TaskPlan[Index];
			FTaskInfo* TaskInfo = TaskInfoPlan[Index];
			UE_LOGF(LogVerseUObjectGenerator, VERSE_UOBJECT_GENERATOR_LOG_LEVEL, "Task Plan %d: %ls Tasks: [%ls] Will Delay: [%ls]", 
				Index, *GetTaskInfoName(*TaskInfo), *GetTaskMaskString(Tasks), *GetTaskMaskString(TaskInfo->ImportAsDelayTasks));
		}
	}
#endif

	if (Cycles.IsEmpty())
	{
		CommitChanges();
	}
	return Cycles;
}


template<typename ProcessTaskType>
void FUObjectGenerator::CycleTest(FTaskInfo& TaskInfo, ETaskMask Task, FObjectChain* NextLink, FObjectChain* NextInitCDO, TArray<TArray<FCycle>>& Cycles, ProcessTaskType&& ProcessTask)
{
	// Ignore any request for a task we have already planned
	if (EnumHasAnyFlags(TaskInfo.TaskCycleDone, Task))
	{
		return;
	}

	// If this task is in progress, then we have a cycle
	if (EnumHasAnyFlags(TaskInfo.TaskCycleActive, Task))
	{
		TArray<FCycle> Cycle;
		if (Task == ETaskMask::Link)
		{
			FObjectChain Chain{ &TaskInfo, NextLink };
			CollectCycle(&Chain, Cycle);
		}
		else if (Task == ETaskMask::InitCDO)
		{
			FObjectChain Chain{ &TaskInfo, NextInitCDO };
			CollectCycle(&Chain, Cycle);
		}
		else
		{
			ensureMsgf(false, TEXT("Only Link and InitCDO tasks support cycle checking"));
		}
		Cycles.Add(MoveTemp(Cycle));
		return;
	}

	// Plan the task
	TaskInfo.TaskCycleActive |= Task;
	if (EnumHasAnyFlags(TaskInfo.Tasks, Task))
	{
		ProcessTask(TaskInfo, NextLink, NextInitCDO, Cycles);
	}
	TaskInfo.TaskCycleDone |= Task;
	return;
}

void FUObjectGenerator::PropagateBlueprintReference(FTaskInfo* To, const FTaskInfo* From, ETaskMask MaskToTest)
{
	if (From != nullptr && EnumHasAnyFlags(From->ImportAsDelayTasks, MaskToTest))
	{
		SetImportAsDelayTasks(To, MaskToTest);
	}
}

void FUObjectGenerator::Plan(FTaskInfo& TaskInfo, FObjectChain* NextLink, FObjectChain* NextInitCDO, const AddTaskFn& AddTask, TArray<TArray<FCycle>>& Cycles)
{
	CycleTest(TaskInfo, ETaskMask::ImportAs, NextLink, NextInitCDO, Cycles, [this, &AddTask](FTaskInfo& TaskInfo, FObjectChain* NextLink, FObjectChain* NextInitCDO, TArray<TArray<FCycle>>& Cycles)
		{
			AddTask(ETaskMask::ImportAs, &TaskInfo);
		});

	CycleTest(TaskInfo, ETaskMask::Link, NextLink, NextInitCDO, Cycles, [this, &AddTask](FTaskInfo& TaskInfo, FObjectChain* NextLink, FObjectChain* NextInitCDO, TArray<TArray<FCycle>>& Cycles)
		{
			FObjectChain Chain{ &TaskInfo, NextLink };

			// Make sure that all delayed imports are resolved first.  This will patch all the super/properties/function ops as needed.
			for (int DelayedImportAsIndex : TaskInfo.DelayedImportAsDependencies)
			{
				Plan(TaskInfos[DelayedImportAsIndex], &Chain, NextInitCDO, AddTask, Cycles);
			}

			if (UStruct* AsStruct = Cast<UStruct>(TaskInfo.Object))
			{
				// Make sure the super struct is initialized first
				if (UStruct* SuperStruct = AsStruct->GetSuperStruct())
				{
					const FTaskInfo* SuperTaskInfo = Plan(SuperStruct, &Chain, NextInitCDO, AddTask, Cycles);
					// If this structure derives from another structure that itself derives from a blueprint, then we must also wait on the parent.
					// We propagate the flags to make sure that happens.
					PropagateBlueprintReference(&TaskInfo, SuperTaskInfo, ETaskMask::Link);
				}

				// Make sure all structures referenced in properties are initialized.
				for (FField* Field = AsStruct->ChildProperties; Field != nullptr; Field = Field->Next)
				{
					Plan(Field, &Chain, NextInitCDO, AddTask, Cycles);
				}
			}
			AddTask(ETaskMask::Link, &TaskInfo);
		});

	CycleTest(TaskInfo, ETaskMask::InitCDO, NextLink, NextInitCDO, Cycles, [this, &AddTask](FTaskInfo& TaskInfo, FObjectChain* NextLink, FObjectChain* NextInitCDO, TArray<TArray<FCycle>>& Cycles)
		{
			FObjectChain Chain{ &TaskInfo, NextInitCDO };

			// Make sure our dependencies are done.  This handles cases where the InitCDO might reference other types.  They need to be initialized prior to the InitCDO running
			PlanInitCDODependencies(TaskInfo, NextLink, &Chain, AddTask, Cycles);

			// Create CDO
			if (UClass* AsClass = Cast<UClass>(TaskInfo.Object))
			{
				AddTask(ETaskMask::InitCDO, &TaskInfo);
			}
		});

	CycleTest(TaskInfo, ETaskMask::Assemble, NextLink, NextInitCDO, Cycles, [this, &AddTask](FTaskInfo& TaskInfo, FObjectChain* NextLink, FObjectChain* NextInitCDO, TArray<TArray<FCycle>>& Cycles)
		{
			if (TaskInfo.Object->IsA<UClass>() || TaskInfo.Object->IsA<UScriptStruct>())
			{
				AddTask(ETaskMask::Assemble, &TaskInfo);
			}
		});
}

const FUObjectGenerator::FTaskInfo* FUObjectGenerator::Plan(UObject* Object, FObjectChain* NextLink, FObjectChain* NextInitCDO, const AddTaskFn& AddTask, TArray<TArray<FCycle>>& Cycles)
{
	if (int* Existing = TaskInfoLookup.Find(Object))
	{
		FTaskInfo& TaskInfo = TaskInfos[*Existing];
		Plan(TaskInfo, NextLink, NextInitCDO, AddTask, Cycles);
		return &TaskInfo;
	}
	return nullptr;
}

// As mentioned above, we only really care about structures that are referenced by properties.  If we were to try and do the same with classes,
// we would greatly limit our ability to create circular class references.
void FUObjectGenerator::Plan(FField* Field, FObjectChain* NextLink, FObjectChain* NextInitCDO, const AddTaskFn& AddTask, TArray<TArray<FCycle>>& Cycles)
{
	if (FStructProperty* StructProperty = CastField<FStructProperty>(Field))
	{
		Plan(StructProperty->Struct, NextLink, NextInitCDO, AddTask, Cycles);
	}
	else if (FMapProperty* MapProperty = CastField<FMapProperty>(Field))
	{
		Plan(MapProperty->KeyProp, NextLink, NextInitCDO, AddTask, Cycles);
		Plan(MapProperty->ValueProp, NextLink, NextInitCDO, AddTask, Cycles);
	}
	else if (FSetProperty* SetProperty = CastField<FSetProperty>(Field))
	{
		Plan(SetProperty->ElementProp, NextLink, NextInitCDO, AddTask, Cycles);
	}
	else if (FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Field))
	{
		Plan(ArrayProperty->Inner, NextLink, NextInitCDO, AddTask, Cycles);
	}
	else if (FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Field))
	{
		Plan(OptionalProperty->GetValueProperty(), NextLink, NextInitCDO, AddTask, Cycles);
	}
}

void FUObjectGenerator::PlanInitCDODependency(FTaskInfo& DependencyTaskInfo, FObjectChain* NextLink, FObjectChain* NextInitCDO, const AddTaskFn& AddTask, TArray<TArray<FCycle>>& Cycles)
{
	// If we are doing an import_as, we can assume it is a class.  Anything that isn't a class can't be import_as and delayed.
	if (EnumHasAnyFlags(DependencyTaskInfo.Tasks, ETaskMask::ImportAs) || DependencyTaskInfo.Object->IsA<UClass>())
	{
		Plan(DependencyTaskInfo, NextLink, NextInitCDO, AddTask, Cycles);
	}
	else
	{
		PlanInitCDODependencies(DependencyTaskInfo, NextLink, NextInitCDO, AddTask, Cycles);
	}
}

void FUObjectGenerator::PlanInitCDODependencies(FTaskInfo& TaskInfo, FObjectChain* NextLink, FObjectChain* NextInitCDO, const AddTaskFn& AddTask, TArray<TArray<FCycle>>& Cycles)
{
	for (int dependency : TaskInfo.AdditionalInitCDODependencies)
	{
		FTaskInfo& DependencyTaskInfo = TaskInfos[dependency];
		PlanInitCDODependency(DependencyTaskInfo, NextLink, NextInitCDO, AddTask, Cycles);
		PropagateBlueprintReference(&TaskInfo, &DependencyTaskInfo, ETaskMask::InitCDO);
	}
}

void FUObjectGenerator::CollectCycle(FObjectChain* Next, TArray<FCycle>& Cycle)
{
	if (Next->Next != nullptr)
	{
		CollectCycle(Next->Next, Cycle);
	}
	Cycle.Add(FCycle{ Next->TaskInfo->Object, Next->TaskInfo->Locus });
}

bool FUObjectGenerator::IsFullyLinked() const
{
	return TaskPlanIndex >= TaskPlan.Num();
}

FString FUObjectGenerator::GetTaskInfoName(const FTaskInfo& TaskInfo)
{
	if (TaskInfo.DelayedImportAs)
	{
		return TaskInfo.DelayedImportAs->ImportPath;
	}
	if (TaskInfo.Object != nullptr)
	{
		return TaskInfo.Object->GetPathName();
	}
	return TEXT("???Unknown???");
}

FString FUObjectGenerator::GetDiagnosticDescription(const FTaskInfo& TaskInfo, ETaskMask Task)
{
	FString Name = GetTaskInfoName(TaskInfo);
	switch (Task)
	{
	case ETaskMask::ImportAs:
		return FString::Printf(TEXT("import resolve '%s'."), *Name);

	case ETaskMask::Link:
		return FString::Printf(TEXT("link '%s'."), *Name);

	case ETaskMask::InitCDO:
		return FString::Printf(TEXT("create CDO for '%s'."), *Name);

	case ETaskMask::Assemble:
		return FString::Printf(TEXT("assemble '%s'."), *Name);

	case ETaskMask::Reinstance:
		return FString::Printf(TEXT("re-instance '%s'."), *Name);

	case ETaskMask::None:
	default:
		check(false);
		return FString::Printf(TEXT("unknown task for '%s'."), *Name);
	}
}

FString FUObjectGenerator::GetTaskMaskString(ETaskMask Task)
{
	TStringBuilderWithBuffer<TCHAR, 128> Builder;
	auto Append = [&Builder](const TCHAR* Text)
		{
			if (Builder.Len() > 0)
			{
				Builder.Append(TEXT(", "));
			}
			Builder.Append(Text);
		};

	if (EnumHasAnyFlags(Task, ETaskMask::ImportAs))
	{
		Append(TEXT("ImportAs"));
	}
	if (EnumHasAnyFlags(Task, ETaskMask::Link))
	{
		Append(TEXT("Link"));
	}
	if (EnumHasAnyFlags(Task, ETaskMask::InitCDO))
	{
		Append(TEXT("InitCDO"));
	}
	if (EnumHasAnyFlags(Task, ETaskMask::Assemble))
	{
		Append(TEXT("Assemble"));
	}
	if (EnumHasAnyFlags(Task, ETaskMask::Reinstance))
	{
		Append(TEXT("Reinstance"));
	}
	if (Builder.Len() == 0)
	{
		Builder.Append(TEXT("None"));
	}
	return Builder.ToString();
}

FDiagnostic FUObjectGenerator::GetDiagnostic(const FTaskInfo& TaskInfo, ETaskMask Task, bool bSuccess)
{
	const TCHAR* State = TEXT("Completed:");
	uLang::EDiagnostic Diagnostic = uLang::EDiagnostic::Ok;
	ELogVerbosity::Type Verbosity = ELogVerbosity::Verbose;
	if (!bSuccess)
	{
		State = TEXT("Unable to");
		Diagnostic = uLang::EDiagnostic::ErrAssembler_UnresolvedLinking;
		Verbosity = ELogVerbosity::Error;
	}

	FString Text = FString::Printf(TEXT("%s %s"), State, *GetDiagnosticDescription(TaskInfo, Task));
	return { { uLang::GetDiagnosticInfo(Diagnostic).ReferenceCode, Verbosity, Text }, TaskInfo.Locus };
}

void FUObjectGenerator::GetLinkStatus(TArray<FDiagnostic>& OutDiagnostics) const
{
	for (int Index = TaskPlanIndex; Index < TaskPlan.Num(); ++Index)
	{
		const FTaskInfo* TaskInfo = TaskInfoPlan[Index];
		ETaskMask Tasks = TaskPlan[Index] & ~TaskInfo->CompletedTasks;
		while (Tasks != ETaskMask::None)
		{
			ETaskMask Task = (ETaskMask)((uint8)Tasks & ~((uint8)Tasks - 1));
			Tasks &= ~Task;
			OutDiagnostics.Add(GetDiagnostic(*TaskInfoPlan[Index], Task, false));
		}
	}
}

} // namespace Verse

#undef VERSE_UOBJECT_GENERATOR_LOG_LEVEL

#endif // WITH_VERSE_COMPILER && WITH_VERSE_BPVM
