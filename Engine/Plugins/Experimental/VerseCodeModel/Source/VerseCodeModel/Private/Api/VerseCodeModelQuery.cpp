// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Api/VerseCodeModelQuery.h"

#include "Api/VerseCodeModelValidation.h"
#include "Compiler/VerseCodeModelProgramReader.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Read/VerseCodeModelExtract.h"
#include "Types/VerseCodeModelClassHeader.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelAdoptedFiles.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelRenames.h"

namespace UE::VerseCodeModel::Private
{

/** Data or Function for a member the class has now at VersePath; Unknown for none, a removed one included. */
static EVersePathKind FindCurrentMemberKind(FVerseCodeModelScope& Class, const UE::Core::FVersePath& VersePath)
{
	for (const TSharedRef<FVerseCodeModelField>& Field : Class.GetMutableFields())
	{
		if (Field->GetVersePath() == VersePath && !Field->IsDeclarationRemoved())
		{
			return EVersePathKind::Data;
		}
	}

	for (const TSharedRef<FVerseCodeModelFunction>& Function : Class.GetMutableFunctions())
	{
		if (Function->GetVersePath() == VersePath && !Function->IsDeclarationRemoved())
		{
			return EVersePathKind::Function;
		}
	}

	return EVersePathKind::Unknown;
}

} // namespace UE::VerseCodeModel::Private

EVersePathKind FVerseCodeModelQuery::GetVersePathKind(const UE::Core::FVersePath& VersePath) const
{
	if (CodeModel.IsClassRemoved(VersePath))
	{
		return EVersePathKind::Unknown;
	}

	// A module the model added is one before any build; one it took out is gone, and so is everything under it.
	for (UE::Core::FVersePath Enclosing = VersePath; Enclosing.IsValid(); Enclosing = GetVersePathParent(Enclosing))
	{
		if (const TSharedRef<FVerseCodeModelVerseModule>* Held = CodeModel.ModuleInstances.Find(Enclosing))
		{
			if ((*Held)->IsDeclarationRemoved())
			{
				return EVersePathKind::Unknown;
			}
			if (Enclosing == VersePath && (*Held)->IsDeclarationAdded())
			{
				return EVersePathKind::Module;
			}
		}
	}

	// Only the instances already made, never extracting one: a class nobody extracted has no edits, so the program
	// still has its kind right, and a caller filtering every class of the program asks this thousands of times. Found by
	// its compiled path too, which after a rename names nothing: the class has moved.
	if (const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath))
	{
		return (*Instance)->GetVersePath() == VersePath ? UE::VerseCodeModel::Private::ToVersePathKind((*Instance)->GetClassKind()) : EVersePathKind::Unknown;
	}

	// The program first, so that what is no member's path, a class's or a module's, builds no parent path.
	const EVersePathKind ProgramKind = CodeModel.Reader->GetVersePathKind(CodeModel.Renames->ToProgramVersePath(VersePath));
	const bool bMayBeMember = ProgramKind == EVersePathKind::Unknown || ProgramKind == EVersePathKind::Data
		|| ProgramKind == EVersePathKind::Function || ProgramKind == EVersePathKind::TypeVariable;
	if (!bMayBeMember)
	{
		return ProgramKind;
	}

	const UE::Core::FVersePath OwnerVersePath = GetVersePathParent(VersePath);
	const TSharedRef<FVerseCodeModelClass>* Owner = OwnerVersePath.IsValid() ? CodeModel.FindClassInstance(OwnerVersePath) : nullptr;
	if (Owner == nullptr)
	{
		// A module the model holds answers for its members, as a class does.
		const TSharedRef<FVerseCodeModelVerseModule>* Module = OwnerVersePath.IsValid() ? CodeModel.ModuleInstances.Find(OwnerVersePath) : nullptr;
		if (Module == nullptr)
		{
			return ProgramKind;
		}

		const EVersePathKind ModuleMemberKind = UE::VerseCodeModel::Private::FindCurrentMemberKind(Module->Get(), VersePath);
		if (ModuleMemberKind != EVersePathKind::Unknown)
		{
			return ModuleMemberKind;
		}

		return ProgramKind == EVersePathKind::TypeVariable ? ProgramKind : EVersePathKind::Unknown;
	}

	// What a removed class declares goes with it, and a renamed one's members moved with it.
	if ((*Owner)->IsDeclarationRemoved() || (*Owner)->GetVersePath() != OwnerVersePath)
	{
		return EVersePathKind::Unknown;
	}

	// A class the model holds answers for its members as they stand now: a member the program declares and the class
	// no longer has was removed, renamed or no longer overridden. A type variable is no member the model holds.
	const EVersePathKind MemberKind = UE::VerseCodeModel::Private::FindCurrentMemberKind(**Owner, VersePath);
	if (MemberKind != EVersePathKind::Unknown)
	{
		return MemberKind;
	}

	return ProgramKind == EVersePathKind::TypeVariable ? ProgramKind : EVersePathKind::Unknown;
}

bool FVerseCodeModelQuery::HasVersePath(const UE::Core::FVersePath& VersePath) const
{
	// Found by its compiled path too, which after a rename names nothing, though the program still declares it.
	if (const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath))
	{
		return !(*Instance)->IsDeclarationRemoved() && (*Instance)->GetVersePath() == VersePath;
	}

	return CodeModel.Reader->HasVersePath(VersePath);
}

void FVerseCodeModelQuery::GatherAllClassVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	const int32 FirstIndex = OutVersePaths.Num();
	CodeModel.Reader->GatherAllClassVersePaths(OutVersePaths);
	CodeModel.Renames->FromProgramVersePaths(TArrayView<UE::Core::FVersePath>(OutVersePaths).RightChop(FirstIndex));
	DropClassesBeingRemoved(OutVersePaths, FirstIndex);
	GatherUnbuiltClassVersePaths(UE::Core::FVersePath(), OutVersePaths);
}

void FVerseCodeModelQuery::GatherClassVersePaths(const UE::Core::FVersePath& RootVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	if (!RootVersePath.IsValid())
	{
		return;
	}

	const int32 FirstIndex = OutVersePaths.Num();
	CodeModel.Reader->GatherClassVersePaths(RootVersePath, OutVersePaths);
	CodeModel.Renames->FromProgramVersePaths(TArrayView<UE::Core::FVersePath>(OutVersePaths).RightChop(FirstIndex));
	DropClassesBeingRemoved(OutVersePaths, FirstIndex);
	GatherUnbuiltClassVersePaths(RootVersePath, OutVersePaths);
}

int32 FVerseCodeModelQuery::GatherClassVersePathsPage(int32 Cursor, int32 MaxNum, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	check(IsInGameThread());
	check(Cursor >= 0 && MaxNum > 0);

	// The slots a cursor counts: the program's classes first, then the classes the model holds, for the unbuilt ones.
	const int32 ProgramSlotNum = CodeModel.Reader->GetClassSlotNum();
	const int32 SlotNum = GetClassVersePathsSlotNum();
	const int32 End = FMath::Min(Cursor + MaxNum, SlotNum);
	if (Cursor < ProgramSlotNum)
	{
		const int32 FirstIndex = OutVersePaths.Num();
		CodeModel.Reader->GatherClassVersePathsAtSlots(Cursor, FMath::Min(End, ProgramSlotNum) - Cursor, OutVersePaths);
		CodeModel.Renames->FromProgramVersePaths(TArrayView<UE::Core::FVersePath>(OutVersePaths).RightChop(FirstIndex));
		DropClassesBeingRemoved(OutVersePaths, FirstIndex);
	}
	for (int32 Slot = FMath::Max(Cursor, ProgramSlotNum); Slot < End; ++Slot)
	{
		const FSetElementId Id = FSetElementId::FromInteger(Slot - ProgramSlotNum);
		if (CodeModel.ClassInstances.IsValidId(Id) && IsUnbuiltClass(CodeModel.ClassInstances.Get(Id).Key))
		{
			OutVersePaths.Add(CodeModel.ClassInstances.Get(Id).Key);
		}
	}
	return End < SlotNum ? End : INDEX_NONE;
}

int32 FVerseCodeModelQuery::GetClassVersePathsSlotNum() const
{
	check(IsInGameThread());
	return CodeModel.Reader->GetClassSlotNum() + CodeModel.ClassInstances.GetMaxIndex();
}

void FVerseCodeModelQuery::GatherClassHeaders(TConstArrayView<UE::Core::FVersePath> VersePaths, TArray<FVerseCodeModelClassHeader>& OutHeaders) const
{
	check(IsInGameThread());

	if (!CodeModel.Reader->HasProgram())
	{
		return;
	}

	// As FindClass refuses to extract: what a failed build left half analyzed is not read, a digest's declarations are whole.
	const bool bLastBuildFailed = CodeModel.Reader->GetState() == EVerseCodeModelState::LastBuildFailed;
	OutHeaders.Reserve(OutHeaders.Num() + VersePaths.Num());
	for (const UE::Core::FVersePath& VersePath : VersePaths)
	{
		if (const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath))
		{
			// Found by its compiled path too, which after a rename names nothing.
			const FVerseCodeModelClass& Class = Instance->Get();
			if (Class.IsDeclarationRemoved() || Class.GetVersePath() != VersePath)
			{
				continue;
			}

			FVerseCodeModelClassHeader& Header = OutHeaders.AddDefaulted_GetRef();
			Header.VersePath = VersePath;
			Header.Kind = Class.GetClassKind();
			Header.Access = Class.GetAccess().GetSpecifier();
			Header.Specifiers = Class.GetSpecifiers();
			for (const FVerseCodeModelSupertype& Supertype : Class.GetSupertypes())
			{
				if (!Supertype.IsRemoved())
				{
					Header.Supertypes.Add(Supertype.GetVersePath());
				}
			}
			Header.Authorship = Class.GetAuthorship();
			continue;
		}

		const UE::Core::FVersePath ProgramVersePath = CodeModel.Renames->ToProgramVersePath(VersePath);
		if (bLastBuildFailed && !CodeModel.Reader->IsFromDigest(ProgramVersePath))
		{
			continue;
		}

		FVerseCodeModelClassHeader Header;
		if (UE::VerseCodeModel::FExtractor::ExtractClassHeader(*CodeModel.Reader, ProgramVersePath, Header))
		{
			Header.VersePath = VersePath;
			CodeModel.Renames->FromProgramVersePaths(Header.Supertypes);
			OutHeaders.Add(MoveTemp(Header));
		}
	}
}

void FVerseCodeModelQuery::GatherAllModuleVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	const int32 FirstIndex = OutVersePaths.Num();
	CodeModel.Reader->GatherAllModuleVersePaths(OutVersePaths);
	for (int32 Index = OutVersePaths.Num() - 1; Index >= FirstIndex; --Index)
	{
		const TSharedRef<FVerseCodeModelVerseModule>* Held = CodeModel.ModuleInstances.Find(OutVersePaths[Index]);
		if (Held != nullptr && (*Held)->IsDeclarationRemoved())
		{
			OutVersePaths.RemoveAtSwap(Index, EAllowShrinking::No);
		}
	}

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>& Module : CodeModel.ModuleInstances)
	{
		if (!Module.Value->IsDeclarationRemoved() && CodeModel.Reader->GetVersePathKind(Module.Key) != EVersePathKind::Module)
		{
			OutVersePaths.Add(Module.Key);
		}
	}
}

int32 FVerseCodeModelQuery::GetModuleVersePathsSlotNum() const
{
	check(IsInGameThread());
	return CodeModel.Reader->GetModuleSlotNum() + CodeModel.ModuleInstances.GetMaxIndex();
}

int32 FVerseCodeModelQuery::GatherModuleVersePathsPage(int32 Cursor, int32 MaxNum, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	check(IsInGameThread());
	check(Cursor >= 0 && MaxNum > 0);

	// The slots a cursor counts: the program's modules first, then the modules the model holds, for the unbuilt ones.
	const int32 ProgramSlotNum = CodeModel.Reader->GetModuleSlotNum();
	const int32 SlotNum = GetModuleVersePathsSlotNum();
	const int32 End = FMath::Min(Cursor + MaxNum, SlotNum);
	if (Cursor < ProgramSlotNum)
	{
		const int32 FirstIndex = OutVersePaths.Num();
		CodeModel.Reader->GatherModuleVersePathsAtSlots(Cursor, FMath::Min(End, ProgramSlotNum) - Cursor, OutVersePaths);
		for (int32 Index = OutVersePaths.Num() - 1; Index >= FirstIndex; --Index)
		{
			const TSharedRef<FVerseCodeModelVerseModule>* Held = CodeModel.ModuleInstances.Find(OutVersePaths[Index]);
			if (Held != nullptr && (*Held)->IsDeclarationRemoved())
			{
				OutVersePaths.RemoveAtSwap(Index, EAllowShrinking::No);
			}
		}
	}
	for (int32 Slot = FMath::Max(Cursor, ProgramSlotNum); Slot < End; ++Slot)
	{
		const FSetElementId Id = FSetElementId::FromInteger(Slot - ProgramSlotNum);
		if (!CodeModel.ModuleInstances.IsValidId(Id))
		{
			continue;
		}

		const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>& Module = CodeModel.ModuleInstances.Get(Id);
		if (!Module.Value->IsDeclarationRemoved() && CodeModel.Reader->GetVersePathKind(Module.Key) != EVersePathKind::Module)
		{
			OutVersePaths.Add(Module.Key);
		}
	}
	return End < SlotNum ? End : INDEX_NONE;
}

void FVerseCodeModelQuery::GatherSupertypes(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	if (!VersePath.IsValid())
	{
		return;
	}

	// Seeded with VersePath, as the program's own walk is: an inheritance cycle is a compile error the model can
	// still hold, and must neither loop nor report the class as its own supertype.
	TSet<UE::Core::FVersePath> Seen;
	Seen.Add(VersePath);

	TArray<UE::Core::FVersePath> Pending;
	Pending.Add(VersePath);

	TArray<UE::Core::FVersePath> Direct;
	while (!Pending.IsEmpty())
	{
		const UE::Core::FVersePath Current = Pending.Pop();

		Direct.Reset();
		GatherDirectSupertypes(Current, Direct);
		for (const UE::Core::FVersePath& Next : Direct)
		{
			bool bSeenAlready = false;
			Seen.Add(Next, &bSeenAlready);
			if (!bSeenAlready)
			{
				OutVersePaths.Add(Next);
				Pending.Add(Next);
			}
		}
	}
}

void FVerseCodeModelQuery::GatherImplementors(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	if (!VersePath.IsValid())
	{
		return;
	}

	// The program's implementors, under the paths the model holds them at.
	const auto GatherProgramImplementors = [this](const UE::Core::FVersePath& SupertypeVersePath, TArray<UE::Core::FVersePath>& InOutVersePaths)
	{
		const int32 FirstIndex = InOutVersePaths.Num();
		CodeModel.Reader->GatherImplementors(CodeModel.Renames->ToProgramVersePath(SupertypeVersePath), InOutVersePaths);
		CodeModel.Renames->FromProgramVersePaths(TArrayView<UE::Core::FVersePath>(InOutVersePaths).RightChop(FirstIndex));
	};

	// The program's implementors, and every class the model holds with a supertype the program does not give it: only
	// such a class can be under VersePath without the program's gather listing it, itself or through the held class
	// that is. One that the edits put under VersePath brings the program's implementors of it along, since those
	// inherit the edit. Every candidate is then checked against its supertypes as the model has them, which drops a
	// program implementor whose path to VersePath an edit removed.
	TArray<UE::Core::FVersePath> Candidates;
	GatherProgramImplementors(VersePath, Candidates);

	TArray<UE::Core::FVersePath> ProgramDirectSupertypes;
	TArray<UE::Core::FVersePath> ProgramSupertypes;
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : CodeModel.ClassInstances)
	{
		if (Instance.Key == VersePath || Instance.Value->IsDeclarationRemoved())
		{
			continue;
		}

		// Asked of the direct supertypes alone: the model holds every generated class, thousands that match the
		// program, and walking each one's whole ancestry is what made this gather slow.
		ProgramDirectSupertypes.Reset();
		CodeModel.Reader->GatherDirectSupertypes(CodeModel.Renames->ToProgramVersePath(Instance.Key), ProgramDirectSupertypes);
		CodeModel.Renames->FromProgramVersePaths(ProgramDirectSupertypes);
		const bool bHasUnbuiltSupertype = Instance.Value->GetSupertypes().ContainsByPredicate(
			[&ProgramDirectSupertypes](const FVerseCodeModelSupertype& Supertype)
			{
				return !Supertype.IsRemoved() && !ProgramDirectSupertypes.Contains(Supertype.GetVersePath());
			});
		if (!bHasUnbuiltSupertype)
		{
			continue;
		}

		Candidates.Add(Instance.Key);

		ProgramSupertypes.Reset();
		CodeModel.Reader->GatherSupertypes(CodeModel.Renames->ToProgramVersePath(Instance.Key), ProgramSupertypes);
		CodeModel.Renames->FromProgramVersePaths(ProgramSupertypes);
		if (!ProgramSupertypes.Contains(VersePath) && IsSubtypeOf(Instance.Key, VersePath))
		{
			GatherProgramImplementors(Instance.Key, Candidates);
		}
	}

	TSet<UE::Core::FVersePath> Seen;
	Seen.Add(VersePath);
	for (const UE::Core::FVersePath& Candidate : Candidates)
	{
		bool bSeenAlready = false;
		Seen.Add(Candidate, &bSeenAlready);
		if (!bSeenAlready && !CodeModel.IsClassRemoved(Candidate) && IsSubtypeOf(Candidate, VersePath))
		{
			OutVersePaths.Add(Candidate);
		}
	}
}

void FVerseCodeModelQuery::GatherReferenceCandidates(const FVerseCodeModelType& Type, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	// The model cannot edit an enumeration, so the program has its enumerators right; a bound's classes it can.
	if (Type.GetKind() == EVerseCodeModelTypeKind::Named)
	{
		CodeModel.Reader->GatherEnumerators(Type.GetVersePath(), OutVersePaths);
		return;
	}

	if (Type.GetKind() != EVerseCodeModelTypeKind::Subtype || Type.GetTerminalKind() != EVerseCodeModelTypeKind::Named || Type.GetFormers().Num() != 1)
	{
		return;
	}

	const UE::Core::FVersePath& BoundVersePath = Type.GetVersePath();
	const EVersePathKind BoundKind = GetVersePathKind(BoundVersePath);
	if (BoundKind != EVersePathKind::Class && BoundKind != EVersePathKind::Interface && BoundKind != EVersePathKind::Struct)
	{
		return;
	}

	const int32 FirstIndex = OutVersePaths.Num();
	OutVersePaths.Add(BoundVersePath);
	GatherImplementors(BoundVersePath, OutVersePaths);

	// A constrained subtype names only the classes its constraint admits, as the program judges them; one the program
	// does not have yet stays, for the next build to judge.
	const EVerseCodeModelSubtypeConstraint Constraint = Type.GetSubtypeConstraint();
	if (Constraint != EVerseCodeModelSubtypeConstraint::None)
	{
		for (int32 Index = OutVersePaths.Num() - 1; Index >= FirstIndex; --Index)
		{
			if (!CodeModel.Reader->IsClassAdmittedBySubtype(CodeModel.Renames->ToProgramVersePath(OutVersePaths[Index]), Constraint))
			{
				OutVersePaths.RemoveAt(Index);
			}
		}
	}
}

void FVerseCodeModelQuery::GatherConstantCandidates(const FVerseCodeModelType& Type, const UE::Core::FVersePath& ContextVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	TArray<UE::Core::FVersePath> Constants;
	CodeModel.Reader->GatherConstantVersePaths(Type, Constants);

	// The constants of the modules the model holds, as it has them: renamed, taken out or added since the build.
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>& Module : CodeModel.ModuleInstances)
	{
		// What the program declares there answers through the fields the module still has, under their current paths.
		Constants.RemoveAll([&Module](const UE::Core::FVersePath& Constant) { return GetVersePathParent(Constant) == Module.Key; });
		for (const TSharedRef<const FVerseCodeModelField>& Field : Module.Value->GetFields())
		{
			if (!Field->IsDeclarationRemoved() && Field->GetStorage() == EVerseCodeModelFieldStorage::Value && Field->GetType() == Type)
			{
				Constants.AddUnique(Field->GetVersePath());
			}
		}
	}

	Constants.Sort([](const UE::Core::FVersePath& A, const UE::Core::FVersePath& B) { return A.ToString() < B.ToString(); });
	for (UE::Core::FVersePath& Constant : Constants)
	{
		if (CodeModel.Validation().CanRead(ContextVersePath, Constant).bAllowed)
		{
			OutVersePaths.Add(MoveTemp(Constant));
		}
	}
}

void FVerseCodeModelQuery::GatherAttributeCandidates(const UE::Core::FVersePath& TargetVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	const UE::Core::FVersePath AttributeBaseVersePath = CodeModel.Reader->GetAttributeBaseVersePath();
	if (!AttributeBaseVersePath.IsValid())
	{
		return;
	}

	TArray<UE::Core::FVersePath> AttributeClassVersePaths;
	GatherImplementors(AttributeBaseVersePath, AttributeClassVersePaths);
	for (UE::Core::FVersePath& AttributeClassVersePath : AttributeClassVersePaths)
	{
		if (CodeModel.Validation().CanApplyAttribute(TargetVersePath, AttributeClassVersePath).bAllowed)
		{
			OutVersePaths.Add(MoveTemp(AttributeClassVersePath));
		}
	}
}

void FVerseCodeModelQuery::GatherMemberAttributeCandidates(const UE::Core::FVersePath& ClassVersePath, EVerseCodeModelNodeKind MemberKind, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	const UE::Core::FVersePath AttributeBaseVersePath = CodeModel.Reader->GetAttributeBaseVersePath();
	if (!AttributeBaseVersePath.IsValid())
	{
		return;
	}

	TArray<UE::Core::FVersePath> AttributeClassVersePaths;
	GatherImplementors(AttributeBaseVersePath, AttributeClassVersePaths);
	for (UE::Core::FVersePath& AttributeClassVersePath : AttributeClassVersePaths)
	{
		if (CodeModel.Validation().CanApplyMemberAttribute(ClassVersePath, MemberKind, AttributeClassVersePath).bAllowed)
		{
			OutVersePaths.Add(MoveTemp(AttributeClassVersePath));
		}
	}
}

void FVerseCodeModelQuery::GatherClassVersePathsWithAttribute(const UE::Core::FVersePath& AttributeClassVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	if (!AttributeClassVersePath.IsValid())
	{
		return;
	}

	const int32 FirstIndex = OutVersePaths.Num();
	CodeModel.Reader->GatherClassVersePathsWithAttribute(CodeModel.Renames->ToProgramVersePath(AttributeClassVersePath), OutVersePaths);
	CodeModel.Renames->FromProgramVersePaths(TArrayView<UE::Core::FVersePath>(OutVersePaths).RightChop(FirstIndex));

	// A class the model holds answers for itself below, its attributes being what the next save writes.
	for (int32 Index = OutVersePaths.Num() - 1; Index >= FirstIndex; --Index)
	{
		if (CodeModel.FindClassInstance(OutVersePaths[Index]) != nullptr)
		{
			OutVersePaths.RemoveAt(Index);
		}
	}

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : CodeModel.ClassInstances)
	{
		const bool bHasAttribute = Instance.Value->GetAttributes().ContainsByPredicate([&AttributeClassVersePath](const FVerseCodeModelAttribute& Attribute)
			{
				return Attribute.ClassVersePath == AttributeClassVersePath;
			});
		if (bHasAttribute && CodeModel.HasClassInstance(Instance.Key))
		{
			OutVersePaths.Add(Instance.Key);
		}
	}
}

bool FVerseCodeModelQuery::IsUnbuiltClass(const UE::Core::FVersePath& VersePath) const
{
	// A class the program has is already listed by the program's gather, whatever the model holds for it.
	return CodeModel.HasClassInstance(VersePath) && !CodeModel.Program().HasVersePath(CodeModel.Renames->ToProgramVersePath(VersePath));
}

void FVerseCodeModelQuery::GatherUnbuiltClassVersePaths(const UE::Core::FVersePath& RootVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : CodeModel.ClassInstances)
	{
		const UE::Core::FVersePath& InstanceVersePath = Instance.Key;
		if ((!RootVersePath.IsValid() || (InstanceVersePath != RootVersePath && RootVersePath.IsBaseOf(InstanceVersePath)))
			&& IsUnbuiltClass(InstanceVersePath))
		{
			OutVersePaths.Add(InstanceVersePath);
		}
	}
}

void FVerseCodeModelQuery::GatherDirectSupertypes(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	// A removed class still names nothing above it: what its subclasses declare is all that is left of it.
	if (CodeModel.IsClassRemoved(VersePath))
	{
		return;
	}

	if (const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath))
	{
		for (const FVerseCodeModelSupertype& Supertype : (*Instance)->GetSupertypes())
		{
			if (!Supertype.IsRemoved())
			{
				OutVersePaths.Add(Supertype.GetVersePath());
			}
		}
		return;
	}

	const int32 FirstIndex = OutVersePaths.Num();
	CodeModel.Reader->GatherDirectSupertypes(CodeModel.Renames->ToProgramVersePath(VersePath), OutVersePaths);
	CodeModel.Renames->FromProgramVersePaths(TArrayView<UE::Core::FVersePath>(OutVersePaths).RightChop(FirstIndex));
}

bool FVerseCodeModelQuery::IsSubtypeOf(const UE::Core::FVersePath& VersePath, const UE::Core::FVersePath& SupertypeVersePath) const
{
	TArray<UE::Core::FVersePath> Supertypes;
	GatherSupertypes(VersePath, Supertypes);
	return Supertypes.Contains(SupertypeVersePath);
}

void FVerseCodeModelQuery::GatherSavedWith(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	using UE::VerseCodeModel::FModelBuilder;

	const auto AddMemberFileContents = [this, &OutVersePaths](const FString& FilePath)
	{
		for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Class : CodeModel.ClassInstances)
		{
			if (Class.Value->IsModified() && !FModelBuilder::IsClassAdded(Class.Value.Get()) && !FModelBuilder::IsClassGenerated(Class.Value.Get())
				&& FPaths::IsSamePath(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Class.Value), FilePath))
			{
				OutVersePaths.AddUnique(Class.Key);
			}
		}

		TArray<const FVerseCodeModelVerseModule*> Modules;
		CodeModel.GatherFileModuleCompanions(FilePath, Modules);
		for (const FVerseCodeModelVerseModule* Module : Modules)
		{
			OutVersePaths.AddUnique(Module->GetVersePath());
		}
	};

	// The modules no build has seen that a save of what is at VersePath writes first, as SaveClass and SaveModule do.
	const auto AddUnsavedAddedAncestors = [this, &OutVersePaths](const UE::Core::FVersePath& ChildVersePath)
	{
		for (UE::Core::FVersePath ModuleVersePath = GetVersePathParent(ChildVersePath); ModuleVersePath.IsValid(); ModuleVersePath = GetVersePathParent(ModuleVersePath))
		{
			const TSharedRef<FVerseCodeModelVerseModule>* Module = CodeModel.ModuleInstances.Find(ModuleVersePath);
			if (Module == nullptr || !(*Module)->IsDeclarationAdded())
			{
				break;
			}

			if (!FPaths::FileExists(FModelBuilder::GetModuleNewMemberFilePath(Module->Get())))
			{
				OutVersePaths.AddUnique(ModuleVersePath);
			}
		}
	};

	if (const TSharedRef<FVerseCodeModelVerseModule>* ModuleInstance = CodeModel.ModuleInstances.Find(VersePath))
	{
		OutVersePaths.Add(VersePath);
		if ((*ModuleInstance)->IsDeclarationAdded())
		{
			AddUnsavedAddedAncestors(VersePath);
		}

		TArray<FString> FilePaths;
		CodeModel.GatherModuleModifiedFiles(ModuleInstance->Get(), FilePaths);
		for (const FString& FilePath : FilePaths)
		{
			AddMemberFileContents(FilePath);
		}

		if (const TSet<UE::Core::FVersePath>* Targets = CodeModel.Renames->FindPropagationTargets(VersePath))
		{
			for (const UE::Core::FVersePath& Target : *Targets)
			{
				const TSharedRef<FVerseCodeModelClass>* TargetInstance = CodeModel.FindClassInstance(Target);
				if (TargetInstance != nullptr && (*TargetInstance)->IsModified())
				{
					// What a save of that class writes with it, as SaveModule saves it.
					GatherSavedWith(Target, OutVersePaths);
				}
			}
		}

		return;
	}

	OutVersePaths.AddUnique(VersePath);

	if (const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath))
	{
		TArray<const FVerseCodeModelClass*> Companions;
		CodeModel.GatherSharedFileCompanions(**Instance, Companions);
		for (const FVerseCodeModelClass* Companion : Companions)
		{
			OutVersePaths.AddUnique(Companion->GetVersePath());
		}
	}

	// To a fixed point, over the renames made from each class reached and, the other way, over the classes whose
	// rename each one spells: a chain of overrides compiles only with every class in it.
	for (int32 Index = 0; Index < OutVersePaths.Num(); ++Index)
	{
		const UE::Core::FVersePath Current = OutVersePaths[Index];
		if (const TSet<UE::Core::FVersePath>* Targets = CodeModel.Renames->FindPropagationTargets(Current))
		{
			for (const UE::Core::FVersePath& Target : *Targets)
			{
				const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(Target);
				if (Instance != nullptr && (*Instance)->IsModified())
				{
					OutVersePaths.AddUnique(Target);
				}
			}
		}

		// Only while it has something to write: a cleared override leaves its edge behind.
		const TSharedRef<FVerseCodeModelClass>* CurrentInstance = CodeModel.FindClassInstance(Current);
		if (CurrentInstance == nullptr || !(*CurrentInstance)->IsModified())
		{
			continue;
		}

		TArray<UE::Core::FVersePath> Sources;
		CodeModel.Renames->GatherPropagationSources(Current, Sources);
		for (const UE::Core::FVersePath& Source : Sources)
		{
			if (CodeModel.ClassInstances.Contains(Source))
			{
				OutVersePaths.AddUnique(Source);
			}
		}
	}

	// The classes alone, whose number is fixed here: a module is added for the members a class's file declares and for
	// the file of a member no build has seen that a class names. Its members in other files are not written.
	const int32 NumClassVersePaths = OutVersePaths.Num();
	TArray<FString> NamedMemberFilePaths;
	for (int32 Index = 0; Index < NumClassVersePaths; ++Index)
	{
		const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(OutVersePaths[Index]);
		if (Instance == nullptr)
		{
			continue;
		}

		CodeModel.GatherNamedAddedMemberFiles(Instance->Get(), NamedMemberFilePaths);
		if (FModelBuilder::IsClassAdded(Instance->Get()) || CodeModel.IsClassOfAdoptedFile(Instance->Get()))
		{
			continue;
		}

		TArray<const FVerseCodeModelVerseModule*> Modules;
		CodeModel.GatherFileModuleCompanions(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Instance->Get()), Modules);
		for (const FVerseCodeModelVerseModule* Module : Modules)
		{
			OutVersePaths.AddUnique(Module->GetVersePath());
		}
	}

	for (const FString& FilePath : NamedMemberFilePaths)
	{
		if (!CodeModel.AdoptedFiles->Contains(FilePath))
		{
			AddMemberFileContents(FilePath);
		}
	}

	AddUnsavedAddedAncestors(VersePath);
}

void FVerseCodeModelQuery::DropClassesBeingRemoved(TArray<UE::Core::FVersePath>& InOutVersePaths, int32 FirstIndex) const
{
	for (int32 Index = InOutVersePaths.Num() - 1; Index >= FirstIndex; --Index)
	{
		if (CodeModel.IsClassRemoved(InOutVersePaths[Index]))
		{
			InOutVersePaths.RemoveAt(Index, EAllowShrinking::No);
		}
	}
}
