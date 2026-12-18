// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "uLang/Syntax/VstPrint.h"

namespace UE::VerseCodeModel
{

/**
 * The module's way into the private state of the model objects, which all befriend it: FVerseCodeModelScope,
 * FVerseCodeModelVerseModule, FVerseCodeModelClass, FVerseCodeModelMember, FVerseCodeModelField, FVerseCodeModelFunction and FVerseCodeModelBlockClause. Extraction, import, the writer and the
 * objects' own mutators build and patch one another through it without widening their public API.
 *
 * Kept to the VerseCodeModel module only by this header being Private. Its setters write state as given, skipping
 * the checks the public mutators make, so callers own the consistency of what they set.
 */
struct FModelBuilder
{
	static TSharedRef<FVerseCodeModelClass> MakeClass(FVerseCodeModel& CodeModel, UE::Core::FVersePath VersePath)
	{
		return MakeShared<FVerseCodeModelClass>(
			FVerseCodeModelClass::FPrivateToken{}, CodeModel, MoveTemp(VersePath));
	}

	static TSharedRef<FVerseCodeModelVerseModule> MakeModule(FVerseCodeModel& CodeModel, UE::Core::FVersePath VersePath, bool bEditable)
	{
		return MakeShared<FVerseCodeModelVerseModule>(FVerseCodeModelVerseModule::FPrivateToken{}, CodeModel, MoveTemp(VersePath), bEditable);
	}

	/** A module AddModule declares: nothing read from a program, its members the model's alone, declared in a file of its own. */
	static TSharedRef<FVerseCodeModelVerseModule> MakeAddedModule(FVerseCodeModel& CodeModel, UE::Core::FVersePath VersePath)
	{
		const TSharedRef<FVerseCodeModelVerseModule> Module = MakeModule(CodeModel, MoveTemp(VersePath), /*bEditable*/ true);
		Module->WriteIntent = EVerseCodeModelWriteIntent::Insert;
		return Module;
	}

	/** See FVerseCodeModel::GetModuleNewMemberFilePath. */
	static FString GetModuleNewMemberFilePath(const FVerseCodeModelVerseModule& Module)
	{
		return Module.CodeModel.GetModuleNewMemberFilePath(Module);
	}

	static void SetModuleWriteIntent(FVerseCodeModelVerseModule& Module, EVerseCodeModelWriteIntent WriteIntent)
	{
		Module.WriteIntent = WriteIntent;
	}
	/** What the last build says of the module's source, which a build may change. */
	static void SetModuleEditable(FVerseCodeModelVerseModule& Module, bool bEditable)
	{
		Module.bEditable = bEditable;
	}

	/** The files that still declare a member taken out of the module: what a save takes it out of. */
	static TArray<FString> GetModuleRemovedMemberFilePaths(const FVerseCodeModelVerseModule& Module)
	{
		return Module.CodeModel.GatherModuleRemovedMemberFilePaths(Module);
	}

	/** Whether Scope takes a new member: see FVerseCodeModelScope::CanDeclareNewMember. */
	static FVerseCodeModelResult CanDeclareNewMember(const FVerseCodeModelScope& Scope)
	{
		return Scope.CanDeclareNewMember();
	}

	static TSharedRef<FVerseCodeModelClass> MakeAddedClass(FVerseCodeModel& CodeModel, UE::Core::FVersePath VersePath)
	{
		const TSharedRef<FVerseCodeModelClass> Class = MakeClass(CodeModel, MoveTemp(VersePath));
		Class->WriteIntent = EVerseCodeModelWriteIntent::Insert;
		Class->Access.Reset(EVerseCodeModelAccess::Public, true);
		return Class;
	}

	static void SetClassWriteIntent(FVerseCodeModelClass& Class, EVerseCodeModelWriteIntent WriteIntent)
	{
		Class.WriteIntent = WriteIntent;
	}

	static void SetClassAuthorship(FVerseCodeModelClass& Class, EVerseCodeModelClassAuthorship Authorship)
	{
		Class.Authorship = Authorship;
	}

	static bool IsClassGenerated(const FVerseCodeModelClass& Class)
	{
		return Class.Authorship == EVerseCodeModelClassAuthorship::Generated;
	}

	/** Turns a class into one the user added: its declaration, supertypes and members are all inserted by the next save. */
	static void AuthorClass(FVerseCodeModelClass& Class)
	{
		Class.Authorship = EVerseCodeModelClassAuthorship::Authored;
		Class.WriteIntent = EVerseCodeModelWriteIntent::Insert;
		Class.Access.Reset(Class.Access.GetSpecifier(), true);
		Class.SourceSpecifiers.Reset();
		Class.AttributeList.SourceAttributes.Reset();
		Class.SourceEffects = FVerseCodeModelEffectSet();
		Class.SourceFieldNum = 0;
		Class.SourceFunctionNum = 0;
		Class.SourceBlockClauseNum = 0;
		for (const TSharedRef<FVerseCodeModelBlockClause>& BlockClause : Class.BlockClauses)
		{
			BlockClause->SourceIndex = INDEX_NONE;
			BlockClause->WriteIntent = EVerseCodeModelWriteIntent::Insert;
		}
		for (FVerseCodeModelSupertype& Supertype : Class.Supertypes)
		{
			if (!Supertype.IsRemoved())
			{
				Supertype.WriteIntent = EVerseCodeModelWriteIntent::Insert;
			}
		}
		for (const TSharedRef<FVerseCodeModelField>& Field : Class.Fields)
		{
			if (!Field->IsDeclarationRemoved())
			{
				Field->WriteIntent = EVerseCodeModelWriteIntent::Insert;
			}
		}
		for (const TSharedRef<FVerseCodeModelFunction>& Function : Class.Functions)
		{
			if (!Function->IsDeclarationRemoved())
			{
				Function->WriteIntent = EVerseCodeModelWriteIntent::Insert;
			}
		}
	}

	static bool IsClassAdded(const FVerseCodeModelClass& Class)
	{
		return Class.WriteIntent == EVerseCodeModelWriteIntent::Insert;
	}

	static bool IsClassRemoved(const FVerseCodeModelClass& Class)
	{
		return Class.WriteIntent == EVerseCodeModelWriteIntent::Remove;
	}

	/** The file that declares the class, which a save writes it to: see FVerseCodeModel::GetClassSourceFilePath. */
	static FString GetClassSourceFilePath(const FVerseCodeModelClass& Class)
	{
		return Class.GetCodeModel()->GetClassSourceFilePath(Class);
	}

	/**
	 * The file the member is declared in, which a save writes it to: its class's file, or for a member of a module, which
	 * may be spread over files, the member's own. Empty for a member taken out of its scope.
	 */
	static FString GetMemberSourceFilePath(const FVerseCodeModelMember& Member)
	{
		const FVerseCodeModelScope* Scope = Member.GetOwningScope();
		if (const FVerseCodeModelVerseModule* Module = CastNode<FVerseCodeModelVerseModule>(Scope))
		{
			return Module->CodeModel.GetModuleMemberSourceFilePath(*Module, Member);
		}

		const FVerseCodeModelClass* Class = CastNode<FVerseCodeModelClass>(Scope);
		return Class != nullptr ? GetClassSourceFilePath(*Class) : FString();
	}

	static void SetClassKind(FVerseCodeModelClass& Class, EVerseCodeModelClassKind ClassKind)
	{
		Class.ClassKind = ClassKind;
	}

	/** What the source states, which is also what the class writes until something is added or removed. */
	static void SetClassSpecifiers(FVerseCodeModelClass& Class, TArray<EVerseCodeModelClassSpecifier> Specifiers)
	{
		Class.Specifiers = Specifiers;
		Class.SourceSpecifiers = MoveTemp(Specifiers);
	}

	/** What the source states, which is also what the class writes until the effects are set. */
	static void SetClassEffects(FVerseCodeModelClass& Class, FVerseCodeModelEffectSet Effects)
	{
		Class.Effects = Effects;
		Class.SourceEffects = MoveTemp(Effects);
	}

	static const FVerseCodeModelEffectSet& GetClassSourceEffects(const FVerseCodeModelClass& Class)
	{
		return Class.SourceEffects;
	}

	static const TArray<EVerseCodeModelClassSpecifier>& GetClassSourceSpecifiers(const FVerseCodeModelClass& Class)
	{
		return Class.SourceSpecifiers;
	}

	static FVerseCodeModelAccess& GetMutableAccess(FVerseCodeModelClass& Class)
	{
		return Class.Access;
	}

	static FVerseCodeModelAccess& GetMutableConstructorAccess(FVerseCodeModelClass& Class)
	{
		return Class.ConstructorAccess;
	}

	/** Everything the source declares, so every entry is one a save has nothing to do about. */
	static void SetClassSupertypes(FVerseCodeModelClass& Class, TArray<FVerseCodeModelType> SupertypeTypes)
	{
		Class.Supertypes.Reset(SupertypeTypes.Num());
		for (FVerseCodeModelType& SupertypeType : SupertypeTypes)
		{
			Class.Supertypes.Add(FVerseCodeModelSupertype{
				MoveTemp(SupertypeType), EVerseCodeModelWriteIntent::Keep });
		}
	}

	/** What the source writes, so the next save has nothing to do about them. */
	static void SetClassAttributes(FVerseCodeModelClass& Class, TArray<FVerseCodeModelAttribute> Attributes)
	{
		Class.ReleaseAttributeArguments();
		Class.AttributeList.SetFromSource(MoveTemp(Attributes));
		Class.HoldAttributeArguments();
	}

	static const FVerseCodeModelAttributeList& GetClassAttributeList(const FVerseCodeModelClass& Class)
	{
		return Class.AttributeList;
	}

	static void SetClassSourceVersePath(FVerseCodeModelClass& Class, UE::Core::FVersePath SourceVersePath)
	{
		Class.SourceVersePath = MoveTemp(SourceVersePath);
	}

	/** Members' paths follow. SourceVersePath stays: the compiled declaration is found by it. */
	static void RenameClass(FVerseCodeModelClass& Class, const UE::Core::FVersePath& NewVersePath)
	{
		Class.VersePath = NewVersePath;
		for (const TSharedRef<FVerseCodeModelField>& Field : Class.Fields)
		{
			Field->VersePath = MakeChildVersePath(NewVersePath, Field->Name);
		}
		for (const TSharedRef<FVerseCodeModelFunction>& Function : Class.Functions)
		{
			Function->VersePath = MakeChildVersePath(NewVersePath, Function->Name);
		}
	}

	static const TArray<UE::Core::FVersePath>& GetRenamedReferences(const FVerseCodeModelClass& Class)
	{
		return Class.RenamedReferences;
	}

	static void AddRenamedReference(FVerseCodeModelClass& Class, const UE::Core::FVersePath& ProgramVersePath)
	{
		Class.RenamedReferences.AddUnique(ProgramVersePath);
	}

	static void RemoveRenamedReference(FVerseCodeModelClass& Class, const UE::Core::FVersePath& ProgramVersePath)
	{
		Class.RenamedReferences.Remove(ProgramVersePath);
	}

	static void ClearRenamedReferences(FVerseCodeModelClass& Class)
	{
		Class.RenamedReferences.Reset();
	}

	/** False, with nothing changed, for a type naming OldVersePath neither itself nor in an operand. */
	static bool RenameTypeVersePath(FVerseCodeModelType& Type, const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath)
	{
		bool bRenamed = false;
		for (FVerseCodeModelType& Operand : Type.Operands)
		{
			bRenamed |= RenameTypeVersePath(Operand, OldVersePath, NewVersePath);
		}

		if (Type.Kind == EVerseCodeModelTypeKind::Named && Type.VersePath == OldVersePath)
		{
			Type.VersePath = NewVersePath;
			bRenamed = true;
		}

		return bRenamed;
	}

	/**
	 * Type with each of a parametric class's Parameters, as its members' declared types spell them, replaced by the
	 * argument at the same position: `?t` is `?int` where t is given int. A type naming no parameter is returned as it is.
	 */
	static FVerseCodeModelType SubstituteTypeParameters(const FVerseCodeModelType& Type, TConstArrayView<FVerseCodeModelType> Parameters, TConstArrayView<FVerseCodeModelType> Arguments)
	{
		FVerseCodeModelType Terminal = Type;
		Terminal.Formers.Reset();
		Terminal.SubtypeConstraint = EVerseCodeModelSubtypeConstraint::None;

		if (const int32 ParameterIndex = Parameters.IndexOfByKey(Terminal); Arguments.IsValidIndex(ParameterIndex))
		{
			Terminal = Arguments[ParameterIndex];
		}
		else
		{
			for (FVerseCodeModelType& Operand : Terminal.Operands)
			{
				Operand = SubstituteTypeParameters(Operand, Parameters, Arguments);
			}
		}

		// Through the factories, innermost former first, so an array of what became `char` is the string Verse spells it.
		const TConstArrayView<EVerseCodeModelTypeFormer> Formers = Type.GetFormers();
		for (int32 Index = Formers.Num() - 1; Index >= 0; --Index)
		{
			switch (Formers[Index])
			{
			case EVerseCodeModelTypeFormer::Array:
				Terminal = FVerseCodeModelType::ArrayOf(MoveTemp(Terminal));
				continue;

			case EVerseCodeModelTypeFormer::Option:
				Terminal = FVerseCodeModelType::OptionOf(MoveTemp(Terminal));
				continue;

			case EVerseCodeModelTypeFormer::Subtype:
				Terminal = FVerseCodeModelType::SubtypeOf(MoveTemp(Terminal), Type.GetSubtypeConstraint());
				continue;
			}
			checkf(false, TEXT("Unhandled EVerseCodeModelTypeFormer %d"), static_cast<int32>(Formers[Index]));
		}

		return Terminal;
	}

	/** The Original a modified value keeps is moved too, so the move counts as no edit of the value. */
	static bool RenameValueVersePaths(FVerseCodeModelValue& Value, const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath)
	{
		bool bRenamed = RenameTypeVersePath(Value.DeclaredType, OldVersePath, NewVersePath);

		if (FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Value))
		{
			bRenamed |= RenameTypeVersePath(Archetype->InstantiatedType, OldVersePath, NewVersePath);

			// Not counted as a rename of the value, as a prototype's is not: nothing the archetype writes changes with it.
			for (const FVerseCodeModelArchetypeValue::FChild& Child : Archetype->Children)
			{
				if (Child.Omitted.IsValid())
				{
					RenameValueVersePaths(const_cast<FVerseCodeModelValue&>(*Child.Omitted), OldVersePath, NewVersePath);
				}
			}
		}
		else if (FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(&Value); Reference != nullptr && Reference->ReferencedVersePath == OldVersePath)
		{
			Reference->ReferencedVersePath = NewVersePath;
			bRenamed = true;
		}
		else if (FVerseCodeModelAssetValue* Asset = CastNode<FVerseCodeModelAssetValue>(&Value); Asset != nullptr && Asset->TypeVersePath == OldVersePath)
		{
			Asset->TypeVersePath = NewVersePath;
			bRenamed = true;
		}

		if (FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Value))
		{
			// Const only because the prototype is shared by every copy of the array, and every copy declares the same element type.
			bRenamed |= RenameValueVersePaths(const_cast<FVerseCodeModelValue&>(Array->DefaultElement.GetValue()), OldVersePath, NewVersePath);
		}
		else if (FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Value))
		{
			// Const for the same reason as an array's default element.
			bRenamed |= RenameValueVersePaths(const_cast<FVerseCodeModelValue&>(Option->DefaultValue.GetValue()), OldVersePath, NewVersePath);
		}
		else if (FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Value))
		{
			// Const for the same reason as an array's default element.
			bRenamed |= RenameValueVersePaths(const_cast<FVerseCodeModelValue&>(Map->DefaultEntry.GetValue()), OldVersePath, NewVersePath);
		}

		if (FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(&Value))
		{
			for (int32 Index = 0; Index < Composite->GetElementNum(); ++Index)
			{
				if (const TSharedPtr<FVerseCodeModelValue> Element = Composite->GetMutableElementValue(Index).Pin())
				{
					bRenamed |= RenameValueVersePaths(*Element, OldVersePath, NewVersePath);
				}
			}
		}

		if (Value.Original.IsValid())
		{
			bRenamed |= RenameValueVersePaths(const_cast<FVerseCodeModelValue&>(*Value.Original), OldVersePath, NewVersePath);
		}

		return bRenamed;
	}

	/**
	 * Records that the text Archetype is read from writes the member at Name.
	 *
	 * @param Omitted	What the member holds once left out; null for a member with no declared default.
	 */
	static void SetArchetypeMemberInSource(FVerseCodeModelArchetypeValue& Archetype, FName Name, TSharedPtr<const FVerseCodeModelValue> Omitted)
	{
		const int32 Index = Archetype.GetElementIndex(Name);
		if (Index != INDEX_NONE)
		{
			Archetype.Children[Index].bInSource = true;
			Archetype.Children[Index].Omitted = MoveTemp(Omitted);
		}
	}

	/** Records that the class declares no default for the member at Name, so every archetype of it writes the member. */
	static void SetArchetypeMemberRequired(FVerseCodeModelArchetypeValue& Archetype, FName Name)
	{
		const int32 Index = Archetype.GetElementIndex(Name);
		if (Index != INDEX_NONE)
		{
			Archetype.Children[Index].bRequired = true;
		}
	}

	/**
	 * What the members Archetype writes hold once left out, mutable for what respells every value of a type alike: an
	 * archetype's copies share them.
	 */
	static void GetMutableOmittedValues(FVerseCodeModelArchetypeValue& Archetype, TArray<FVerseCodeModelValue*>& OutValues)
	{
		for (const FVerseCodeModelArchetypeValue::FChild& Child : Archetype.Children)
		{
			if (Child.Omitted.IsValid())
			{
				OutValues.Add(const_cast<FVerseCodeModelValue*>(Child.Omitted.Get()));
			}
		}
	}

	/**
	 * The value an array or an option makes its new values from; null for any other value. Mutable for what respells
	 * every value of a type alike, as a rename does: the prototype is shared by every copy of its holder.
	 */
	static FVerseCodeModelValue* GetMutablePrototype(FVerseCodeModelValue& Value)
	{
		if (FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Value))
		{
			return const_cast<FVerseCodeModelValue*>(&Array->DefaultElement.GetValue());
		}
		if (FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Value))
		{
			return const_cast<FVerseCodeModelValue*>(&Option->DefaultValue.GetValue());
		}

		return nullptr;
	}

	static TArray<FVerseCodeModelSupertype>& GetMutableSupertypes(FVerseCodeModelClass& Class)
	{
		return Class.Supertypes;
	}

	static FName GetMemberSourceName(const FVerseCodeModelMember& Member)
	{
		return Member.SourceName;
	}

	static void SetMemberOrigin(FVerseCodeModelMember& Member, EVerseCodeModelMemberOrigin Origin)
	{
		Member.Origin = Origin;
	}

	/** What the source writes, so the next save has nothing to do about them. */
	static void SetMemberAttributes(FVerseCodeModelMember& Member, TArray<FVerseCodeModelAttribute> Attributes)
	{
		Member.ReleaseAttributeArguments();
		Member.AttributeList.SetFromSource(MoveTemp(Attributes));
		Member.HoldAttributeArguments();
	}

	/** What the source states, so the next save has nothing to do about them. */
	static void SetMemberSpecifiers(FVerseCodeModelMember& Member, TArray<EVerseCodeModelMemberSpecifier> Specifiers)
	{
		Member.SourceSpecifiers = Specifiers;
		Member.Specifiers = MoveTemp(Specifiers);
	}

	static bool HasSourceSpecifier(const FVerseCodeModelMember& Member, EVerseCodeModelMemberSpecifier Specifier)
	{
		return Member.SourceSpecifiers.Contains(Specifier);
	}

	static const FVerseCodeModelAttributeList& GetMemberAttributeList(const FVerseCodeModelMember& Member)
	{
		return Member.AttributeList;
	}

	static FVerseCodeModelAccess& GetMutableAccess(FVerseCodeModelMember& Member)
	{
		return Member.Access;
	}

	static void SetMemberOverridden(FVerseCodeModelMember& Member, UE::Core::FVersePath VersePath)
	{
		Member.OverriddenVersePath = MoveTemp(VersePath);
	}

	/** Records the scope whose member list holds Member, or forgets it with null. */
	static void SetMemberOwner(FVerseCodeModelMember& Member, const FVerseCodeModelScope* Owner)
	{
		FVerseCodeModelNode::SetParentNode(Member, Owner);
	}

	static void RenameMember(FVerseCodeModelMember& Member, FName Name)
	{
		Member.Name = Name;
		Member.VersePath = MakeChildVersePath(GetVersePathParent(Member.VersePath), Name);
	}

	/**
	 * RenameMember for a function, whose declaration text spells its name too. An edit of the signature reads that text
	 * back and is refused under any name but the function's, so the text follows the rename.
	 */
	static void RenameFunction(FVerseCodeModelFunction& Function, FName Name)
	{
		RenameMember(Function, Name);
		if (TOptional<FString> RenamedText = Private::RenameFunctionDeclarationText(Function.DeclarationText, Name.ToString()))
		{
			Function.DeclarationText = MoveTemp(*RenamedText);
		}
	}

	static TSharedRef<FVerseCodeModelField> MakeField(
		FName Name,
		UE::Core::FVersePath VersePath,
		TSharedRef<FVerseCodeModelValue> Value)
	{
		return MakeShared<FVerseCodeModelField>(
			FVerseCodeModelField::FPrivateToken{},
			Name,
			MoveTemp(VersePath),
			MoveTemp(Value));
	}

	static TSharedRef<FVerseCodeModelField> MakeAddedField(
		FName Name,
		UE::Core::FVersePath VersePath,
		TSharedRef<FVerseCodeModelValue> Value)
	{
		const TSharedRef<FVerseCodeModelField> Field = MakeField(Name, MoveTemp(VersePath), MoveTemp(Value));
		Field->WriteIntent = EVerseCodeModelWriteIntent::Insert;
		Field->Access.Reset(EVerseCodeModelAccess::Public, true);
		return Field;
	}

	static TArray<TSharedRef<FVerseCodeModelField>>& GetMutableFields(FVerseCodeModelScope& Scope)
	{
		return Scope.Fields;
	}

	/**
	 * Records how many fields this scope's own source declares, which is what a later removal is
	 * measured against.
	 */
	static void MarkFieldsExtracted(FVerseCodeModelScope& Scope)
	{
		Scope.SourceFieldNum = Scope.Fields.Num();
	}

	static EVerseCodeModelWriteIntent GetMemberWriteIntent(const FVerseCodeModelMember& Member)
	{
		return Member.WriteIntent;
	}

	static void SetMemberWriteIntent(FVerseCodeModelMember& Member, EVerseCodeModelWriteIntent WriteIntent)
	{
		Member.WriteIntent = WriteIntent;
	}

	static bool IsFieldTypeChanged(const FVerseCodeModelField& Field)
	{
		return Field.WriteIntent == EVerseCodeModelWriteIntent::Rewrite;
	}

	static bool IsFieldDeclarationKept(const FVerseCodeModelField& Field)
	{
		return Field.WriteIntent == EVerseCodeModelWriteIntent::Keep
			|| Field.WriteIntent == EVerseCodeModelWriteIntent::Rewrite;
	}

	static void SetFieldStorage(FVerseCodeModelField& Field, EVerseCodeModelFieldStorage Storage)
	{
		Field.Storage = Storage;
		Field.SourceStorage = Storage;
	}

	static bool IsFieldStorageChanged(const FVerseCodeModelField& Field)
	{
		return Field.Storage != Field.SourceStorage;
	}

	static bool IsFieldVarInSource(const FVerseCodeModelField& Field)
	{
		return Field.SourceStorage == EVerseCodeModelFieldStorage::Var;
	}

	static FVerseCodeModelAccess& GetMutableVarAccess(FVerseCodeModelField& Field)
	{
		return Field.VarAccess;
	}

	static void SetFieldHasAccessors(FVerseCodeModelField& Field, bool bHasAccessors)
	{
		Field.bHasAccessors = bHasAccessors;
	}

	static void SetFieldInitializer(FVerseCodeModelField& Field, EVerseCodeModelFieldInitializer Initializer)
	{
		Field.Initializer = Initializer;
		Field.SourceInitializer = Initializer;
	}

	static EVerseCodeModelFieldInitializer GetFieldSourceInitializer(const FVerseCodeModelField& Field)
	{
		return Field.SourceInitializer;
	}

	static const FVerseCodeModelClass* FindConcreteImplementorWithoutValue(const FVerseCodeModelField& Field, const FVerseCodeModelField* Ignored)
	{
		return Field.FindConcreteImplementorWithoutValue(Ignored);
	}

	static void ReplaceFieldValue(FVerseCodeModelField& Field, TSharedRef<FVerseCodeModelValue> Value)
	{
		Field.ReplaceValue(MoveTemp(Value));
		Field.Initializer = EVerseCodeModelFieldInitializer::Declared;
	}

	/** Records the declaration an override replaces, so dropping the override can put it back. */
	static void SetFieldOverridden(
		FVerseCodeModelField& Field,
		UE::Core::FVersePath VersePath,
		TSharedRef<FVerseCodeModelValue> Value)
	{
		SetMemberOverridden(Field, MoveTemp(VersePath));
		Field.OverriddenValue = MoveTemp(Value);
	}

	static TSharedPtr<FVerseCodeModelValue> GetFieldOverriddenValue(const FVerseCodeModelField& Field)
	{
		return Field.OverriddenValue;
	}

	static void SetFieldOverriddenValue(FVerseCodeModelField& Field, TSharedRef<FVerseCodeModelValue> Value)
	{
		Field.OverriddenValue = MoveTemp(Value);
	}

	/**
	 * Puts the shadowed declaration's value back, for a field whose own declaration is going away.
	 *
	 * A copy rather than the stashed value itself, so that editing the row cannot disturb what a later
	 * toggle would put back.
	 *
	 * @return False when the shadowed declaration was never recorded, which means this is not an
	 *         override and there is nothing to fall back to.
	 */
	static bool RestoreOverriddenValue(FVerseCodeModelField& Field)
	{
		if (!Field.OverriddenValue.IsValid())
		{
			return false;
		}

		// Here rather than in the caller: only past the check above is the outgoing value certain to be let go,
		// and only before AttachValue does it still have an address to take its runtime edits back through.
		Private::RevertRuntimeWrites(*Field.Value);
		Field.AttachValue(FVerseCodeModelDefaultValue(Field.OverriddenValue.ToSharedRef()).MakeInstance());
		return true;
	}

	static void ResetField(
		FVerseCodeModelField& Field,
		FName Name,
		UE::Core::FVersePath VersePath,
		TSharedRef<FVerseCodeModelValue> Value)
	{
		Field.Reset(Name, MoveTemp(VersePath), MoveTemp(Value));
	}

	static TSharedRef<FVerseCodeModelFunction> MakeFunction(FName Name, UE::Core::FVersePath VersePath)
	{
		return MakeShared<FVerseCodeModelFunction>(FVerseCodeModelFunction::FPrivateToken{}, Name, MoveTemp(VersePath));
	}

	static TSharedRef<FVerseCodeModelFunction> MakeAddedFunction(FName Name, UE::Core::FVersePath VersePath)
	{
		const TSharedRef<FVerseCodeModelFunction> Function = MakeFunction(Name, MoveTemp(VersePath));
		Function->WriteIntent = EVerseCodeModelWriteIntent::Insert;
		Function->Access.Reset(EVerseCodeModelAccess::Public, true);
		return Function;
	}

	static TArray<TSharedRef<FVerseCodeModelFunction>>& GetMutableFunctions(FVerseCodeModelScope& Scope)
	{
		return Scope.Functions;
	}

	static void MarkFunctionsExtracted(FVerseCodeModelScope& Scope)
	{
		Scope.SourceFunctionNum = Scope.Functions.Num();
	}

	static void SetFunctionSignature(FVerseCodeModelFunction& Function, FString Signature)
	{
		Function.Signature = MoveTemp(Signature);
	}

	/**
	 * Reads the texts off a function declaration's syntax tree. bIsNative comes from the caller: the semantic
	 * definition answers it for an extracted function, the program's native attribute for an imported one.
	 */
	static void SetFunctionDeclaration(FVerseCodeModelFunction& Function, const Verse::Vst::Node& DeclarationVst, bool bIsNative)
	{
		const Verse::Vst::Node* ReturnTypeVst = Private::GetFunctionReturnTypeVst(DeclarationVst);

		FVerseCodeModelParsedDeclaration Parsed;
		Parsed.ParametersText = Private::GetFunctionParametersText(DeclarationVst);
		Private::GetFunctionParameters(DeclarationVst, Parsed.Parameters);
		Parsed.ReturnTypeText = ReturnTypeVst != nullptr
			? Private::ToFString(Verse::PrettyPrintVst(ReturnTypeVst->GetSharedSelf())).TrimStartAndEnd()
			: FString();
		Private::GetFunctionCallSpecifiers(DeclarationVst, Parsed.CallSpecifiers);
		Parsed.BodyText = Private::GetFunctionBodyText(DeclarationVst);

		Function.DeclarationText = Private::ToFString(Verse::PrettyPrintVstWithIndent(DeclarationVst.GetSharedSelf())).TrimStartAndEnd();
		Function.Parsed = MoveTemp(Parsed);

		const Verse::Vst::Node* NameVst = Private::GetFunctionNameVst(DeclarationVst);
		Function.Specifiers.Reset();
		if (NameVst != nullptr && NameVst->GetAux().IsValid() && Private::FindIdentifierVst(*NameVst->GetAux(), Private::FinalAttributeName) != nullptr)
		{
			Function.Specifiers.Add(EVerseCodeModelMemberSpecifier::Final);
		}

		// Native first: a <native> declaration has no body either, and would otherwise read as merely missing one.
		if (bIsNative)
		{
			Function.Implementation = EVerseCodeModelFunctionImplementation::Native;
		}
		else if (Private::GetFunctionBodyVst(DeclarationVst) == nullptr)
		{
			Function.Implementation = EVerseCodeModelFunctionImplementation::Missing;
		}
		else
		{
			Function.Implementation = EVerseCodeModelFunctionImplementation::Declared;
		}
	}

	/**
	 * Gives each parameter that SetFunctionDeclaration left Unsupported the type Resolve reads from its text, as a
	 * declaration in the owning class reads it; one Resolve cannot read stays as it is.
	 */
	static void ResolveFunctionParameterTypes(FVerseCodeModelFunction& Function, TFunctionRef<TOptional<FVerseCodeModelType>(const FString&)> Resolve)
	{
		for (FVerseCodeModelFunctionParameter& Parameter : Function.Parsed.Parameters)
		{
			if (Parameter.Type.GetKind() != EVerseCodeModelTypeKind::Unsupported)
			{
				continue;
			}

			const TOptional<FVerseCodeModelType> Type = Resolve(Parameter.Type.GetText());
			if (Type.IsSet() && Type->IsValid())
			{
				Parameter.Type = Type.GetValue();
			}
		}
	}

	static void ResetFunction(FVerseCodeModelFunction& Function, FName Name, UE::Core::FVersePath VersePath)
	{
		Function.Reset(Name, MoveTemp(VersePath));
	}

	/** The body tree the build extracted, or null for a declaration without one. */
	static void SetFunctionBody(FVerseCodeModelFunction& Function, TSharedPtr<FVerseCodeModelBlockExpr> Body)
	{
		Function.SetBody(MoveTemp(Body));
	}

	/** Has the owner take its body tree as edited: rendered, validated and made its body text. False, with the reason logged, when the text does not parse. */
	static bool NotifyBodyEdited(FVerseCodeModelBodyOwner& Owner)
	{
		return Owner.HandleBodyEdited();
	}

	/** NotifyBodyEdited for a tree an expression value holds: the value validates it as an initializer. */
	static bool NotifyExpressionValueEdited(const FVerseCodeModelExpressionValue& Value)
	{
		return Value.HandleExpressionEdited();
	}

	/** Records Parent as the function or block clause holding Body, or forgets it with null. */
	static void SetBodyParent(FVerseCodeModelNode& Body, const FVerseCodeModelNode* Parent)
	{
		FVerseCodeModelNode::SetParentNode(Body, Parent);
	}

	/** The body tree the owner holds, whether GetBody hands it out or withholds it. */
	static const FVerseCodeModelBlockExpr* GetHeldBody(const FVerseCodeModelBodyOwner& Owner)
	{
		return Owner.Body.Get();
	}

	static FVerseCodeModelBlockExpr* GetHeldMutableFunctionBody(FVerseCodeModelFunction& Function)
	{
		return Function.Body.Get();
	}

	/** A block clause the source has as its SourceIndex-th, so the next save has nothing to do about it. */
	static TSharedRef<FVerseCodeModelBlockClause> MakeBlockClause(FString BodyText, int32 SourceIndex)
	{
		const TSharedRef<FVerseCodeModelBlockClause> BlockClause = MakeShared<FVerseCodeModelBlockClause>(FVerseCodeModelBlockClause::FPrivateToken{}, MoveTemp(BodyText));
		BlockClause->SourceIndex = SourceIndex;
		return BlockClause;
	}

	static TSharedRef<FVerseCodeModelBlockClause> MakeAddedBlockClause(FString BodyText)
	{
		const TSharedRef<FVerseCodeModelBlockClause> BlockClause = MakeShared<FVerseCodeModelBlockClause>(FVerseCodeModelBlockClause::FPrivateToken{}, MoveTemp(BodyText));
		BlockClause->WriteIntent = EVerseCodeModelWriteIntent::Insert;
		return BlockClause;
	}

	/** MakeAddedBlockClause with the body as the parser reads and prints BodyText; null, with the reason logged, for text that is not a body. */
	static TSharedPtr<FVerseCodeModelBlockClause> MakeAddedBlockClauseFromText(const FString& BodyText)
	{
		TOptional<FString> Printed = Private::MakeBlockClauseBodyText(BodyText);
		return Printed.IsSet() ? MakeAddedBlockClause(MoveTemp(Printed.GetValue())).ToSharedPtr() : TSharedPtr<FVerseCodeModelBlockClause>();
	}

	/** Back to what the build declares as its SourceIndex-th block clause. The body tree is let go: set the build's with SetBlockClauseBody. */
	static void ResetBlockClause(FVerseCodeModelBlockClause& BlockClause, FString BodyText, int32 SourceIndex)
	{
		BlockClause.BodyText = MoveTemp(BodyText);
		BlockClause.SourceIndex = SourceIndex;
		BlockClause.WriteIntent = EVerseCodeModelWriteIntent::Keep;
		BlockClause.SetBody(nullptr);
	}

	/** The body tree the build extracted. */
	static void SetBlockClauseBody(FVerseCodeModelBlockClause& BlockClause, TSharedPtr<FVerseCodeModelBlockExpr> Body)
	{
		BlockClause.SetBody(MoveTemp(Body));
	}

	/** Records the class whose list holds BlockClause, or forgets it with null. */
	static void SetBlockClauseOwner(FVerseCodeModelBlockClause& BlockClause, const FVerseCodeModelClass* Owner)
	{
		FVerseCodeModelNode::SetParentNode(BlockClause, Owner);
	}

	// The four below make a value in a state it was saved in, through the constructor each class keeps for that.

	static TSharedRef<FVerseCodeModelArchetypeValue> MakeLoadedArchetypeValue(
		FVerseCodeModelType InstantiatedType,
		TArray<FVerseCodeModelArchetypeValue::FChild> Children,
		bool bCanInstantiate,
		FVerseCodeModelType DeclaredType)
	{
		return MakeShared<FVerseCodeModelArchetypeValue>(FVerseCodeModelValue::FLoadedToken{}, MoveTemp(InstantiatedType), MoveTemp(Children), bCanInstantiate, MoveTemp(DeclaredType));
	}

	static TSharedRef<FVerseCodeModelArrayValue> MakeLoadedArrayValue(
		TArray<FVerseCodeModelArrayValue::FElement> Elements,
		FVerseCodeModelDefaultValue DefaultElement,
		int32 SourceElementNum,
		FVerseCodeModelType DeclaredType)
	{
		return MakeShared<FVerseCodeModelArrayValue>(FVerseCodeModelValue::FLoadedToken{}, MoveTemp(Elements), MoveTemp(DefaultElement), SourceElementNum, MoveTemp(DeclaredType));
	}

	static TSharedRef<FVerseCodeModelOptionValue> MakeLoadedOptionValue(
		TSharedPtr<FVerseCodeModelValue> Held,
		FVerseCodeModelDefaultValue DefaultValue,
		bool bHeldSinceConstruction,
		FVerseCodeModelType DeclaredType)
	{
		return MakeShared<FVerseCodeModelOptionValue>(FVerseCodeModelValue::FLoadedToken{}, MoveTemp(Held), MoveTemp(DefaultValue), bHeldSinceConstruction, MoveTemp(DeclaredType));
	}

	static TSharedRef<FVerseCodeModelMapValue> MakeLoadedMapValue(
		TArray<FVerseCodeModelMapValue::FEntry> Entries,
		FVerseCodeModelDefaultValue DefaultEntry,
		int32 SourceEntryNum,
		FVerseCodeModelType DeclaredType)
	{
		return MakeShared<FVerseCodeModelMapValue>(FVerseCodeModelValue::FLoadedToken{}, MoveTemp(Entries), MoveTemp(DefaultEntry), SourceEntryNum, MoveTemp(DeclaredType));
	}

	static TArray<TSharedRef<FVerseCodeModelBlockClause>>& GetMutableBlockClauses(FVerseCodeModelClass& Class)
	{
		return Class.BlockClauses;
	}

	static const TArray<TSharedRef<FVerseCodeModelBlockClause>>& GetBlockClauses(const FVerseCodeModelClass& Class)
	{
		return Class.BlockClauses;
	}

	/** Records how many block clauses the class's own source has, which is what a later removal is measured against. */
	static void MarkBlockClausesExtracted(FVerseCodeModelClass& Class)
	{
		Class.SourceBlockClauseNum = Class.BlockClauses.Num();
	}

	static int32 GetSourceBlockClauseNum(const FVerseCodeModelClass& Class)
	{
		return Class.SourceBlockClauseNum;
	}

	static int32 GetBlockClauseSourceIndex(const FVerseCodeModelBlockClause& BlockClause)
	{
		return BlockClause.SourceIndex;
	}

	/** Where the class's list holds BlockClause; INDEX_NONE when it does not. */
	static int32 FindBlockClauseIndex(const FVerseCodeModelClass& Class, const FVerseCodeModelBlockClause& BlockClause)
	{
		return Class.BlockClauses.IndexOfByPredicate([&BlockClause](const TSharedRef<FVerseCodeModelBlockClause>& Candidate) { return &Candidate.Get() == &BlockClause; });
	}

	/** The body tree the instance holds, whether GetBody hands it out or withholds it. */
	static FVerseCodeModelBlockExpr* GetHeldMutableBlockClauseBody(FVerseCodeModelBlockClause& BlockClause)
	{
		return BlockClause.Body.Get();
	}

	/** The texts of a kept function, read again off its compiled declaration with names respelled. Not an edit: the write intent stays. */
	static void RespellFunction(FVerseCodeModelFunction& Function, const Verse::Vst::Node& RespelledDeclarationVst)
	{
		const bool bWasBodyCurrent = Function.BodyTextOfTree == Function.Parsed.BodyText;
		const Verse::Vst::Node* ReturnTypeVst = Private::GetFunctionReturnTypeVst(RespelledDeclarationVst);

		Function.DeclarationText = Private::ToFString(Verse::PrettyPrintVstWithIndent(RespelledDeclarationVst.GetSharedSelf())).TrimStartAndEnd();
		// The compiled declaration spells the name the source has, and the text the one the function has now: see RenameFunction.
		if (!Function.Name.IsEqual(Function.SourceName, ENameCase::CaseSensitive))
		{
			if (TOptional<FString> RenamedText = Private::RenameFunctionDeclarationText(Function.DeclarationText, Function.Name.ToString()))
			{
				Function.DeclarationText = MoveTemp(*RenamedText);
			}
		}
		Function.Parsed.ParametersText = Private::GetFunctionParametersText(RespelledDeclarationVst);
		Function.Parsed.ReturnTypeText = ReturnTypeVst != nullptr
			? Private::ToFString(Verse::PrettyPrintVst(ReturnTypeVst->GetSharedSelf())).TrimStartAndEnd()
			: FString();
		Function.Parsed.BodyText = Private::GetFunctionBodyText(RespelledDeclarationVst);
		if (bWasBodyCurrent)
		{
			Function.BodyTextOfTree = Function.Parsed.BodyText;
		}
	}

	static void SetBlockClauseWriteIntent(FVerseCodeModelBlockClause& BlockClause, EVerseCodeModelWriteIntent WriteIntent)
	{
		BlockClause.WriteIntent = WriteIntent;
	}

	/** RespellFunction for a kept block clause, whose only text is its body. */
	static void RespellBlockClause(FVerseCodeModelBlockClause& BlockClause, FString RespelledBodyText)
	{
		const bool bWasBodyCurrent = BlockClause.BodyTextOfTree == BlockClause.BodyText;
		BlockClause.BodyText = MoveTemp(RespelledBodyText);
		if (bWasBodyCurrent)
		{
			BlockClause.BodyTextOfTree = BlockClause.BodyText;
		}
	}

	/** Text only, BodyTextOfTree included so the held tree stays current. Not an edit: the write intent stays. */
	static bool RenameBlockClauseReferences(FVerseCodeModelBlockClause& BlockClause, const FString& OldName, const FString& NewName)
	{
		bool bRenamed = Private::ReplaceIdentifier(BlockClause.BodyText, OldName, NewName);
		bRenamed |= Private::ReplaceIdentifier(BlockClause.BodyTextOfTree, OldName, NewName);
		return bRenamed;
	}

	/**
	 * Texts only, BodyTextOfTree included so the held tree stays current. Not an edit: the write intent stays, and a kept
	 * declaration is still reprinted from the compiled syntax.
	 */
	static bool RenameFunctionReferences(FVerseCodeModelFunction& Function, const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath)
	{
		const FString OldName = GetVersePathLeaf(OldVersePath);
		const FString NewName = GetVersePathLeaf(NewVersePath);

		bool bRenamed = false;
		for (FVerseCodeModelFunctionParameter& Parameter : Function.Parsed.Parameters)
		{
			bRenamed |= RenameTypeVersePath(Parameter.Type, OldVersePath, NewVersePath);
		}

		bRenamed |= Private::ReplaceIdentifier(Function.DeclarationText, OldName, NewName);
		bRenamed |= Private::ReplaceIdentifier(Function.Parsed.ParametersText, OldName, NewName);
		bRenamed |= Private::ReplaceIdentifier(Function.Parsed.ReturnTypeText, OldName, NewName);
		bRenamed |= Private::ReplaceIdentifier(Function.Parsed.BodyText, OldName, NewName);
		bRenamed |= Private::ReplaceIdentifier(Function.BodyTextOfTree, OldName, NewName);
		return bRenamed;
	}
};

} // namespace UE::VerseCodeModel
