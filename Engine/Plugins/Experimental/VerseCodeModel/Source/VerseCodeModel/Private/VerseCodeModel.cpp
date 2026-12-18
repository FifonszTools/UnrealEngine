// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModel.h"

#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelProgramReader.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "HAL/FileManager.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Read/VerseCodeModelExtract.h"
#include "Templates/UniquePtr.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModelAdoptedFiles.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelMemory.h"
#include "VerseCodeModelRenames.h"

#define LOCTEXT_NAMESPACE "VerseCodeModel"

const TCHAR* LexToString(EVerseCodeModelState State)
{
	switch (State)
	{
	case EVerseCodeModelState::Available:
		return TEXT("Available");
	case EVerseCodeModelState::Building:
		return TEXT("Building");
	case EVerseCodeModelState::LastBuildFailed:
		return TEXT("LastBuildFailed");
	}

	return TEXT("Unknown");
}

FVerseCodeModel::FVerseCodeModel(TSharedRef<FVerseCodeModelCompiler> InCompiler)
	: Reader(MakeUnique<FVerseCodeModelProgramReader>(FVerseCodeModelProgramReader::FPrivateToken{}, MoveTemp(InCompiler)))
	, Renames(MakeUnique<FVerseCodeModelRenames>(*this))
	, AdoptedFiles(MakeUnique<FVerseCodeModelAdoptedFiles>())
	, QueryApi(*this)
	, ProgramApi(*this)
	, HeldApi(*this)
	, ValidationApi(*this)
	, TextApi(*this)
	, SourceApi(*this)
	, EventApi(*this)
	, DebugApi(*this)
	, ListingsApi(*this)
{
	// No handle kept: the model owns the reader, so the binding goes with it.
	Reader->OnModelChanged().AddRaw(this, &FVerseCodeModel::HandleReaderModelChanged);
}

const FVerseCodeModelQuery& FVerseCodeModel::Query() const
{
	return QueryApi;
}

const FVerseCodeModelProgram& FVerseCodeModel::Program() const
{
	return ProgramApi;
}

const FVerseCodeModelHeld& FVerseCodeModel::Held() const
{
	return HeldApi;
}

const FVerseCodeModelValidation& FVerseCodeModel::Validation() const
{
	return ValidationApi;
}

const FVerseCodeModelText& FVerseCodeModel::Text() const
{
	return TextApi;
}

FVerseCodeModelText& FVerseCodeModel::Text()
{
	return TextApi;
}

const FVerseCodeModelSource& FVerseCodeModel::Source() const
{
	return SourceApi;
}

FVerseCodeModelSource& FVerseCodeModel::Source()
{
	return SourceApi;
}

FVerseCodeModelEvent& FVerseCodeModel::Event()
{
	return EventApi;
}

const FVerseCodeModelDebug& FVerseCodeModel::Debug() const
{
	return DebugApi;
}

FVerseCodeModelListings& FVerseCodeModel::Listings() const
{
	return ListingsApi;
}

FVerseCodeModel::~FVerseCodeModel()
{
	// First, while the reader is still there: the listings stop listening to its compiler, which may outlive the model.
	ListingsApi.DetachAll();

	// Every class holds a reference to this model, so only the cache may still own one: anything else would dangle.
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Pair : ClassInstances)
	{
		ensureMsgf(Pair.Value.IsUnique(), TEXT("'%s' outlives its code model."), *Pair.Key);
	}

	check(IsInGameThread());
	ClassInstances.Empty();
	ModuleInstances.Empty();
	Reader.Reset();
}

namespace UE::VerseCodeModel::Private
{
bool IsInstanceEvictable(const TSharedRef<FVerseCodeModelClass>& Instance)
{
	return Instance.IsUnique() && !Instance->IsModified() && !FModelBuilder::IsClassAdded(Instance.Get()) && !FModelBuilder::IsClassGenerated(Instance.Get());
}

bool IsModuleEvictable(const TSharedRef<FVerseCodeModelVerseModule>& Module)
{
	return Module.IsUnique() && !Module->IsModified();
}
}

void FVerseCodeModel::HandleReaderModelChanged()
{
	++ProgramGeneration;

	// Before the refresh below, which reads runtime values: until listeners forget the generated types, a class this build
	// added resolves to no type.
	ProgramChangedEvent.Broadcast();

	// Neither evicted nor refreshed: a refresh from a failed build would drop every class it no longer resolves and
	// discard the unsaved edits of the rest. Listeners are still told, so that they can turn read-only.
	if (Reader->GetState() == EVerseCodeModelState::LastBuildFailed)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The last Verse build failed; keeping the %d open class instances as they were.", ClassInstances.Num());
		ModelChangedEvent.Broadcast();
		return;
	}

	// The classes of every file are the built program's again: whoever adopted a file adopts it anew over this program.
	AdoptedFiles->Empty();

	// Evicted before the refresh, which would otherwise redo every instance ever handed out. FindClass extracts an
	// evicted class again from the new build when asked, so a client holding a weak pointer resolves it again by path.
	if (UE::VerseCodeModel::Private::IsCacheEvictionOnVerseRebuildEnabled())
	{
		const int32 InstanceNum = ClassInstances.Num();
		for (TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>::TIterator It(ClassInstances); It; ++It)
		{
			if (UE::VerseCodeModel::Private::IsInstanceEvictable(It.Value()))
			{
				It.RemoveCurrent();
			}
		}
		UE_LOGF(LogVerseCodeModel, Log, "Evicted %d of %d cached class instances.", InstanceNum - ClassInstances.Num(), InstanceNum);

		for (TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>::TIterator It(ModuleInstances); It; ++It)
		{
			if (UE::VerseCodeModel::Private::IsModuleEvictable(It.Value()))
			{
				It.RemoveCurrent();
			}
		}
	}

	RefreshFromProgram(/*bKeepSavedRenames*/ true);
}

FVerseCodeModelResult FVerseCodeModel::DiscardEdits()
{
	check(IsInGameThread());

	// Only a program that built is whole enough to go back to.
	if (Reader->GetState() != EVerseCodeModelState::Available)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotDiscardedWhileUnavailable", "The edits are not discarded while the code model is {0}."), FText::FromString(LexToString(Reader->GetState()))));
	}

	// An added class is the model's alone, with nothing in the program to refresh it from; so is an added module.
	for (TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>::TIterator It(ClassInstances); It; ++It)
	{
		if (UE::VerseCodeModel::FModelBuilder::IsClassAdded(It.Value().Get()))
		{
			It.RemoveCurrent();
		}
	}
	for (TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>::TIterator It(ModuleInstances); It; ++It)
	{
		if (It.Value()->IsDeclarationAdded())
		{
			It.RemoveCurrent();
		}
	}

	AdoptedFiles->Empty();

	// The undo records are of the edits dropped here.
	++ProgramGeneration;

	UE_LOGF(LogVerseCodeModel, Log, "Discarding the code model's edits: %d class instances go back to the program.", ClassInstances.Num());
	RefreshFromProgram(/*bKeepSavedRenames*/ false);
	return FVerseCodeModelResult::Ok();
}

void FVerseCodeModel::RefreshFromProgram(bool bKeepSavedRenames)
{
	ExtractedSinceModelChangeNum = 0;
	Renames->RevertRenamesNotBuilt(bKeepSavedRenames);

	for (TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>::TIterator It(ModuleInstances); It; ++It)
	{
		TArray<UE::Core::FVersePath> Submodules;
		TArray<UE::Core::FVersePath> Classes;
		bool bEditable = false;
		if (!Reader->DescribeModule(It.Key(), Submodules, Classes, bEditable))
		{
			// The model's own, until a build has the module: one AddModule made and nobody saved stays added.
			if (It.Value()->IsDeclarationAdded())
			{
				continue;
			}

			UE_LOGF(LogVerseCodeModel, Log, "'%ls' is no longer a module; dropping its node.", *It.Key());
			It.RemoveCurrent();
			continue;
		}

		// A build that has the module has seen its add, and puts back a removal it did not see.
		UE::VerseCodeModel::FModelBuilder::SetModuleWriteIntent(It.Value().Get(), EVerseCodeModelWriteIntent::Keep);
		UE::VerseCodeModel::FModelBuilder::SetModuleEditable(It.Value().Get(), bEditable);

		// Into the same member nodes, as a class is refreshed.
		Reader->ExtractModuleMembers(It.Value().Get());
	}

	// Refreshed before the broadcast so listeners that hold an instance from FindClass see the new
	// values rather than the ones from the previous build.
	for (TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>::TIterator It(ClassInstances); It; ++It)
	{
		// The model's own, not the program's: the generator declares it again when its asset changes.
		if (UE::VerseCodeModel::FModelBuilder::IsClassGenerated(It.Value().Get()))
		{
			continue;
		}

		const bool bWasRemoved = UE::VerseCodeModel::FModelBuilder::IsClassRemoved(It.Value().Get());
		if (!Reader->RefreshClass(It.Value().Get()) && !UE::VerseCodeModel::FModelBuilder::IsClassAdded(It.Value().Get()))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' no longer resolves to a class; dropping its cached instance.", *It.Key());
			It.RemoveCurrent();
		}
		else
		{
			UE_CLOGF(bWasRemoved, LogVerseCodeModel, Log, "'%ls' was flagged removed, but the build still declares it; the removal is put back.", *It.Key());
		}
	}

	Renames->RecordRenamedClasses();

	ModelChangedEvent.Broadcast();
}

bool FVerseCodeModel::IsClassOfAdoptedFile(const FVerseCodeModelClass& Class) const
{
	// An added class, or a generated one, is in no file's text.
	return !AdoptedFiles->IsEmpty()
		&& !UE::VerseCodeModel::FModelBuilder::IsClassAdded(Class)
		&& !UE::VerseCodeModel::FModelBuilder::IsClassGenerated(Class)
		&& AdoptedFiles->Contains(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Class));
}

FString FVerseCodeModel::GetClassSourceFilePath(const FVerseCodeModelClass& Class) const
{
	using namespace UE::VerseCodeModel;

	if (FModelBuilder::IsClassGenerated(Class))
	{
		return FString();
	}

	if (FModelBuilder::IsClassAdded(Class))
	{
		return Reader->GetAddedClassSourceFilePath(Class.GetVersePath());
	}

	// The program first: an adopted text that declares a class the program has in another file does not move it.
	FString FilePath = Reader->GetClassSourceFilePath(Class.GetSourceVersePath());
	if (FilePath.IsEmpty())
	{
		FilePath = AdoptedFiles->FindDeclaringFilePath(Class.GetSourceVersePath());
	}

	return FilePath;
}

void FVerseCodeModel::AdoptFile(const FVerseCodeModel& Other, const FString& FilePath)
{
	using namespace UE::VerseCodeModel;

	check(IsInGameThread());

	const FVerseCodeModelProgramReader& OtherReader = *Other.Reader;

	TArray<UE::Core::FVersePath> DeclaredVersePaths;
	OtherReader.GatherClassVersePathsInFile(FilePath, DeclaredVersePaths);

	// Announced before anything changes, a class only the text declares included: a transaction scope open around the
	// adoption records each class as it was, so that undo puts it back. Gathered first: a listener may have a class held.
	TArray<UE::Core::FVersePath> ReplacedVersePaths = DeclaredVersePaths;
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : ClassInstances)
	{
		const FVerseCodeModelClass& Class = Instance.Value.Get();
		if (!FModelBuilder::IsClassAdded(Class) && !FModelBuilder::IsClassGenerated(Class)
			&& FVerseCodeModelAdoptedFiles::IsSameFile(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Class), FilePath))
		{
			ReplacedVersePaths.AddUnique(Instance.Key);
		}
	}

	TArray<UE::Core::FVersePath> BuiltVersePaths;
	Reader->GatherClassVersePathsInFile(FilePath, BuiltVersePaths);
	Renames->FromProgramVersePaths(BuiltVersePaths);
	for (const UE::Core::FVersePath& VersePath : BuiltVersePaths)
	{
		ReplacedVersePaths.AddUnique(VersePath);
	}

	for (const UE::Core::FVersePath& VersePath : ReplacedVersePaths)
	{
		ClassAboutToChangeEvent.Broadcast(VersePath);
	}

	AdoptedFiles->Add(FilePath);
	for (const UE::Core::FVersePath& VersePath : DeclaredVersePaths)
	{
		AdoptedFiles->AddDeclaredClass(FilePath, VersePath);
	}

	TSet<UE::Core::FVersePath> NotHeld(DeclaredVersePaths);

	int32 RereadNum = 0;
	int32 TypedAwayNum = 0;
	for (TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>::TIterator It(ClassInstances); It; ++It)
	{
		FVerseCodeModelClass& Class = It.Value().Get();
		if (!IsClassOfAdoptedFile(Class) || !FVerseCodeModelAdoptedFiles::IsSameFile(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Class), FilePath))
		{
			continue;
		}

		if (NotHeld.Remove(It.Key()) > 0)
		{
			// Read into the same node, so that handles stay valid; the model's edits go, as after a build of the text.
			OtherReader.RefreshClass(Class);
			++RereadNum;
		}
		else if (!FModelBuilder::IsClassAdded(Class))
		{
			// Typed away: absent from the model's view, as a class RemoveClass took out, until the text declares it again.
			FModelBuilder::SetClassWriteIntent(Class, EVerseCodeModelWriteIntent::Remove);
			++TypedAwayNum;
		}
	}

	// Held from now on, so that FindClass does not extract it from the program, which has it as the file on disk.
	int32 HeldNum = 0;
	for (const UE::Core::FVersePath& VersePath : NotHeld)
	{
		if (FindClassInstance(VersePath) != nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "The adopted text of '%ls' declares '%ls', which the model already holds from elsewhere; that class is kept.", *FilePath, *VersePath);
			continue;
		}

		if (const TSharedPtr<FVerseCodeModelClass> Extracted = OtherReader.ExtractClass(*this, VersePath))
		{
			ClassInstances.Add(VersePath, Extracted.ToSharedRef());
			++HeldNum;
		}
	}

	// What the program declares in the file and the text no longer does is held too, flagged removed, so that neither
	// FindClass nor a query brings it back from the program.
	TArray<UE::Core::FVersePath> ProgramVersePaths;
	Reader->GatherClassVersePathsInFile(FilePath, ProgramVersePaths);
	Renames->FromProgramVersePaths(ProgramVersePaths);
	for (const UE::Core::FVersePath& VersePath : ProgramVersePaths)
	{
		if (DeclaredVersePaths.Contains(VersePath) || FindClassInstance(VersePath) != nullptr)
		{
			continue;
		}

		if (const TSharedPtr<FVerseCodeModelClass> Extracted = Reader->ExtractClass(*this, VersePath))
		{
			FModelBuilder::SetClassWriteIntent(*Extracted, EVerseCodeModelWriteIntent::Remove);
			ClassInstances.Add(VersePath, Extracted.ToSharedRef());
			++TypedAwayNum;
		}
	}

	UE_LOGF(LogVerseCodeModel, Log, "Adopted '%ls' from another model: %d class(es) read again, %d newly held, %d typed away.",
		*FilePath, RereadNum, HeldNum, TypedAwayNum);

	ModelChangedEvent.Broadcast();
}

void FVerseCodeModel::ReleaseAdoptedFile(const FString& FilePath)
{
	using namespace UE::VerseCodeModel;

	check(IsInGameThread());

	if (!AdoptedFiles->Contains(FilePath))
	{
		return;
	}

	TArray<UE::Core::FVersePath> FileVersePaths;
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : ClassInstances)
	{
		if (IsClassOfAdoptedFile(Instance.Value.Get())
			&& FVerseCodeModelAdoptedFiles::IsSameFile(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Instance.Value), FilePath))
		{
			FileVersePaths.Add(Instance.Key);
		}
	}

	AdoptedFiles->Remove(FilePath);

	for (const UE::Core::FVersePath& VersePath : FileVersePaths)
	{
		FVerseCodeModelClass& Class = ClassInstances.FindChecked(VersePath).Get();
		if (!Reader->RefreshClass(Class) && !FModelBuilder::IsClassAdded(Class))
		{
			ClassInstances.Remove(VersePath);
		}
	}

	UE_LOGF(LogVerseCodeModel, Log, "Released the adopted file '%ls': %d class(es) read from the program again.", *FilePath, FileVersePaths.Num());

	++ProgramGeneration;
	ModelChangedEvent.Broadcast();
}

uint32 FVerseCodeModel::GetProgramGeneration() const
{
	return ProgramGeneration;
}

bool FVerseCodeModel::IsProgramAvailable() const
{
	return Reader->IsAvailable();
}

EVerseCodeModelState FVerseCodeModel::GetState() const
{
	return Reader->GetState();
}

const TSharedRef<FVerseCodeModelClass>* FVerseCodeModel::FindClassInstance(const UE::Core::FVersePath& VersePath) const
{
	if (const TSharedRef<FVerseCodeModelClass>* Instance = ClassInstances.Find(VersePath))
	{
		return Instance;
	}

	if (const UE::Core::FVersePath* RenamedVersePath = Renames->FindRenamedClassPath(VersePath))
	{
		return ClassInstances.Find(*RenamedVersePath);
	}

	return nullptr;
}

void FVerseCodeModel::RekeyClassInstance(const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath)
{
	TSharedRef<FVerseCodeModelClass> Class = ClassInstances.FindAndRemoveChecked(OldVersePath);
	UE::VerseCodeModel::FModelBuilder::RenameClass(*Class, NewVersePath);
	ClassInstances.Add(NewVersePath, Class);

	Renames->RekeyClass(Class->GetSourceVersePath(), OldVersePath, NewVersePath);
}

bool FVerseCodeModel::HasClassInstance(const UE::Core::FVersePath& VersePath) const
{
	const TSharedRef<FVerseCodeModelClass>* Instance = FindClassInstance(VersePath);
	return Instance != nullptr && !(*Instance)->IsDeclarationRemoved();
}

bool FVerseCodeModel::IsClassRemoved(const UE::Core::FVersePath& VersePath) const
{
	// Absent as the user will have it after the next save, built or not: the instance stays only so that the save
	// regenerates the file without it and an undo can put it back.
	const TSharedRef<FVerseCodeModelClass>* Instance = FindClassInstance(VersePath);
	return Instance != nullptr && (*Instance)->IsDeclarationRemoved();
}

TWeakPtr<FVerseCodeModelClass> FVerseCodeModel::FindClass(const UE::Core::FVersePath& VersePath) const
{
	check(IsInGameThread());

	if (const TSharedRef<FVerseCodeModelClass>* Existing = FindClassInstance(VersePath))
	{
		// Held only so that the next save leaves it out of its file: gone to every caller unless RestoreRemovedClass
		// brings it back.
		return (*Existing)->IsDeclarationRemoved() ? TWeakPtr<FVerseCodeModelClass>() : TWeakPtr<FVerseCodeModelClass>(*Existing);
	}

	// Only from a program that built, for what the project declares: an instance extracted from a failed build would
	// outlive it, holding whatever the failure left half analyzed. What a digest declares is whole in a failed build
	// too, so the native types a generated class is declared over stay readable while a build is red.
	if (Reader->GetState() == EVerseCodeModelState::LastBuildFailed)
	{
		bool bFromDigest = false;
		Reader->ResolveSnippet(VersePath, bFromDigest);
		if (!bFromDigest)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not extracted while the code model is %ls.", *VersePath, LexToString(Reader->GetState()));
			return nullptr;
		}
	}

	if (!Reader->HasProgram())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not extracted: there is no Verse program to read it from.", *VersePath);
		return nullptr;
	}

	// FindClass is a const lookup that fills the cache; the class it makes still belongs to the whole model.
	TSharedPtr<FVerseCodeModelClass> Extracted = Reader->ExtractClass(const_cast<FVerseCodeModel&>(*this), VersePath);
	if (!Extracted.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' does not resolve to a class.", *VersePath);
		return nullptr;
	}

	++ExtractedSinceModelChangeNum;
	return ClassInstances.Add(VersePath, Extracted.ToSharedRef());
}

TWeakPtr<FVerseCodeModelScope> FVerseCodeModel::FindMemberScope(const UE::Core::FVersePath& MemberVersePath) const
{
	return FindScope(GetVersePathParent(MemberVersePath));
}

TWeakPtr<FVerseCodeModelScope> FVerseCodeModel::FindScope(const UE::Core::FVersePath& ScopeVersePath) const
{
	const EVersePathKind Kind = Query().GetVersePathKind(ScopeVersePath);
	switch (Kind)
	{
	case EVersePathKind::Class:
	case EVersePathKind::Interface:
	case EVersePathKind::Struct:
		return FindClass(ScopeVersePath);

	case EVersePathKind::Module:
		return FindModule(ScopeVersePath);

	// Nothing at the path.
	case EVersePathKind::Unknown:
	// Definitions with no members the model represents.
	case EVersePathKind::Data:
	case EVersePathKind::Enumeration:
	case EVersePathKind::Enumerator:
	case EVersePathKind::Function:
	case EVersePathKind::ModuleAlias:
	case EVersePathKind::TypeAlias:
	case EVersePathKind::TypeVariable:
	case EVersePathKind::Union:
	case EVersePathKind::UnionVariant:
		return nullptr;
	}

	checkf(false, TEXT("EVersePathKind %d is not handled: decide whether it can own members."), static_cast<int32>(Kind));
	return nullptr;
}

TWeakPtr<FVerseCodeModelField> FVerseCodeModel::FindField(const UE::Core::FVersePath& VersePath) const
{
	const TSharedPtr<FVerseCodeModelScope> Owner = FindMemberScope(VersePath).Pin();
	if (!Owner.IsValid())
	{
		return nullptr;
	}

	for (const TSharedRef<FVerseCodeModelField>& Field : Owner->GetMutableFields())
	{
		if (Field->GetVersePath() == VersePath)
		{
			return Field;
		}
	}

	return nullptr;
}

TWeakPtr<FVerseCodeModelFunction> FVerseCodeModel::FindFunction(const UE::Core::FVersePath& VersePath, const FString& Signature) const
{
	const TSharedPtr<FVerseCodeModelScope> Owner = FindMemberScope(VersePath).Pin();
	if (!Owner.IsValid())
	{
		return nullptr;
	}

	TSharedPtr<FVerseCodeModelFunction> Found;
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Owner->GetMutableFunctions())
	{
		if (Function->GetVersePath() != VersePath || !Function->Matches(Function->GetName(), Signature))
		{
			continue;
		}

		if (Found.IsValid())
		{
			UE_LOGF(LogVerseCodeModel, Log, "More than one function is declared at '%ls': a signature picks one.", *VersePath);
			return nullptr;
		}

		Found = Function;
	}

	return Found;
}

TWeakPtr<FVerseCodeModelNode> FVerseCodeModel::FindDefinition(const UE::Core::FVersePath& VersePath) const
{
	const EVersePathKind Kind = Query().GetVersePathKind(VersePath);
	switch (Kind)
	{
	case EVersePathKind::Module:
		return FindModule(VersePath);
	case EVersePathKind::Class:
	case EVersePathKind::Interface:
	case EVersePathKind::Struct:
		return FindClass(VersePath);
	case EVersePathKind::Data:
		return FindField(VersePath);
	case EVersePathKind::Function:
		return FindFunction(VersePath);

	// Nothing at the path.
	case EVersePathKind::Unknown:
	// Definitions the model does not hold as nodes.
	case EVersePathKind::Enumeration:
	case EVersePathKind::Enumerator:
	case EVersePathKind::ModuleAlias:
	case EVersePathKind::TypeAlias:
	case EVersePathKind::TypeVariable:
	case EVersePathKind::Union:
	case EVersePathKind::UnionVariant:
		return nullptr;
	}

	checkf(false, TEXT("EVersePathKind %d is not handled: decide which Find call answers for it."), static_cast<int32>(Kind));
	return nullptr;
}

TWeakPtr<FVerseCodeModelVerseModule> FVerseCodeModel::FindModule(const UE::Core::FVersePath& VersePath) const
{
	check(IsInGameThread());

	// Held only so that the next save leaves it out of its file, as a removed class is.
	if (const TSharedRef<FVerseCodeModelVerseModule>* Existing = ModuleInstances.Find(VersePath))
	{
		return (*Existing)->IsDeclarationRemoved() ? TWeakPtr<FVerseCodeModelVerseModule>() : TWeakPtr<FVerseCodeModelVerseModule>(*Existing);
	}

	if (Reader->GetState() == EVerseCodeModelState::LastBuildFailed)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not read as a module while the code model is %ls.", *VersePath, LexToString(Reader->GetState()));
		return nullptr;
	}

	if (!Reader->HasProgram())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not read as a module: there is no Verse program to read it from.", *VersePath);
		return nullptr;
	}

	TArray<UE::Core::FVersePath> Submodules;
	TArray<UE::Core::FVersePath> Classes;
	bool bEditable = false;
	// Quiet: every class asks for its parent this way, and a nested class's parent is a class.
	if (!Reader->DescribeModule(VersePath, Submodules, Classes, bEditable))
	{
		return nullptr;
	}

	// A const lookup that fills the cache; the node still belongs to the whole model.
	// In the cache before its members are read, so that a member asking for its module finds this node.
	// Deferred alternative: read the members on first ask, if finding a module ever shows up as a cost.
	const TSharedRef<FVerseCodeModelVerseModule> Module = ModuleInstances.Add(VersePath, UE::VerseCodeModel::FModelBuilder::MakeModule(const_cast<FVerseCodeModel&>(*this), VersePath, bEditable));
	if (!Reader->ExtractModuleMembers(Module.Get()))
	{
		UE_LOGF(LogVerseCodeModel, Log, "The members of the module '%ls' could not be read.", *VersePath);
	}

	return Module;
}

FVerseCodeModelResult FVerseCodeModel::CanAddClassAt(const UE::Core::FVersePath& VersePath) const
{
	if (HasClassInstance(VersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AlreadyAClass", "'{0}' is already a class."), VersePath.AsText()));
	}

	// An added class taken out again is superseded by a new add; a built one still has its declaration in source,
	// which only the save takes out.
	if (IsClassRemoved(VersePath) && Program().HasVersePath(VersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("BeingRemoved", "'{0}' is being removed; save it before adding a class there."), VersePath.AsText()));
	}

	if (Reader->GetState() != EVerseCodeModelState::Available)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotAddedWhileUnavailable", "'{0}' is not added while the code model is {1}."), VersePath.AsText(), FText::FromString(LexToString(Reader->GetState()))));
	}

	// The class's file declares no module around it, so its module has to be one already: built, or added with AddModule.
	const UE::Core::FVersePath ParentVersePath = GetVersePathParent(VersePath);
	if (!ParentVersePath.IsValid() || !FindModule(ParentVersePath).IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ClassParentNotModule", "'{0}' is in no module the model has: add the module first."), VersePath.AsText()));
	}

	if (IsNamedAsItsModule(VersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ClassNamedAsModule", "'{0}' has the name of its module, whose own members are written to the file of that name: choose another name."), VersePath.AsText()));
	}

	return FVerseCodeModelResult::Ok();
}

TVerseCodeModelNodeResult<FVerseCodeModelClass> FVerseCodeModel::AddClass(const UE::Core::FVersePath& VersePath)
{
	return AddClassOfKind(VersePath, EVerseCodeModelClassKind::Class);
}

TVerseCodeModelNodeResult<FVerseCodeModelClass> FVerseCodeModel::AddInterface(const UE::Core::FVersePath& VersePath)
{
	return AddClassOfKind(VersePath, EVerseCodeModelClassKind::Interface);
}

TVerseCodeModelNodeResult<FVerseCodeModelClass> FVerseCodeModel::AddStruct(const UE::Core::FVersePath& VersePath)
{
	return AddClassOfKind(VersePath, EVerseCodeModelClassKind::Struct);
}

TVerseCodeModelNodeResult<FVerseCodeModelClass> FVerseCodeModel::AddClassOfKind(const UE::Core::FVersePath& VersePath, EVerseCodeModelClassKind Kind)
{
	check(IsInGameThread());

	if (const FVerseCodeModelResult CanAdd = CanAddClassAt(VersePath); !CanAdd)
	{
		return CanAdd;
	}

	// Announced before it exists: a transaction scope records the class as absent, so undo takes it out again.
	ClassAboutToChangeEvent.Broadcast(VersePath);

	TSharedPtr<FVerseCodeModelClass> Added = Reader->MakeAddedClass(*this, VersePath);
	if (!Added.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ClassNotMade", "'{0}' could not be added: LogVerseCodeModel has the reason."), VersePath.AsText()));
	}

	UE::VerseCodeModel::FModelBuilder::SetClassKind(*Added, Kind);

	const TSharedRef<FVerseCodeModelClass> AddedClass = Added.ToSharedRef();
	ClassInstances.Add(VersePath, AddedClass);
	EventApi.NotifyModelEdited(VersePath);
	return AddedClass;
}

TVerseCodeModelNodeResult<FVerseCodeModelClass> FVerseCodeModel::AddGeneratedClass(const UE::Core::FVersePath& VersePath)
{
	check(IsInGameThread());

	if (!VersePath.IsValid() || !UE::Core::FVersePath::IsValidIdent(*GetVersePathLeaf(VersePath)))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotAClassPathToGenerate", "'{0}' is not a class path to generate a class at."), VersePath.AsText()));
	}

	// The user's class stands: added, edited, or declared by a source file. An unedited class read from the program is
	// the manifest's declaration from the last build, which the generator now declares anew.
	const TSharedRef<FVerseCodeModelClass>* Existing = FindClassInstance(VersePath);
	const bool bIsFileBacked = Reader->IsSourceTextEditable(VersePath);
	const bool bIsUsers = Existing != nullptr
		&& !UE::VerseCodeModel::FModelBuilder::IsClassGenerated(Existing->Get())
		&& (UE::VerseCodeModel::FModelBuilder::IsClassAdded(Existing->Get()) || (!bIsFileBacked && (*Existing)->IsModified()));
	// A file-backed class stands while its file does: once the user's file is removed, the path is the generator's again
	// before a build has caught up.
	// Trap: its edits go with the file, saved or not. A save resets nothing until a build, so a class saved to a file that
	// was then removed still reads as modified, and the next build would read it back from the manifest as nobody's.
	const bool bIsInUsersFile = bIsFileBacked && IFileManager::Get().FileExists(*Reader->GetClassSourceFilePath(VersePath));
	if (bIsUsers || bIsInUsersFile)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AlreadyUsersClass", "'{0}' is already a class of the user's."), VersePath.AsText()));
	}

	const TSharedRef<FVerseCodeModelClass> Class = UE::VerseCodeModel::FModelBuilder::MakeClass(*this, VersePath);
	UE::VerseCodeModel::FModelBuilder::GetMutableAccess(*Class).Reset(EVerseCodeModelAccess::Public, true);
	UE::VerseCodeModel::FModelBuilder::SetClassAuthorship(*Class, EVerseCodeModelClassAuthorship::Generated);
	ClassInstances.Add(VersePath, Class);
	EventApi.NotifyModelEdited(VersePath);
	return Class;
}

FVerseCodeModelResult FVerseCodeModel::RemoveClass(const UE::Core::FVersePath& VersePath)
{
	check(IsInGameThread());

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(VersePath).Pin();
	if (!Class.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoClassToRemove", "No class at '{0}' to remove."), VersePath.AsText()));
	}

	// Generated in memory only: nothing on disk declares it, so forgetting it is the removal.
	if (UE::VerseCodeModel::FModelBuilder::IsClassGenerated(*Class))
	{
		ClassInstances.Remove(VersePath);
		EventApi.NotifyModelEdited(VersePath);
		return FVerseCodeModelResult::Ok();
	}

	// Added, to a file of its own: nothing a write from here could reach, so forgetting it is the removal.
	if (UE::VerseCodeModel::FModelBuilder::IsClassAdded(*Class))
	{
		UE_CLOGF(IFileManager::Get().FileExists(*UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Class)), LogVerseCodeModel, Warning,
			"'%ls' was forgotten, but its file '%ls' stays on disk.", *VersePath, *UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Class));
		ClassInstances.Remove(VersePath);
		EventApi.NotifyModelEdited(VersePath);
		return FVerseCodeModelResult::Ok();
	}

	// Whether the file can be written is the save's question, as it is for every other edit.
	UE::VerseCodeModel::FModelBuilder::SetClassWriteIntent(*Class, EVerseCodeModelWriteIntent::Remove);
	EventApi.NotifyModelEdited(VersePath);
	return FVerseCodeModelResult::Ok();
}

TVerseCodeModelNodeResult<FVerseCodeModelClass> FVerseCodeModel::RestoreRemovedClass(const UE::Core::FVersePath& VersePath)
{
	check(IsInGameThread());

	const TSharedRef<FVerseCodeModelClass>* Instance = FindClassInstance(VersePath);
	if (Instance == nullptr || !(*Instance)->IsDeclarationRemoved())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotBeingRemoved", "'{0}' is not being removed, so there is nothing to restore."), VersePath.AsText()));
	}

	// What it was before RemoveClass: a class the build has is kept, one it does not have is still to be inserted.
	UE::VerseCodeModel::FModelBuilder::SetClassWriteIntent(**Instance,
		Program().HasVersePath(VersePath) ? EVerseCodeModelWriteIntent::Keep : EVerseCodeModelWriteIntent::Insert);
	EventApi.NotifyModelEdited(VersePath);
	return *Instance;
}

bool FVerseCodeModel::IsNamedAsItsModule(const UE::Core::FVersePath& VersePath)
{
	// Case ignored, as the file systems that would give the two one file do.
	const UE::Core::FVersePath ParentVersePath = GetVersePathParent(VersePath);
	return ParentVersePath.IsValid() && GetVersePathLeaf(VersePath).Equals(GetVersePathLeaf(ParentVersePath), ESearchCase::IgnoreCase);
}

FVerseCodeModelResult FVerseCodeModel::CanAddModule(const UE::Core::FVersePath& VersePath) const
{
	if (!VersePath.IsValid() || !UE::Core::FVersePath::IsValidIdent(*GetVersePathLeaf(VersePath)))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotAModulePath", "'{0}' is not a module path to add a module at."), VersePath.AsText()));
	}

	if (Reader->GetState() != EVerseCodeModelState::Available)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleNotAddedWhileUnavailable", "'{0}' is not added while the code model is {1}."), VersePath.AsText(), FText::FromString(LexToString(Reader->GetState()))));
	}

	// A module on its way out still has its declaration in source until its save.
	const TSharedRef<FVerseCodeModelVerseModule>* Held = ModuleInstances.Find(VersePath);
	if (Query().GetVersePathKind(VersePath) != EVersePathKind::Unknown || (Held != nullptr && (*Held)->IsDeclarationRemoved()))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModulePathTaken", "'{0}' is already declared, or is being removed: save it first."), VersePath.AsText()));
	}

	const UE::Core::FVersePath ParentVersePath = GetVersePathParent(VersePath);
	const TSharedPtr<FVerseCodeModelVerseModule> Parent = ParentVersePath.IsValid() ? FindModule(ParentVersePath).Pin() : nullptr;
	if (!Parent.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleParentNotModule", "'{0}' is in no module the model has."), VersePath.AsText()));
	}

	if (!Parent->IsDeclarationAdded() && Reader->IsModuleFromDigest(ParentVersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleParentFromDigest", "'{0}' is declared by a dependency, which takes no module from this project."), ParentVersePath.AsText()));
	}

	if (IsNamedAsItsModule(VersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleNamedAsModule", "'{0}' has the name of its parent module, whose own members are written to the file of that name: choose another name."), VersePath.AsText()));
	}

	FString FilePath;
	if (!ResolveAddedModuleFilePath(VersePath, FilePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleFileNotPlaced", "'{0}' has no file to be declared in: LogVerseCodeModel has the reason."), VersePath.AsText()));
	}

	return FVerseCodeModelResult::Ok();
}

bool FVerseCodeModel::ResolveAddedModuleFilePath(const UE::Core::FVersePath& VersePath, FString& OutFilePath) const
{
	// Placed as a class of the same name would be: in the parent's folder.
	if (!Reader->ResolveAddedClassSourceFilePath(VersePath, OutFilePath))
	{
		return false;
	}

	// A package with no folder, as a local compile's, still has the files its modules are declared in.
	if (OutFilePath.IsEmpty())
	{
		OutFilePath = GetAddedModuleFilePath(VersePath);
		if (OutFilePath.IsEmpty())
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has neither a folder nor a file of its own to place '%ls' beside.", *GetVersePathParent(VersePath), *VersePath);
			return false;
		}
	}
	return true;
}

FString FVerseCodeModel::GetAddedModuleFilePath(const UE::Core::FVersePath& VersePath) const
{
	FString FilePath = Reader->GetAddedClassSourceFilePath(VersePath);
	if (FilePath.IsEmpty())
	{
		const TSharedPtr<FVerseCodeModelVerseModule> Parent = FindModule(GetVersePathParent(VersePath)).Pin();
		const FString ParentFilePath = Parent.IsValid() ? GetModuleNewMemberFilePath(*Parent) : FString();
		if (!ParentFilePath.IsEmpty())
		{
			FilePath = FPaths::Combine(FPaths::GetPath(ParentFilePath), GetVersePathLeaf(VersePath) + TEXT(".verse"));
		}
	}

	return FilePath;
}

FString FVerseCodeModel::GetModuleNewMemberFilePath(const FVerseCodeModelVerseModule& Module) const
{
	if (Module.IsDeclarationAdded())
	{
		return GetAddedModuleFilePath(Module.GetVersePath());
	}

	if (Reader->IsModuleFromDigest(Module.GetVersePath()))
	{
		return FString();
	}

	FString FilePath;
	Reader->ResolveModuleOwnFilePath(Module.GetVersePath(), FilePath);
	return FilePath;
}

FString FVerseCodeModel::GetModuleMemberSourceFilePath(const FVerseCodeModelVerseModule& Module, const FVerseCodeModelMember& Member) const
{
	if (Member.GetOwningScope() != &Module)
	{
		return FString();
	}

	if (UE::VerseCodeModel::FModelBuilder::GetMemberWriteIntent(Member) == EVerseCodeModelWriteIntent::Insert)
	{
		return GetModuleNewMemberFilePath(Module);
	}

	return UE::VerseCodeModel::FExtractor::ExtractModuleMemberSourceFilePath(*Reader, Member);
}

TArray<FString> FVerseCodeModel::GatherModuleRemovedMemberFilePaths(const FVerseCodeModelVerseModule& Module) const
{
	TArray<FString> FilePaths;
	UE::VerseCodeModel::FExtractor::GatherModuleRemovedMemberSourceFilePaths(*Reader, Module, FilePaths);
	return FilePaths;
}

TVerseCodeModelNodeResult<FVerseCodeModelVerseModule> FVerseCodeModel::AddModule(const UE::Core::FVersePath& VersePath)
{
	check(IsInGameThread());

	if (const FVerseCodeModelResult CanAdd = CanAddModule(VersePath); !CanAdd)
	{
		return CanAdd;
	}

	const TSharedRef<FVerseCodeModelVerseModule> Added = UE::VerseCodeModel::FModelBuilder::MakeAddedModule(*this, VersePath);
	return ModuleInstances.Add(VersePath, Added);
}

FVerseCodeModelResult FVerseCodeModel::CanRemoveModuleAt(const UE::Core::FVersePath& VersePath) const
{
	const TSharedPtr<FVerseCodeModelVerseModule> Module = FindModule(VersePath).Pin();
	if (!Module.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoModuleToRemove", "No module at '{0}' to remove."), VersePath.AsText()));
	}

	if (Reader->GetState() != EVerseCodeModelState::Available)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleNotRemovedWhileUnavailable", "'{0}' is not removed while the code model is {1}."), VersePath.AsText(), FText::FromString(LexToString(Reader->GetState()))));
	}

	if (Module->IsDeclarationAdded())
	{
		return FVerseCodeModelResult::Ok();
	}

	if (!GetVersePathParent(VersePath).IsValid() || Reader->IsModuleFromDigest(VersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleNotOurs", "'{0}' is a package's root or a dependency's module, which the project does not remove."), VersePath.AsText()));
	}

	TArray<FString> FilePaths;
	if (!Reader->GatherModuleDeclarationFiles(VersePath, FilePaths))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("FolderModuleNotRemoved", "'{0}' is a folder module: its folder is part of its declaration, and the model does not delete folders."), VersePath.AsText()));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModel::CanRemoveModule(const UE::Core::FVersePath& VersePath) const
{
	if (const FVerseCodeModelResult CanRemove = CanRemoveModuleAt(VersePath); !CanRemove)
	{
		return CanRemove;
	}

	const TSharedPtr<FVerseCodeModelVerseModule> Module = FindModule(VersePath).Pin();
	TArray<FString> Declared;
	for (const UE::Core::FVersePath& Submodule : Module->GetSubmoduleVersePaths())
	{
		Declared.Add(GetVersePathLeaf(Submodule));
	}
	for (const UE::Core::FVersePath& Class : Module->GetClassVersePaths())
	{
		Declared.Add(GetVersePathLeaf(Class));
	}
	for (const TSharedRef<const FVerseCodeModelField>& Field : Module->GetFields())
	{
		Declared.Add(Field->GetName().ToString());
	}
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module->GetFunctions())
	{
		Declared.Add(Function->GetName().ToString());
	}

	if (!Declared.IsEmpty())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleNotEmpty", "'{0}' still declares {1}: remove those first, or remove it with everything in it."), VersePath.AsText(), FText::FromString(FString::Join(Declared, TEXT(", ")))));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModel::RemoveModule(const UE::Core::FVersePath& VersePath)
{
	check(IsInGameThread());

	if (const FVerseCodeModelResult CanRemove = CanRemoveModule(VersePath); !CanRemove)
	{
		return CanRemove;
	}

	const TSharedRef<FVerseCodeModelVerseModule>& Module = ModuleInstances.FindChecked(VersePath);

	// Made in memory only: nothing on disk declares it, so forgetting it is the removal.
	if (Module->IsDeclarationAdded())
	{
		ModuleInstances.Remove(VersePath);
		return FVerseCodeModelResult::Ok();
	}

	// Whether the files can be written is the save's question, as for a class.
	UE::VerseCodeModel::FModelBuilder::SetModuleWriteIntent(Module.Get(), EVerseCodeModelWriteIntent::Remove);
	UE_LOGF(LogVerseCodeModel, Log, "'%ls' is taken out; the `using` lines that name it are left to the next build to report.", *VersePath);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModel::RemoveModuleCascading(const UE::Core::FVersePath& VersePath)
{
	check(IsInGameThread());

	if (const FVerseCodeModelResult CanRemove = CanRemoveModuleAt(VersePath); !CanRemove)
	{
		return CanRemove;
	}

	// Held while its contents go: a class's removal may evict nothing, but the node is what the last step flags.
	const TSharedPtr<FVerseCodeModelVerseModule> Module = FindModule(VersePath).Pin();

	// Every submodule is checked before anything changes, so that a refusal deep down leaves the model as it was.
	TArray<UE::Core::FVersePath> Pending = Module->GetSubmoduleVersePaths();
	for (int32 Index = 0; Index < Pending.Num(); ++Index)
	{
		if (const FVerseCodeModelResult CanRemoveSubmodule = CanRemoveModuleAt(Pending[Index]); !CanRemoveSubmodule)
		{
			return CanRemoveSubmodule;
		}
		Pending.Append(FindModule(Pending[Index]).Pin()->GetSubmoduleVersePaths());
	}

	for (const UE::Core::FVersePath& Submodule : Module->GetSubmoduleVersePaths())
	{
		if (const FVerseCodeModelResult Removed = RemoveModuleCascading(Submodule); !Removed)
		{
			return Removed;
		}
	}

	for (const UE::Core::FVersePath& Class : Module->GetClassVersePaths())
	{
		if (const FVerseCodeModelResult Removed = RemoveClass(Class); !Removed)
		{
			return Removed;
		}
	}

	while (!Module->GetMutableFields().IsEmpty())
	{
		if (const FVerseCodeModelResult Removed = Module->RemoveField(Module->GetMutableFields().Last()->GetName()); !Removed)
		{
			return Removed;
		}
	}

	while (!Module->GetMutableFunctions().IsEmpty())
	{
		if (const FVerseCodeModelResult Removed = Module->RemoveFunction(*Module->GetMutableFunctions().Last()); !Removed)
		{
			return Removed;
		}
	}

	return RemoveModule(VersePath);
}

TVerseCodeModelNodeResult<FVerseCodeModelVerseModule> FVerseCodeModel::RestoreRemovedModule(const UE::Core::FVersePath& VersePath)
{
	check(IsInGameThread());

	const TSharedRef<FVerseCodeModelVerseModule>* Module = ModuleInstances.Find(VersePath);
	if (Module == nullptr || !(*Module)->IsDeclarationRemoved())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ModuleNotBeingRemoved", "'{0}' is not being removed, so there is nothing to restore."), VersePath.AsText()));
	}

	UE::VerseCodeModel::FModelBuilder::SetModuleWriteIntent(Module->Get(), EVerseCodeModelWriteIntent::Keep);
	return *Module;
}

UE::Core::FVersePath FVerseCodeModel::RenameClass(const UE::Core::FVersePath& VersePath, FName NewName)
{
	using UE::VerseCodeModel::FModelBuilder;

	check(IsInGameThread());

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(VersePath).Pin();
	if (!Class.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "No class at '%ls' to rename.", *VersePath);
		return UE::Core::FVersePath();
	}

	const UE::Core::FVersePath OldVersePath = Class->GetVersePath();
	const FString NewNameText = NewName.ToString();
	if (NewNameText.Equals(GetVersePathLeaf(OldVersePath), ESearchCase::CaseSensitive))
	{
		return OldVersePath;
	}

	if (!UE::Core::FVersePath::IsValidIdent(*NewNameText))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not a Verse identifier.", *NewNameText);
		return UE::Core::FVersePath();
	}

	if (FModelBuilder::IsClassGenerated(*Class))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is generated from an asset, which names it.", *OldVersePath);
		return UE::Core::FVersePath();
	}

	// The classes spelling the name are found in the compiled program, which a failed build may be missing some of.
	if (Reader->GetState() != EVerseCodeModelState::Available)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not renamed while the code model is %ls.", *OldVersePath, LexToString(Reader->GetState()));
		return UE::Core::FVersePath();
	}

	const UE::Core::FVersePath NewVersePath = MakeChildVersePath(GetVersePathParent(OldVersePath), NewName);
	if (!NewVersePath.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no module to rename '%ls' in.", *OldVersePath, *NewNameText);
		return UE::Core::FVersePath();
	}

	// Free despite the program declaring it: the class's own compiled name, and a name another class was renamed away
	// from, so that two classes may swap names before a build.
	const bool bIsOwnSourceVersePath = Class->GetSourceVersePath() == NewVersePath;
	const bool bIsProgramNameTaken = !bIsOwnSourceVersePath && Renames->FindRenamedClassPath(NewVersePath) == nullptr && Reader->ResolveDefinition(NewVersePath) != nullptr;
	if (ClassInstances.Contains(NewVersePath) || bIsProgramNameTaken)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' already declares '%ls'.", *GetVersePathParent(OldVersePath), *NewNameText);
		return UE::Core::FVersePath();
	}

	if (IsNamedAsItsModule(NewVersePath))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is the name of the module of '%ls', whose own members are written to the file of that name.", *NewNameText, *OldVersePath);
		return UE::Core::FVersePath();
	}

	// The file of a class no build has seen follows its name. One a save has written would stay behind under the old
	// name and still declare the class, and a file already at the new name would be written over.
	if (FModelBuilder::IsClassAdded(*Class))
	{
		if (FPaths::FileExists(GetClassSourceFilePath(*Class)))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' was saved and no build has seen it: it is renamed after a build.", *OldVersePath);
			return UE::Core::FVersePath();
		}

		FString NewFilePath;
		if (!Reader->ResolveAddedClassSourceFilePath(NewVersePath, NewFilePath))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not renamed to '%ls', which has no new file to be written to: '%ls'.", *OldVersePath, *NewNameText, *NewFilePath);
			return UE::Core::FVersePath();
		}
	}

	return Renames->RenameClass(*Class, NewVersePath);
}

/**
 * An archetype of Class declared as DeclaredType: copies of the class's own declared defaults, then each inherited member as an
 * unknown default the archetype does not write, which AddMemberInitializer gives a value. The population extraction rebuilds an
 * archetype's members from.
 *
 * @param TypeArguments				What a parametric Class is instantiated with.
 * @param MakeInstantiatedMember	The value of an own member whose declared type, given, names a type parameter; null for
 *									any other member, which then copies the class's default.
 */
static TSharedRef<FVerseCodeModelArchetypeValue> MakeClassArchetype(
	const FVerseCodeModelClass& Class,
	FVerseCodeModelType DeclaredType,
	TArray<FVerseCodeModelType> TypeArguments,
	TFunctionRef<TSharedPtr<FVerseCodeModelValue>(const FVerseCodeModelType&)> MakeInstantiatedMember)
{
	TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> Members;
	const TArray<TSharedRef<const FVerseCodeModelField>> Fields = Class.GetFields();
	Members.Reserve(Fields.Num());
	bool bHoldsUnsetMember = false;
	for (const TSharedRef<const FVerseCodeModelField>& Field : Fields)
	{
		// An override no build has seen is listed as the class's own too: a build of its save lists it so.
		const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
		if (!Value.IsValid() || Field->IsDeclarationRemoved())
		{
			continue;
		}

		const bool bIsRequired = Field->GetInitializer() == EVerseCodeModelFieldInitializer::Missing;
		if (const TSharedPtr<FVerseCodeModelValue> Instantiated = MakeInstantiatedMember(Field->GetType()))
		{
			bHoldsUnsetMember |= bIsRequired && Instantiated->IsA<FVerseCodeModelUnsupportedValue>();
			Members.Emplace(Field->GetName(), Instantiated.ToSharedRef());
			continue;
		}

		// A copy, so that editing the new field cannot disturb the class it was made from.
		bHoldsUnsetMember |= bIsRequired && Value->IsA<FVerseCodeModelUnsupportedValue>();
		Members.Emplace(Field->GetName(), FVerseCodeModelDefaultValue(Value.ToSharedRef()).MakeInstance());
	}

	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields(EVerseCodeModelFieldFilter::Inherited))
	{
		// As extraction lists them: not a private or protected member, which no archetype written outside the class can set.
		const EVerseCodeModelAccess AccessLevel = Field->GetAccess().GetLevel();
		const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
		const FName Name = Field->GetName();
		if (!Value.IsValid() || AccessLevel == EVerseCodeModelAccess::Private || AccessLevel == EVerseCodeModelAccess::Protected || Members.ContainsByPredicate([Name](const TPair<FName, TSharedRef<FVerseCodeModelValue>>& Member) { return Member.Key.IsEqual(Name, ENameCase::CaseSensitive); }))
		{
			continue;
		}

		Members.Emplace(Name, FVerseCodeModelValue::Make<FVerseCodeModelUnknownDefaultValue>(
			FVerseCodeModelDefaultValue(FVerseCodeModelDefaultValue(Value.ToSharedRef()).MakeInstance()), Value->GetDeclaredType()));
	}

	// A parametric class with a required member of a type parameter cannot be instantiated as it is declared, having no
	// value for the member. Its instantiation can, where every such member is a value of what the arguments make of it.
	bool bCanInstantiate = Class.CanInstantiate();
	if (!bCanInstantiate && !TypeArguments.IsEmpty())
	{
		bCanInstantiate = Class.GetClassKind() != EVerseCodeModelClassKind::Interface
			&& !Class.HasSpecifier(EVerseCodeModelClassSpecifier::Abstract)
			&& !bHoldsUnsetMember
			&& !Class.GetFields(EVerseCodeModelFieldFilter::Inherited).ContainsByPredicate([](const TSharedRef<const FVerseCodeModelField>& Field) { return Field->GetInitializer() == EVerseCodeModelFieldInitializer::Missing; });
	}

	const TSharedRef<FVerseCodeModelArchetypeValue> Archetype = FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
		Class.GetVersePath(), MoveTemp(TypeArguments), MoveTemp(Members), MoveTemp(DeclaredType), bCanInstantiate);
	for (const EVerseCodeModelFieldFilter Filter : { EVerseCodeModelFieldFilter::Own, EVerseCodeModelFieldFilter::Inherited })
	{
		for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields(Filter))
		{
			if (Field->GetInitializer() == EVerseCodeModelFieldInitializer::Missing)
			{
				UE::VerseCodeModel::FModelBuilder::SetArchetypeMemberRequired(*Archetype, Field->GetName());
			}
		}
	}

	return Archetype;
}

/** An archetype of a Class that takes no type arguments, declared as DeclaredType: every own member copies the class's default. */
static TSharedRef<FVerseCodeModelArchetypeValue> MakeClassArchetype(const FVerseCodeModelClass& Class, FVerseCodeModelType DeclaredType)
{
	return MakeClassArchetype(Class, MoveTemp(DeclaredType), TArray<FVerseCodeModelType>(), [](const FVerseCodeModelType&) { return TSharedPtr<FVerseCodeModelValue>(); });
}

TSharedPtr<FVerseCodeModelValue> FVerseCodeModel::MakeValueForClass(const UE::Core::FVersePath& VersePath, const UE::Core::FVersePath& DeclaredTypeVersePath) const
{
	// Before the class is looked at: its members are the compiler's, and an archetype of them is not how a message is written.
	if (FVerseCodeModelType::Named(VersePath) == FVerseCodeModelType::Message() && !DeclaredTypeVersePath.IsValid())
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(), FVerseCodeModelType::Message());
	}

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(VersePath).Pin();
	if (!Class.IsValid())
	{
		return nullptr;
	}

	if (!Class->CanInstantiate())
	{
		UE_LOGF(LogVerseCodeModel, Log,
			"'%ls' cannot be instantiated, so it cannot be a member's type.", *VersePath);
		return nullptr;
	}

	if (DeclaredTypeVersePath.IsValid() && !Class->IsSubtypeOf(DeclaredTypeVersePath))
	{
		UE_LOGF(LogVerseCodeModel, Log,
			"'%ls' does not inherit '%ls', so it cannot be declared as one.", *VersePath, *DeclaredTypeVersePath);
		return nullptr;
	}

	return MakeClassArchetype(*Class, FVerseCodeModelType::Named(DeclaredTypeVersePath.IsValid() ? DeclaredTypeVersePath : Class->GetVersePath()));
}

namespace UE::VerseCodeModel::Private
{

struct FUnauthoredExpansion
{
	/** The type parameters of the parametric class at a model path, as its members' declared types spell them. */
	TFunctionRef<TArray<FVerseCodeModelType>(const UE::Core::FVersePath&)> GetTypeParameters;

	/** The parametric instantiations being made, outermost first: one met again inside itself is made with no member. */
	TArray<FVerseCodeModelType> Instantiations;
};

static TSharedPtr<FVerseCodeModelValue> MakeUnauthoredValueRecursive(const FVerseCodeModel& CodeModel, const FVerseCodeModelType& Type, FUnauthoredExpansion& Expansion)
{
	if (!Type.IsValid())
	{
		return nullptr;
	}

	// The terminal's value first, then each former wraps it from the inside out: an array of what was built, an unset
	// option of it, or a reference to a class for a subtype.
	TSharedPtr<FVerseCodeModelValue> Value;
	switch (Type.GetTerminalKind())
	{
	case EVerseCodeModelTypeKind::Logic:
		Value = FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(false);
		break;

	case EVerseCodeModelTypeKind::Int:
		Value = FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(static_cast<int64>(0));
		break;

	case EVerseCodeModelTypeKind::Float:
		Value = FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.0);
		break;

	case EVerseCodeModelTypeKind::Rational:
		Value = FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational());
		break;

	case EVerseCodeModelTypeKind::String:
		Value = FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString());
		break;

	case EVerseCodeModelTypeKind::Char8:
		Value = FVerseCodeModelValue::Make<FVerseCodeModelChar8Value>(static_cast<uint8>(0));
		break;

	case EVerseCodeModelTypeKind::Char32:
		Value = FVerseCodeModelValue::Make<FVerseCodeModelChar32Value>(static_cast<uint32>(0));
		break;

	case EVerseCodeModelTypeKind::Map:
	{
		// Empty, with what a new entry starts as; as extraction reads one, no value when the key or the value has none.
		const FVerseCodeModelType MapType = FVerseCodeModelType::Map(Type.GetKeyType(), Type.GetValueType());
		const TSharedPtr<FVerseCodeModelValue> Key = MakeUnauthoredValueRecursive(CodeModel, Type.GetKeyType(), Expansion);
		const TSharedPtr<FVerseCodeModelValue> MapValue = MakeUnauthoredValueRecursive(CodeModel, Type.GetValueType(), Expansion);
		if (!Key.IsValid() || !MapValue.IsValid() || Key->IsA<FVerseCodeModelUnsupportedValue>() || MapValue->IsA<FVerseCodeModelUnsupportedValue>())
		{
			Value = FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(TEXT("unset member"), MapType);
		}
		else
		{
			const TSharedRef<FVerseCodeModelTupleValue> DefaultEntry = FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(
				TArray<TSharedRef<FVerseCodeModelValue>>{ Key.ToSharedRef(), MapValue.ToSharedRef() },
				FVerseCodeModelType::Tuple({ Type.GetKeyType(), Type.GetValueType() }));
			Value = FVerseCodeModelValue::Make<FVerseCodeModelMapValue>(
				TArray<TSharedRef<FVerseCodeModelTupleValue>>(), FVerseCodeModelDefaultValue(DefaultEntry), MapType);
		}
		break;
	}
	case EVerseCodeModelTypeKind::Tuple:
	{
		// As extraction reads one: no value for a tuple of one element, which nothing spells, nor for one of an element
		// the model has no value for.
		const TConstArrayView<FVerseCodeModelType> ElementTypes = Type.GetElementTypes();
		const FVerseCodeModelType TupleType = FVerseCodeModelType::Tuple(TArray<FVerseCodeModelType>(ElementTypes));
		TArray<TSharedRef<FVerseCodeModelValue>> Elements;
		for (const FVerseCodeModelType& ElementType : ElementTypes)
		{
			const TSharedPtr<FVerseCodeModelValue> Element = MakeUnauthoredValueRecursive(CodeModel, ElementType, Expansion);
			if (!Element.IsValid() || Element->IsA<FVerseCodeModelUnsupportedValue>())
			{
				break;
			}
			Elements.Add(Element.ToSharedRef());
		}

		if (ElementTypes.Num() == 1 || Elements.Num() != ElementTypes.Num())
		{
			Value = FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(TEXT("unset member"), TupleType);
		}
		else
		{
			Value = FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(MoveTemp(Elements), TupleType);
		}
		break;
	}

	case EVerseCodeModelTypeKind::Named:
	{
		const TConstArrayView<FVerseCodeModelType> TypeArguments = Type.GetTypeArguments();
		const FVerseCodeModelType Named = FVerseCodeModelType::Named(Type.GetVersePath(), TArray<FVerseCodeModelType>(TypeArguments));
		if (const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(Type.GetVersePath()).Pin();
			Class.IsValid() && Class->GetClassKind() != EVerseCodeModelClassKind::Interface)
		{
			if (TypeArguments.IsEmpty())
			{
				Value = MakeClassArchetype(*Class, Named);
			}
			else if (Expansion.Instantiations.Contains(Named))
			{
				Value = FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
					Class->GetVersePath(), TArray<FVerseCodeModelType>(TypeArguments), TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>>(), Named, /*bInCanInstantiate*/ false);
			}
			else
			{
				// The class's own members are declared with its type parameters, which no archetype can hold a value of: a
				// member naming one is made anew as the type these arguments make of it.
				const TArray<FVerseCodeModelType> TypeParameters = Expansion.GetTypeParameters(Type.GetVersePath());
				Expansion.Instantiations.Push(Named);
				Value = MakeClassArchetype(*Class, Named, TArray<FVerseCodeModelType>(TypeArguments),
					[&CodeModel, &TypeParameters, &TypeArguments, &Expansion](const FVerseCodeModelType& MemberType) -> TSharedPtr<FVerseCodeModelValue>
					{
						const FVerseCodeModelType Instantiated = FModelBuilder::SubstituteTypeParameters(MemberType, TypeParameters, TypeArguments);
						return Instantiated != MemberType ? MakeUnauthoredValueRecursive(CodeModel, Instantiated, Expansion) : nullptr;
					});
				Expansion.Instantiations.Pop();
			}
		}
		else if (CodeModel.Query().GetVersePathKind(Type.GetVersePath()) == EVersePathKind::Enumeration)
		{
			// A reference to nothing yet: an enumerator has to be picked, as a class's default is instantiated.
			Value = FVerseCodeModelValue::Make<FVerseCodeModelReferenceValue>(UE::Core::FVersePath(), Named);
		}
		else
		{
			// An interface, an alias of something the model has no value for: as extraction reads one.
			Value = FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(TEXT("unset member"), Named);
		}
		break;
	}

	case EVerseCodeModelTypeKind::Unsupported:
	// Formers, which GetTerminalKind never returns: the loop below applies them.
	case EVerseCodeModelTypeKind::Array:
	case EVerseCodeModelTypeKind::Option:
	case EVerseCodeModelTypeKind::Subtype:
		Value = FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(TEXT("unset member"), FVerseCodeModelType::Unsupported(Type.GetText()));
		break;
	}

	if (!Value.IsValid())
	{
		checkf(false, TEXT("EVerseCodeModelTypeKind %d is not handled: decide what an unauthored value of it is."), static_cast<int32>(Type.GetTerminalKind()));
		return nullptr;
	}

	const TConstArrayView<EVerseCodeModelTypeFormer> Formers = Type.GetFormers();
	for (int32 Index = Formers.Num() - 1; Index >= 0; --Index)
	{
		switch (Formers[Index])
		{
		case EVerseCodeModelTypeFormer::Array:
			Value = FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
				TArray<TSharedRef<FVerseCodeModelValue>>(), FVerseCodeModelDefaultValue(Value.ToSharedRef()));
			continue;

		// Unset, as `false` is the only option no value has to be picked for. An option of what the model has no value
		// for is no value either, as extraction reads one.
		case EVerseCodeModelTypeFormer::Option:
			if (Value->IsA<FVerseCodeModelUnsupportedValue>())
			{
				Value = FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(TEXT("unset member"), FVerseCodeModelType::OptionOf(Value->GetDeclaredType()));
			}
			else
			{
				Value = FVerseCodeModelValue::Make<FVerseCodeModelOptionValue>(TSharedPtr<FVerseCodeModelValue>(), FVerseCodeModelDefaultValue(Value.ToSharedRef()));
			}
			continue;

		// What was built under the bound is the class's own default, which a subtype does not hold: it names a class.
		case EVerseCodeModelTypeFormer::Subtype:
			Value = FVerseCodeModelValue::Make<FVerseCodeModelReferenceValue>(
				UE::Core::FVersePath(), FVerseCodeModelType::SubtypeOf(Value->GetDeclaredType(), Type.GetSubtypeConstraint()));
			continue;
		}

		checkf(false, TEXT("EVerseCodeModelTypeFormer %d is not handled: decide what an unauthored value of it is."), static_cast<int32>(Formers[Index]));
		return nullptr;
	}

	return Value;
}

} // namespace UE::VerseCodeModel::Private

TSharedPtr<FVerseCodeModelValue> FVerseCodeModel::MakeUnauthoredValue(const FVerseCodeModelType& Type) const
{
	const auto GetTypeParameters = [this](const UE::Core::FVersePath& ClassVersePath)
	{
		return Reader->ExtractTypeParameters(Renames->ToProgramVersePath(ClassVersePath));
	};
	UE::VerseCodeModel::Private::FUnauthoredExpansion Expansion{ GetTypeParameters };
	return UE::VerseCodeModel::Private::MakeUnauthoredValueRecursive(*this, Type, Expansion);
}

void FVerseCodeModel::GatherSharedFileCompanions(const FVerseCodeModelClass& Class, TArray<const FVerseCodeModelClass*>& OutCompanions) const
{
	// An added class is in a file of its own, which it shares with nothing, whichever side of the save it is on.
	if (UE::VerseCodeModel::FModelBuilder::IsClassAdded(Class) || UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Class).IsEmpty())
	{
		return;
	}

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : ClassInstances)
	{
		const FVerseCodeModelClass& Candidate = Instance.Value.Get();
		if (&Candidate == &Class
			|| UE::VerseCodeModel::FModelBuilder::IsClassAdded(Candidate)
			|| !Candidate.IsModified()
			|| !FPaths::IsSamePath(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Candidate), UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Class)))
		{
			continue;
		}

		OutCompanions.Add(&Candidate);
	}
}

void FVerseCodeModel::GatherModuleModifiedFiles(const FVerseCodeModelVerseModule& Module, TArray<FString>& OutFilePaths) const
{
	// An added module is written whole into its file of its own; a removed one comes out of every file declaring it.
	if (Module.IsDeclarationAdded())
	{
		OutFilePaths.AddUnique(UE::VerseCodeModel::FModelBuilder::GetModuleNewMemberFilePath(Module));
		return;
	}

	if (Module.IsDeclarationRemoved())
	{
		Reader->GatherModuleDeclarationFiles(Module.GetVersePath(), OutFilePaths);
	}

	const auto AddFileOf = [&OutFilePaths](const FVerseCodeModelMember& Member)
	{
		const FString FilePath = UE::VerseCodeModel::FModelBuilder::GetMemberSourceFilePath(Member);
		if (Member.IsModified() && !FilePath.IsEmpty()
			&& !OutFilePaths.ContainsByPredicate([&FilePath](const FString& Listed) { return FPaths::IsSamePath(Listed, FilePath); }))
		{
			OutFilePaths.Add(FilePath);
		}
	};

	for (const TSharedRef<const FVerseCodeModelField>& Field : Module.GetFields())
	{
		AddFileOf(*Field);
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module.GetFunctions())
	{
		AddFileOf(*Function);
	}

	// A member taken out has left the lists, and its file still declares it until a save.
	for (const FString& FilePath : UE::VerseCodeModel::FModelBuilder::GetModuleRemovedMemberFilePaths(Module))
	{
		if (!FilePath.IsEmpty() && !OutFilePaths.ContainsByPredicate([&FilePath](const FString& Listed) { return FPaths::IsSamePath(Listed, FilePath); }))
		{
			OutFilePaths.Add(FilePath);
		}
	}
}

void FVerseCodeModel::GatherFileModuleCompanions(const FString& FilePath, TArray<const FVerseCodeModelVerseModule*>& OutModules) const
{
	if (FilePath.IsEmpty())
	{
		return;
	}

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>& Instance : ModuleInstances)
	{
		TArray<FString> FilePaths;
		GatherModuleModifiedFiles(Instance.Value.Get(), FilePaths);
		if (FilePaths.ContainsByPredicate([&FilePath](const FString& ModuleFilePath) { return FPaths::IsSamePath(ModuleFilePath, FilePath); }))
		{
			OutModules.Add(&Instance.Value.Get());
		}
	}
}

void FVerseCodeModel::GatherNamedAddedMemberFiles(const FVerseCodeModelClass& Class, TArray<FString>& OutFilePaths) const
{
	TMap<UE::Core::FVersePath, FString> AddedMemberFilePaths;
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>& Instance : ModuleInstances)
	{
		const FVerseCodeModelVerseModule& Module = Instance.Value.Get();
		for (const TSharedRef<const FVerseCodeModelField>& Field : Module.GetFields())
		{
			if (UE::VerseCodeModel::FModelBuilder::GetMemberWriteIntent(*Field) == EVerseCodeModelWriteIntent::Insert)
			{
				AddedMemberFilePaths.Add(Field->GetVersePath(), UE::VerseCodeModel::FModelBuilder::GetMemberSourceFilePath(*Field));
			}
		}

		for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module.GetFunctions())
		{
			if (UE::VerseCodeModel::FModelBuilder::GetMemberWriteIntent(*Function) == EVerseCodeModelWriteIntent::Insert)
			{
				AddedMemberFilePaths.Add(Function->GetVersePath(), UE::VerseCodeModel::FModelBuilder::GetMemberSourceFilePath(*Function));
			}
		}
	}

	// Choice: the added members first. Most saves find none, and the walk below visits every value the class holds.
	if (AddedMemberFilePaths.IsEmpty())
	{
		return;
	}

	Class.Visit([&AddedMemberFilePaths, &OutFilePaths](const FVerseCodeModelNode& Node)
	{
		if (const FVerseCodeModelExpressionValue* Expression = CastNode<FVerseCodeModelExpressionValue>(&Node))
		{
			const FString* FilePath = AddedMemberFilePaths.Find(Expression->GetNamedDefinitionVersePath());
			if (FilePath != nullptr && !FilePath->IsEmpty()
				&& !OutFilePaths.ContainsByPredicate([FilePath](const FString& Listed) { return FPaths::IsSamePath(Listed, *FilePath); }))
			{
				OutFilePaths.Add(*FilePath);
			}
		}
		return EVerseCodeModelVisit::Continue;
	});
}

bool FVerseCodeModel::SaveModuleMemberFile(const FString& FilePath, const UE::Core::FVersePath& ForVersePath, TArray<UE::Core::FVersePath>& OutWrittenClasses, TArray<UE::Core::FVersePath>& OutWrittenModules) const
{
	using UE::VerseCodeModel::FModelBuilder;

	if (AdoptedFiles->Contains(FilePath))
	{
		UE_LOGF(LogVerseCodeModel, Warning, "'%ls' is not written for '%ls': the file is adopted, and its text is whoever adopted it's.", *FilePath, *ForVersePath);
		return false;
	}

	TArray<const FVerseCodeModelClass*> Classes;
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Class : ClassInstances)
	{
		if (Class.Value->IsModified() && !FModelBuilder::IsClassAdded(Class.Value.Get()) && !FModelBuilder::IsClassGenerated(Class.Value.Get())
			&& FPaths::IsSamePath(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Class.Value), FilePath))
		{
			Classes.Add(&Class.Value.Get());
		}
	}

	TArray<const FVerseCodeModelVerseModule*> Modules;
	GatherFileModuleCompanions(FilePath, Modules);
	if (!Reader->SaveFile(FilePath, Classes, Modules))
	{
		return false;
	}

	for (const FVerseCodeModelClass* Class : Classes)
	{
		OutWrittenClasses.AddUnique(Class->GetVersePath());
	}
	for (const FVerseCodeModelVerseModule* Module : Modules)
	{
		OutWrittenModules.AddUnique(Module->GetVersePath());
	}
	return true;
}

bool FVerseCodeModel::Save(const UE::Core::FVersePath& VersePath) const
{
	check(IsInGameThread());

	if (FindClassInstance(VersePath) != nullptr)
	{
		return SaveClass(VersePath);
	}

	if (ModuleInstances.Contains(VersePath))
	{
		return SaveModule(VersePath);
	}

	UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not saved: the code model holds no class and no module there.", *VersePath);
	return false;
}

bool FVerseCodeModel::SaveModule(const UE::Core::FVersePath& VersePath) const
{
	using UE::VerseCodeModel::FModelBuilder;

	check(IsInGameThread());

	const TSharedRef<FVerseCodeModelVerseModule>* Instance = ModuleInstances.Find(VersePath);
	if (Instance == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "No module held at '%ls'.", *VersePath);
		return false;
	}

	// The writer reprints the last compiled syntax tree, which a failed build may have left without these members.
	if (Reader->GetState() != EVerseCodeModelState::Available)
	{
		UE_LOGF(LogVerseCodeModel, Warning, "'%ls' is not saved while the code model is %ls.", *VersePath, LexToString(Reader->GetState()));
		return false;
	}

	// A module no build has seen is written whole to a file of its own, which nothing else declares into yet.
	if ((*Instance)->IsDeclarationAdded())
	{
		const FString FilePath = UE::VerseCodeModel::FModelBuilder::GetModuleNewMemberFilePath(Instance->Get());
		FString SourceText;
		if (FilePath.IsEmpty() || FPaths::FileExists(FilePath))
		{
			UE_LOGF(LogVerseCodeModel, Warning, "'%ls' has no new file to be written to: '%ls'.", *VersePath, *FilePath);
			return false;
		}

		// The folder that holds this module's file makes a module of the parent's name without the access the parent
		// was added with: a parent no build has seen goes out first, unless an earlier save wrote it.
		const UE::Core::FVersePath ParentVersePath = GetVersePathParent(VersePath);
		const TSharedRef<FVerseCodeModelVerseModule>* Parent = ModuleInstances.Find(ParentVersePath);
		if (Parent != nullptr && (*Parent)->IsDeclarationAdded() && !FPaths::FileExists(GetModuleNewMemberFilePath(Parent->Get())) && !SaveModule(ParentVersePath))
		{
			UE_LOGF(LogVerseCodeModel, Warning, "'%ls' is not saved: its parent module, which no build has seen, could not be written first.", *VersePath);
			return false;
		}

		if (!Reader->RegenerateAddedModuleSourceText(Instance->Get(), SourceText) || !Reader->GetCompiler().SaveSourceText(FilePath, SourceText))
		{
			return false;
		}

		ModuleSavedEvent.Broadcast(VersePath);
		return true;
	}

	TArray<FString> FilePaths;
	GatherModuleModifiedFiles(Instance->Get(), FilePaths);

	bool bAllSaved = true;
	TArray<UE::Core::FVersePath> WrittenClasses;
	TArray<UE::Core::FVersePath> WrittenModules;
	for (const FString& FilePath : FilePaths)
	{
		if (!SaveModuleMemberFile(FilePath, VersePath, WrittenClasses, WrittenModules))
		{
			bAllSaved = false;
		}
	}

	Renames->RecordRenamesSaved(WrittenClasses);
	for (const UE::Core::FVersePath& Written : WrittenClasses)
	{
		ClassSavedEvent.Broadcast(Written);
	}
	for (const UE::Core::FVersePath& Written : WrittenModules)
	{
		ModuleSavedEvent.Broadcast(Written);
	}

	// The classes a removal took out with the module go too, whichever file of their own they are in.
	TSet<UE::Core::FVersePath> Unsaved;
	if ((*Instance)->IsDeclarationRemoved())
	{
		TArray<UE::Core::FVersePath> RemovedClasses;
		for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Class : ClassInstances)
		{
			if (Class.Value->IsDeclarationRemoved() && VersePath.IsBaseOf(Class.Key) && !WrittenClasses.Contains(Class.Key))
			{
				RemovedClasses.Add(Class.Key);
			}
		}
		for (const UE::Core::FVersePath& RemovedClass : RemovedClasses)
		{
			if (!WrittenClasses.Contains(RemovedClass) && !SaveClassWithCompanions(RemovedClass, WrittenClasses))
			{
				Unsaved.Add(RemovedClass);
			}
		}
	}

	// The classes a rename of the module's members respelled go out with it, as those of a class's rename do.
	if (const TSet<UE::Core::FVersePath>* Targets = Renames->FindPropagationTargets(VersePath))
	{
		for (const UE::Core::FVersePath& Target : TSet<UE::Core::FVersePath>(*Targets))
		{
			const TSharedRef<FVerseCodeModelClass>* TargetInstance = FindClassInstance(Target);
			if (WrittenClasses.Contains(Target) || TargetInstance == nullptr || !(*TargetInstance)->IsModified())
			{
				continue;
			}

			if (!SaveClassWithCompanions(Target, WrittenClasses))
			{
				Unsaved.Add(Target);
			}
		}
	}

	const bool bTargetsSaved = Unsaved.IsEmpty();
	Renames->RecordPropagationSaved(VersePath, MoveTemp(Unsaved));
	return bAllSaved && bTargetsSaved;
}

bool FVerseCodeModel::SaveClass(const UE::Core::FVersePath& VersePath) const
{
	const TSharedRef<FVerseCodeModelClass>* Instance = FindClassInstance(VersePath);
	if (Instance == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "No open class at '%ls'.", *VersePath);
		return false;
	}

	if (UE::VerseCodeModel::FModelBuilder::IsClassGenerated(Instance->Get()))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is generated from an asset; it has no file to save.", *VersePath);
		return false;
	}

	// The writer reprints the last compiled syntax tree, which a failed build may have left without this class.
	if (Reader->GetState() != EVerseCodeModelState::Available)
	{
		UE_LOGF(LogVerseCodeModel, Warning, "'%ls' is not saved while the code model is %ls.", *VersePath, LexToString(Reader->GetState()));
		return false;
	}

	// A module no build has seen is declared by its own file alone: the folder that holds the class's file makes a module
	// of that name without the access the module was added with. So the added modules the class is in go out first.
	TArray<UE::Core::FVersePath> AddedModules;
	for (UE::Core::FVersePath ModuleVersePath = GetVersePathParent(VersePath); ModuleVersePath.IsValid(); ModuleVersePath = GetVersePathParent(ModuleVersePath))
	{
		const TSharedRef<FVerseCodeModelVerseModule>* Module = ModuleInstances.Find(ModuleVersePath);
		if (Module == nullptr || !(*Module)->IsDeclarationAdded())
		{
			break;
		}
		AddedModules.Insert(ModuleVersePath, 0);
	}

	for (const UE::Core::FVersePath& AddedModule : AddedModules)
	{
		// SaveModule writes an added module to a new file only: one an earlier save wrote, not built yet, is left as it is.
		if (FPaths::FileExists(GetModuleNewMemberFilePath(ModuleInstances.FindChecked(AddedModule).Get())))
		{
			continue;
		}

		if (!SaveModule(AddedModule))
		{
			UE_LOGF(LogVerseCodeModel, Warning, "'%ls' is not saved: the module '%ls', which no build has seen, could not be written first.", *VersePath, *AddedModule);
			return false;
		}
	}

	TArray<UE::Core::FVersePath> Written;
	if (!SaveClassWithCompanions(VersePath, Written))
	{
		return false;
	}

	// The instances this class's renames reached go out with it: left unsaved, the next build would drop their
	// pending renames and the project would no longer compile.
	TArray<UE::Core::FVersePath> Targets;
	Query().GatherSavedWith(VersePath, Targets);

	// What did not save stays recorded, so the next save of this class tries it again.
	TSet<UE::Core::FVersePath> Unsaved;
	for (int32 Index = 1; Index < Targets.Num(); ++Index)
	{
		// A target in this class's file already went out with it, and a module is listed for the members the classes'
		// files declare, which go out with those classes.
		if (Written.Contains(Targets[Index]) || ModuleInstances.Contains(Targets[Index]))
		{
			continue;
		}

		if (!SaveClassWithCompanions(Targets[Index], Written))
		{
			Unsaved.Add(Targets[Index]);
		}
	}

	// A module member no build has seen goes out with the class that names it, whichever file declares it: the class
	// alone would name what no file declares.
	TArray<FString> NamedMemberFilePaths;
	for (const UE::Core::FVersePath& WrittenVersePath : Written)
	{
		if (const TSharedRef<FVerseCodeModelClass>* WrittenInstance = FindClassInstance(WrittenVersePath))
		{
			GatherNamedAddedMemberFiles(WrittenInstance->Get(), NamedMemberFilePaths);
		}
	}

	bool bNamedMembersSaved = true;
	TArray<UE::Core::FVersePath> MemberFileClasses;
	TArray<UE::Core::FVersePath> MemberFileModules;
	for (const FString& FilePath : NamedMemberFilePaths)
	{
		const bool bWrittenWithClass = Written.ContainsByPredicate([this, &FilePath](const UE::Core::FVersePath& WrittenVersePath)
		{
			const TSharedRef<FVerseCodeModelClass>* WrittenInstance = FindClassInstance(WrittenVersePath);
			return WrittenInstance != nullptr && FPaths::IsSamePath(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(WrittenInstance->Get()), FilePath);
		});
		if (!bWrittenWithClass && !SaveModuleMemberFile(FilePath, VersePath, MemberFileClasses, MemberFileModules))
		{
			bNamedMembersSaved = false;
		}
	}

	Renames->RecordRenamesSaved(MemberFileClasses);
	for (const UE::Core::FVersePath& MemberFileClass : MemberFileClasses)
	{
		ClassSavedEvent.Broadcast(MemberFileClass);
	}
	for (const UE::Core::FVersePath& MemberFileModule : MemberFileModules)
	{
		ModuleSavedEvent.Broadcast(MemberFileModule);
	}

	const bool bAllSaved = Unsaved.IsEmpty();
	Renames->RecordPropagationSaved(VersePath, MoveTemp(Unsaved));
	return bAllSaved && bNamedMembersSaved;
}

bool FVerseCodeModel::SaveClassWithCompanions(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutWrittenVersePaths) const
{
	const TSharedRef<FVerseCodeModelClass>* Instance = FindClassInstance(VersePath);
	if (Instance == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "No open class at '%ls'.", *VersePath);
		return false;
	}

	const TSharedRef<FVerseCodeModelClass>& Class = *Instance;

	TArray<const FVerseCodeModelClass*> Companions;
	GatherSharedFileCompanions(*Class, Companions);

	// A file of its own has no module member in it yet, and an adopted file's text is whoever adopted it's.
	TArray<const FVerseCodeModelVerseModule*> ModuleCompanions;
	if (!UE::VerseCodeModel::FModelBuilder::IsClassAdded(*Class) && !IsClassOfAdoptedFile(*Class))
	{
		GatherFileModuleCompanions(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Class), ModuleCompanions);
	}

	TArray<UE::Core::FVersePath> Written;
	Written.Add(VersePath);
	for (const FVerseCodeModelClass* Companion : Companions)
	{
		Written.Add(Companion->GetVersePath());
	}

	if (IsClassOfAdoptedFile(*Class))
	{
		// The file's text is whoever adopted it's: regenerating it from this model's program would write over that text.
		if (!SaveAdoptedClassDelegate.IsBound())
		{
			UE_LOGF(LogVerseCodeModel, Warning, "'%ls' is not saved: its file '%ls' is adopted, and nothing is bound to save it.", *VersePath, *UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Class));
			return false;
		}

		// Copied: whoever saves may have the file adopted again, which reads the class anew.
		const FString ClassFilePath = UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Class);
		if (!SaveAdoptedClassDelegate.Execute(ClassFilePath, VersePath))
		{
			return false;
		}
	}
	else if (!Reader->SaveClass(*Class, Companions, ModuleCompanions))
	{
		return false;
	}

	Renames->RecordRenamesSaved(Written);

	// Nothing is reset here, a removed class included: every save regenerates the file from the compiled tree, so
	// each edit has to go back in until a build has seen it, and a removed class's instance stays flagged until the
	// build that no longer has the class drops it.
	for (const UE::Core::FVersePath& WrittenVersePath : Written)
	{
		ClassSavedEvent.Broadcast(WrittenVersePath);
	}

	for (const FVerseCodeModelVerseModule* Module : ModuleCompanions)
	{
		ModuleSavedEvent.Broadcast(Module->GetVersePath());
	}

	OutWrittenVersePaths.Append(Written);
	return true;
}

#undef LOCTEXT_NAMESPACE
