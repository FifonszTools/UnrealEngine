// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelTools.h"

#include "Api/VerseCodeModelHeld.h"
#include "Api/VerseCodeModelProgram.h"
#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Api/VerseCodeModelText.h"
#include "Api/VerseCodeModelValidation.h"
#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Containers/Set.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelBodyOwner.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Shapes/VerseCodeModelShapes.h"
#include "SourceControlHelpers.h"
#include "VerseEditScope.h"
#include "SolarisLoadCompilerModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelEffect.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelSourceControl.h"
#include "VerseCodeModelToolsTarget.h"
#include "VerseCodeModelTransactionContext.h"
#include "Shapes/VerseShapeEdits.h"

static TOptional<FVerseCodeModelAccessSpecifier> MakeScopedSpecifier(const TArray<FString>& Scopes);
static TOptional<FVerseCodeModelAccessSpecifier> MakeKeywordSpecifier(EVerseCodeModelAccess Access);

/** The code model the tools work on: the one a test points them at, or the editor's. Null outside the editor. */
static FVerseCodeModel* FindCodeModel()
{
	if (const FScopedVerseCodeModelToolsTarget* Target = FScopedVerseCodeModelToolsTarget::Get())
	{
		return &Target->Transactions->GetMutableCodeModel();
	}

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr ? &CodeModelSubsystem->GetMutableCodeModel() : nullptr;
}

/** Records an edit into the editor transaction already open, on the transactions of the code model the tools work on. */
static FVerseEditScope JoinEditTransaction(const UE::Core::FVersePath& ClassVersePath)
{
	if (const FScopedVerseCodeModelToolsTarget* Target = FScopedVerseCodeModelToolsTarget::Get())
	{
		return FVerseEditScope::JoinOpenTransaction(Target->Transactions, ClassVersePath);
	}

	return FVerseEditScope::JoinOpenTransaction(ClassVersePath);
}

namespace VerseCodeModelToolsetPrivate
{

static FVerseCodeModel* GetCodeModel()
{
	FVerseCodeModel* CodeModel = FindCodeModel();
	if (CodeModel == nullptr || !CodeModel->IsProgramAvailable())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("No Verse program has been built yet."));
		return nullptr;
	}

	return CodeModel;
}

static TSharedPtr<FVerseCodeModelClass> FindClass(const FString& ClassVersePath)
{
	const FVerseCodeModel* CodeModel = GetCodeModel();
	if (CodeModel == nullptr)
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel->FindClass(MakeVersePath(ClassVersePath)).Pin();
	if (!Class.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("No class at Verse path '%s'."), *ClassVersePath));
	}

	return Class;
}

static TSharedPtr<FVerseCodeModelVerseModule> FindModule(const FString& ModuleVersePath)
{
	const FVerseCodeModel* CodeModel = GetCodeModel();
	if (CodeModel == nullptr)
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel->FindModule(MakeVersePath(ModuleVersePath)).Pin();
	if (!Module.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("No module at Verse path '%s'."), *ModuleVersePath));
	}
	return Module;
}

/** The class at ScopeVersePath, or the module when the path names one, for the tools that read members of either. */
static TSharedPtr<FVerseCodeModelScope> FindScope(const FString& ScopeVersePath)
{
	const FVerseCodeModel* CodeModel = GetCodeModel();
	if (CodeModel == nullptr)
	{
		return nullptr;
	}

	if (CodeModel->Query().GetVersePathKind(MakeVersePath(ScopeVersePath)) == EVersePathKind::Module)
	{
		return FindModule(ScopeVersePath);
	}

	return FindClass(ScopeVersePath);
}

static TSharedPtr<const FVerseCodeModelField> FindField(const FVerseCodeModelScope& Class, FName FieldName)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (!Field.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' has no member '%s'."), *Class.GetVersePath().ToString(), *FieldName.ToString()));
	}

	return Field;
}

static TSharedPtr<FVerseCodeModelField> FindMutableField(FVerseCodeModelScope& Class, FName FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = Class.GetMutableField(FieldName).Pin();
	if (!Field.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' declares no member '%s'."), *Class.GetVersePath().ToString(), *FieldName.ToString()));
	}

	return Field;
}

static void RaiseNoFunction(const FVerseCodeModelScope& Class, FName FunctionName, const FString& Signature, EVerseCodeModelFieldFilter Filter)
{
	TArray<FString> Candidates;
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions(Filter))
	{
		if (Function->GetName().IsEqual(FunctionName, ENameCase::CaseSensitive))
		{
			Candidates.Add(Function->GetSignature().IsEmpty() ? Function->GetParametersText() : Function->GetSignature());
		}
	}

	const TCHAR* Relation = Filter == EVerseCodeModelFieldFilter::Own ? TEXT("declares") : TEXT("has");
	UKismetSystemLibrary::RaiseScriptError(Candidates.IsEmpty()
		? FString::Printf(TEXT("'%s' %s no function '%s'."), *Class.GetVersePath().ToString(), Relation, *FunctionName.ToString())
		: FString::Printf(TEXT("'%s' %s no one function '%s' for signature '%s'; it has %s."),
			*Class.GetVersePath().ToString(), Relation, *FunctionName.ToString(), *Signature, *FString::Join(Candidates, TEXT(", "))));
}

static TSharedPtr<const FVerseCodeModelFunction> FindFunction(const FVerseCodeModelScope& Class, FName FunctionName, const FString& Signature)
{
	const TSharedPtr<const FVerseCodeModelFunction> Function = Class.GetFunction(FunctionName, Signature).Pin();
	if (!Function.IsValid())
	{
		RaiseNoFunction(Class, FunctionName, Signature, EVerseCodeModelFieldFilter::All);
	}

	return Function;
}

static TSharedPtr<FVerseCodeModelFunction> FindMutableFunction(FVerseCodeModelScope& Class, FName FunctionName, const FString& Signature)
{
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.GetMutableFunction(FunctionName, Signature).Pin();
	if (!Function.IsValid())
	{
		RaiseNoFunction(Class, FunctionName, Signature, EVerseCodeModelFieldFilter::Own);
	}

	return Function;
}

/**
 * Takes one step of a dotted value path into the expression of an initializer held as one: from the expression value
 * itself, or from the expression Expr the path stands on, to a call's argument by its position or an archetype's member
 * by its name. A literal reached that way is the value it holds, which Value is then given, Expr going back to null;
 * any other expression has no value, and the path stands on it for the next step. False when the step names nothing.
 */
static bool StepIntoExpression(TSharedPtr<const FVerseCodeModelValue>& Value, TSharedPtr<const FVerseCodeModelExpr>& Expr, const FString& Step)
{
	if (!Expr.IsValid())
	{
		const TSharedPtr<const FVerseCodeModelExpressionValue> Expression = CastNode<FVerseCodeModelExpressionValue>(Value);
		Expr = Expression.IsValid() ? Expression->GetExpression().Pin() : nullptr;
	}
	Value.Reset();

	TSharedPtr<const FVerseCodeModelExpr> Child;
	if (const FVerseCodeModelInvocationExpr* Call = CastNode<FVerseCodeModelInvocationExpr>(Expr.Get()))
	{
		const TArray<TWeakPtr<const FVerseCodeModelExpr>> Arguments = Call->GetArguments();
		const int32 Index = FCString::Atoi(*Step);
		// Compared as text too: Atoi reads 0 from a name.
		Child = Arguments.IsValidIndex(Index) && FString::FromInt(Index) == Step ? Arguments[Index].Pin() : nullptr;
	}
	else if (const FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(Expr.Get()))
	{
		Child = Archetype->FindArgument(FName(*Step)).Pin();
	}

	Expr.Reset();
	if (!Child.IsValid())
	{
		return false;
	}

	if (const FVerseCodeModelLiteralExpr* Literal = CastNode<FVerseCodeModelLiteralExpr>(Child.Get()))
	{
		Value = Literal->GetValue().Pin();
		return Value.IsValid();
	}

	Expr = Child;
	return true;
}

// The value a dotted path names, read through GetField so inherited members are reachable.
static TSharedPtr<const FVerseCodeModelValue> FindValue(const FVerseCodeModelScope& Class, const FString& ValuePath)
{
	TArray<FString> Steps;
	ValuePath.ParseIntoArray(Steps, TEXT("."), true);

	const TSharedPtr<const FVerseCodeModelField> Field = Steps.IsEmpty() ? nullptr : Class.GetField(FName(*Steps[0])).Pin();
	TSharedPtr<const FVerseCodeModelValue> Value = Field.IsValid() ? Field->GetValue().Pin() : nullptr;
	TSharedPtr<const FVerseCodeModelExpr> Expr;
	for (int32 Index = 1; Index < Steps.Num() && (Value.IsValid() || Expr.IsValid()); ++Index)
	{
		if (const TSharedPtr<const FVerseCodeModelCompositeValue> Composite = CastNode<FVerseCodeModelCompositeValue>(Value))
		{
			Value = Composite->GetElementValueByName(FName(*Steps[Index])).Pin();
		}
		else
		{
			StepIntoExpression(Value, Expr, Steps[Index]);
		}
	}

	if (!Value.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' has no value at '%s'."), *Class.GetVersePath().ToString(), *ValuePath));
	}

	return Value;
}

// Same through GetMutableField, so only the class's own declarations can be written.
static TSharedPtr<FVerseCodeModelValue> FindMutableValue(FVerseCodeModelScope& Class, const FString& ValuePath)
{
	TArray<FString> Steps;
	ValuePath.ParseIntoArray(Steps, TEXT("."), true);

	const TSharedPtr<FVerseCodeModelField> Field = Steps.IsEmpty() ? nullptr : Class.GetMutableField(FName(*Steps[0])).Pin();
	TSharedPtr<FVerseCodeModelValue> Value = Field.IsValid() ? Field->GetMutableValue().Pin() : nullptr;
	TSharedPtr<const FVerseCodeModelExpr> Expr;
	for (int32 Index = 1; Index < Steps.Num() && (Value.IsValid() || Expr.IsValid()); ++Index)
	{
		if (const TSharedPtr<FVerseCodeModelCompositeValue> Composite = CastNode<FVerseCodeModelCompositeValue>(Value))
		{
			Value = Composite->GetMutableElementValueByName(FName(*Steps[Index])).Pin();
		}
		else
		{
			// The expression is the class's own to edit, being under a field GetMutableField handed out.
			TSharedPtr<const FVerseCodeModelValue> Stepped = Value;
			StepIntoExpression(Stepped, Expr, Steps[Index]);
			Value = ConstCastSharedPtr<FVerseCodeModelValue>(Stepped);
		}
	}

	if (!Value.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("'%s' declares no value at '%s'."), *Class.GetVersePath().ToString(), *ValuePath));
	}

	return Value;
}

static bool HasVersePath(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	if (!CodeModel.Query().HasVersePath(VersePath))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Nothing is declared at Verse path '%s'."), *VersePath));
		return false;
	}

	return true;
}

static void RaiseIfFailed(bool bSucceeded, const TCHAR* What, const FString& ClassVersePath, const FString& Subject)
{
	if (!bSucceeded)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Cannot %s '%s' on '%s'."), What, *Subject, *ClassVersePath));
	}
}

/** Raises with the model's reason when the edit was refused, which also puts back what the edit had changed. The scope announces a success. */
static void FinishEdit(FVerseEditScope& ChangeScope, bool bSucceeded, const TCHAR* What, const FString& ClassVersePath, const FString& Subject)
{
	if (!ChangeScope.Check(bSucceeded, FText::GetEmpty()))
	{
		const FString Reason = ChangeScope.GetRefusal().ToString();
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Cannot %s '%s' on '%s': %s"), What, *Subject, *ClassVersePath, *Reason));
	}
}

static void FinishEdit(FVerseEditScope& ChangeScope, const FVerseCodeModelResult& Result, const TCHAR* What, const FString& ClassVersePath, const FString& Subject)
{
	if (!ChangeScope.Check(Result))
	{
		const FString Reason = ChangeScope.GetRefusal().ToString();
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Cannot %s '%s' on '%s': %s"), What, *Subject, *ClassVersePath, *Reason));
	}
}

static TArray<FString> ToStrings(const TArray<UE::Core::FVersePath>& Paths)
{
	TArray<FString> Result;
	Result.Reserve(Paths.Num());
	for (const UE::Core::FVersePath& Path : Paths)
	{
		Result.Add(Path.ToString());
	}

	return Result;
}

static EVerseCodeModelTypeKind ToTypeKind(EVerseCodeModelTypeFormer Former)
{
	switch (Former)
	{
	case EVerseCodeModelTypeFormer::Array:
		return EVerseCodeModelTypeKind::Array;
	case EVerseCodeModelTypeFormer::Option:
		return EVerseCodeModelTypeKind::Option;
	case EVerseCodeModelTypeFormer::Subtype:
		return EVerseCodeModelTypeKind::Subtype;
	}
	checkf(false, TEXT("Unhandled type former %d."), static_cast<int32>(Former));
	return EVerseCodeModelTypeKind::Unsupported;
}

/** Type and the parts its terminal is formed from, appended to OutParts in pre-order. */
static void AppendTypeParts(const FVerseCodeModelType& Type, EVerseCodeModelTypePartRole Role, int32 Parent, TArray<FVerseCodeModelTypeInfo>& OutParts)
{
	// By index: the array grows under the operands, so a reference to this entry would not survive them.
	const int32 PartIndex = OutParts.AddDefaulted();
	{
		FVerseCodeModelTypeInfo& Part = OutParts[PartIndex];
		Part.Role = Role;
		Part.Parent = Parent;
		Part.Text = Type.ToDisplayText();
		Part.Kind = Type.GetKind();
		for (const EVerseCodeModelTypeFormer Former : Type.GetFormers())
		{
			Part.Formers.Add(ToTypeKind(Former));
		}
		Part.TerminalKind = Type.GetTerminalKind();
		Part.TerminalText = Type.GetTerminalDisplayText();
		Part.VersePath = Type.GetVersePath().IsValid() ? Type.GetVersePath().ToString() : FString();
		Part.SubtypeConstraint = Type.GetSubtypeConstraint();
		Part.bIsSupported = Type.IsSupported();
	}

	for (const FVerseCodeModelType& Argument : Type.GetTypeArguments())
	{
		AppendTypeParts(Argument, EVerseCodeModelTypePartRole::TypeArgument, PartIndex, OutParts);
	}
	for (const FVerseCodeModelType& Element : Type.GetElementTypes())
	{
		AppendTypeParts(Element, EVerseCodeModelTypePartRole::TupleElement, PartIndex, OutParts);
	}
	if (Type.GetTerminalKind() == EVerseCodeModelTypeKind::Map)
	{
		AppendTypeParts(Type.GetKeyType(), EVerseCodeModelTypePartRole::MapKey, PartIndex, OutParts);
		AppendTypeParts(Type.GetValueType(), EVerseCodeModelTypePartRole::MapValue, PartIndex, OutParts);
	}
}

static TArray<FVerseCodeModelTypeInfo> MakeTypeStructure(const FVerseCodeModelType& Type)
{
	TArray<FVerseCodeModelTypeInfo> Parts;
	AppendTypeParts(Type, EVerseCodeModelTypePartRole::Declared, INDEX_NONE, Parts);
	return Parts;
}

static FVerseCodeModelAccessInfo MakeAccessInfo(const FVerseCodeModelAccess& Access)
{
	FVerseCodeModelAccessInfo Info;
	Info.Level = Access.GetLevel();
	Info.Text = Access.ToText();
	Info.bIsExplicit = Access.IsExplicit();
	for (const FVerseCodeModelModulePath& Scope : Access.GetScopes())
	{
		Info.Scopes.Add(Scope.GetSpelling());
		Info.ScopeVersePaths.Add(Scope.ToVersePath().ToString());
	}
	Info.SourceLevel = Access.GetSourceLevel();
	Info.bIsExplicitInSource = Access.IsExplicitInSource();
	for (const FVerseCodeModelModulePath& Scope : Access.GetSourceSpecifier().GetScopes())
	{
		Info.SourceScopes.Add(Scope.GetSpelling());
	}
	Info.bIsChanged = Access.IsChanged();
	return Info;
}

static FVerseCodeModelCheckResult MakeCheckResult(const FVerseCodeModelAccessCheck& Check)
{
	FVerseCodeModelCheckResult Result;
	Result.bAllowed = Check.bAllowed;
	Result.bUnverified = Check.bUnverified;
	Result.Reason = Check.Reason;
	return Result;
}

/** VersePath as a path the model's view declares something at; invalid with a script error raised when it names nothing. */
static UE::Core::FVersePath FindDeclaredVersePath(const FVerseCodeModel& CodeModel, const FString& VersePath)
{
	const UE::Core::FVersePath Path = MakeVersePath(VersePath);
	if (!Path.IsValid() || CodeModel.Query().GetVersePathKind(Path) == EVersePathKind::Unknown)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Nothing is declared at Verse path '%s'."), *VersePath));
		return UE::Core::FVersePath();
	}
	return Path;
}

/** A Validation check between two paths, each of which has to name something. */
static FVerseCodeModelCheckResult CheckBetween(const FString& ContextVersePath, const FString& TargetVersePath,
	FVerseCodeModelAccessCheck (FVerseCodeModelValidation::*Check)(const UE::Core::FVersePath&, const UE::Core::FVersePath&) const)
{
	const FVerseCodeModel* CodeModel = GetCodeModel();
	if (CodeModel == nullptr)
	{
		return FVerseCodeModelCheckResult();
	}
	const UE::Core::FVersePath Context = FindDeclaredVersePath(*CodeModel, ContextVersePath);
	const UE::Core::FVersePath Target = Context.IsValid() ? FindDeclaredVersePath(*CodeModel, TargetVersePath) : UE::Core::FVersePath();
	if (!Target.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}
	return MakeCheckResult((CodeModel->Validation().*Check)(Context, Target));
}

/** TypeText as a type, parsed in the class's scope; unset with a script error raised for text that is not one. */
static TOptional<FVerseCodeModelType> ParseTypeOrRaise(const FVerseCodeModelScope& Class, const FString& TypeText)
{
	TOptional<FVerseCodeModelType> Type = FindCodeModel()->Text().ParseType(TypeText, Class.GetVersePath());
	if (!Type.IsSet() || !Type->IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not a type the class can name."), *TypeText));
		return TOptional<FVerseCodeModelType>();
	}
	return Type;
}

static TArray<FVerseCodeModelAttributeInfo> MakeAttributeInfos(TConstArrayView<FVerseCodeModelAttribute> Attributes)
{
	TArray<FVerseCodeModelAttributeInfo> Infos;
	for (const FVerseCodeModelAttribute& Attribute : Attributes)
	{
		FVerseCodeModelAttributeInfo& Info = Infos.AddDefaulted_GetRef();
		Info.VersePath = Attribute.VersePath.ToString();
		Info.ClassVersePath = Attribute.ClassVersePath.IsValid() ? Attribute.ClassVersePath.ToString() : FString();
		Info.bHasArgument = Attribute.Argument.IsSet();
		Info.Argument = Attribute.Argument.Get(FString()).TrimQuotes();
		// Displayed rather than exported: the arguments hang off the attribute, not under a class node, which the export needs.
		if (Attribute.Value.IsValid())
		{
			Info.ArgumentsText = Attribute.Value->ToDisplayString();
		}
	}
	return Infos;
}

static FVerseCodeModelFieldInfo MakeFieldInfo(const FVerseCodeModel& CodeModel, const FVerseCodeModelScope& Scope, const FVerseCodeModelField& Field)
{
	FVerseCodeModelFieldInfo Info;
	Info.Name = Field.GetName().ToString();
	Info.VersePath = Field.GetVersePath().ToString();
	Info.Access = Field.GetAccess().GetLevel();
	Info.AccessInfo = MakeAccessInfo(Field.GetAccess());
	Info.Storage = Field.GetStorage();
	Info.Origin = Field.GetOrigin();
	const FVerseCodeModelClass* Class = CastNode<FVerseCodeModelClass>(&Scope);
	Info.bIsInherited = Class != nullptr && Class->IsFieldInherited(Field.GetName());
	Info.bIsModified = Field.IsModified();
	Info.bIsDeclarationRemoved = Field.IsDeclarationRemoved();
	Info.SourceVersePath = Field.GetSourceVersePath().IsValid() ? Field.GetSourceVersePath().ToString() : FString();
	Info.VarAccessInfo = MakeAccessInfo(Field.GetVarAccess());
	Info.bHasAccessors = Field.HasAccessors();
	Info.bHasInitializer = Field.GetInitializer() == EVerseCodeModelFieldInitializer::Declared;
	Info.AttributeInfos = MakeAttributeInfos(Field.GetAttributes());
	Info.OverriddenVersePath = Field.GetOverriddenVersePath().IsValid() ? Field.GetOverriddenVersePath().ToString() : FString();
	Info.bIsOverridePending = Field.IsOverridePending();
	if (const TSharedPtr<const FVerseCodeModelValue> Value = Field.GetValue().Pin())
	{
		Info.DeclaredTypeText = Value->GetDeclaredType().ToDisplayText();
		Info.DeclaredTypeKind = Value->GetDeclaredType().GetKind();
		Info.DeclaredTypeVersePath = Value->GetDeclaredType().GetVersePath().ToString();
		Info.DeclaredTypeStructure = MakeTypeStructure(Value->GetDeclaredType());
		if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Value.Get()))
		{
			Info.ArchetypeClassVersePath = Archetype->GetTypeVersePath().ToString();
		}
		Info.ValueText = Value->ExportVerseText().Get(FString());
	}

	for (const FVerseCodeModelAttribute& Attribute : Field.GetAttributes())
	{
		if (Attribute.VersePath.ToString().EndsWith(TEXT("/category")) && Attribute.Argument.IsSet())
		{
			Info.Category = Attribute.Argument.GetValue().TrimQuotes();
			break;
		}
	}

	return Info;
}

static FVerseCodeModelFunctionInfo MakeFunctionInfo(const FVerseCodeModelScope& Class, const FVerseCodeModelFunction& Function)
{
	FVerseCodeModelFunctionInfo Info;
	Info.Name = Function.GetName().ToString();
	Info.VersePath = Function.GetVersePath().ToString();
	Info.Signature = Function.GetSignature();
	Info.ParametersText = Function.GetParametersText();
	for (const FVerseCodeModelFunctionParameter& Parameter : Function.GetParameters())
	{
		FVerseCodeModelParameterInfo& ParameterInfo = Info.Parameters.AddDefaulted_GetRef();
		ParameterInfo.Name = Parameter.Name;
		ParameterInfo.TypeText = Parameter.Type.ToDisplayText();
		ParameterInfo.TypeKind = Parameter.Type.GetKind();
		ParameterInfo.TypeTerminalKind = Parameter.Type.GetTerminalKind();
		ParameterInfo.TypeVersePath = Parameter.Type.GetVersePath().ToString();
		ParameterInfo.TypeStructure = MakeTypeStructure(Parameter.Type);
	}
	Info.ReturnTypeText = Function.GetReturnTypeText();
	Info.BodyText = Function.GetBodyText();
	Info.CallSpecifiers = Function.GetCallSpecifiers();
	Info.Implementation = Function.GetImplementation();
	Info.Access = Function.GetAccess().GetLevel();
	Info.AccessInfo = MakeAccessInfo(Function.GetAccess());
	Info.AttributeInfos = MakeAttributeInfos(Function.GetAttributes());
	Info.OverriddenVersePath = Function.GetOverriddenVersePath().IsValid() ? Function.GetOverriddenVersePath().ToString() : FString();
	Info.Origin = Function.GetOrigin();
	Info.bIsInherited = !Class.GetFunctions().ContainsByPredicate(
		[&Function](const TSharedRef<const FVerseCodeModelFunction>& Own)
		{
			return &*Own == &Function;
		});
	Info.bIsFinal = Function.IsFinal();
	Info.bIsModified = Function.IsModified();
	return Info;
}

static EVerseCodeModelBuildState ToBuildState(EVerseCodeModelState State)
{
	switch (State)
	{
	case EVerseCodeModelState::Available:
		return EVerseCodeModelBuildState::Available;
	case EVerseCodeModelState::Building:
		return EVerseCodeModelBuildState::Building;
	case EVerseCodeModelState::LastBuildFailed:
		return EVerseCodeModelBuildState::LastBuildFailed;
	}
	checkf(false, TEXT("Unhandled code model state %d."), static_cast<int32>(State));
	return EVerseCodeModelBuildState::Building;
}

/** The compiler whose builds the tools' code model follows: the target's, null when it names none, or the editor's. */
static TSharedPtr<FVerseCodeModelCompiler> FindCompiler()
{
	if (const FScopedVerseCodeModelToolsTarget* Target = FScopedVerseCodeModelToolsTarget::Get())
	{
		return Target->Compiler;
	}
	return FVerseCodeModelCompiler::MakeEditor();
}
/** A refusal the model gave as an FVerseCodeModelResult: never unverified, the refusal's text as the reason. */
static FVerseCodeModelCheckResult MakeCheckResult(const FVerseCodeModelResult& Check)
{
	FVerseCodeModelCheckResult Result;
	Result.bAllowed = Check.bOk;
	Result.Reason = Check.bOk ? FString() : Check.Reason.ToString();
	return Result;
}

static FVerseCodeModelCheckResult MakeRefusedCheck(const FString& Reason)
{
	FVerseCodeModelCheckResult Result;
	Result.Reason = Reason;
	return Result;
}

/** A keyword level a check was given, or unset with OutRefusal saying why not: scoped names its modules through the scoped checks. */
static TOptional<FVerseCodeModelAccessSpecifier> MakeKeywordSpecifierForCheck(EVerseCodeModelAccess Access, const TCHAR* ScopedCheckName, FString& OutRefusal)
{
	if (Access == EVerseCodeModelAccess::Scoped || Access >= EVerseCodeModelAccess::Count)
	{
		OutRefusal = FString::Printf(TEXT("'%s' names modules: ask %s."), LexToString(Access), ScopedCheckName);
		return TOptional<FVerseCodeModelAccessSpecifier>();
	}
	return FVerseCodeModelAccessSpecifier(Access);
}

/** A scoped level over the modules a check was given, or unset with OutRefusal saying why not. */
static TOptional<FVerseCodeModelAccessSpecifier> MakeScopedSpecifierForCheck(const TArray<FString>& Scopes, FString& OutRefusal)
{
	TArray<FVerseCodeModelModulePath> ModulePaths;
	if (Scopes.IsEmpty() || !FVerseCodeModelModulePath::MakeEach(Scopes, ModulePaths))
	{
		OutRefusal = Scopes.IsEmpty()
			? FString(TEXT("A scoped level names at least one module."))
			: FString::Printf(TEXT("'%s' is not a list of Verse paths."), *FString::Join(Scopes, TEXT(", ")));
		return TOptional<FVerseCodeModelAccessSpecifier>();
	}
	return FVerseCodeModelAccessSpecifier(MoveTemp(ModulePaths));
}

/** ArgumentsText as the arguments of an attribute of the class at AttributeClassVersePath, read in Class's scope; null with OutRefusal saying why not. */
static TSharedPtr<FVerseCodeModelValue> ParseAttributeArguments(const FVerseCodeModel& CodeModel, const FVerseCodeModelScope& Class, const UE::Core::FVersePath& AttributeClassVersePath, const FString& ArgumentsText, FString& OutRefusal)
{
	TSharedPtr<FVerseCodeModelValue> Arguments = CodeModel.Text().ParseValue(ArgumentsText, FVerseCodeModelType::Named(AttributeClassVersePath), Class.GetVersePath());
	if (!Arguments.IsValid())
	{
		OutRefusal = FString::Printf(TEXT("'%s' is not an archetype of '%s'."), *ArgumentsText, *AttributeClassVersePath.ToString());
	}
	return Arguments;
}

/** The value a dotted path names under Root, Root itself for an empty path; null with a script error raised when it names none. */
static TSharedPtr<FVerseCodeModelValue> FindMutableValueUnder(const TSharedRef<FVerseCodeModelValue>& Root, const FString& ValuePath, const FString& WhereText)
{
	TArray<FString> Steps;
	ValuePath.ParseIntoArray(Steps, TEXT("."), true);

	TSharedPtr<FVerseCodeModelValue> Value = Root;
	for (int32 Index = 0; Index < Steps.Num() && Value.IsValid(); ++Index)
	{
		const TSharedPtr<FVerseCodeModelCompositeValue> Composite = CastNode<FVerseCodeModelCompositeValue>(Value);
		Value = Composite.IsValid() ? Composite->GetMutableElementValueByName(FName(*Steps[Index])).Pin() : nullptr;
	}

	if (!Value.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s has no value at '%s'."), *WhereText, *ValuePath));
	}
	return Value;
}

/** The member at MemberVersePath, a field or a function, as the class declaring it has it; null with a script error raised when there is none. */
static TSharedPtr<const FVerseCodeModelMember> FindMemberAt(const FVerseCodeModel& CodeModel, const FString& MemberVersePath, const FString& Signature)
{
	const UE::Core::FVersePath VersePath = MakeVersePath(MemberVersePath);
	TSharedPtr<const FVerseCodeModelMember> Member = CodeModel.FindField(VersePath).Pin();
	if (!Member.IsValid())
	{
		Member = CodeModel.FindFunction(VersePath, Signature).Pin();
	}
	if (!Member.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("No field or function at Verse path '%s'%s."), *MemberVersePath,
			Signature.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" for signature '%s'"), *Signature)));
	}
	return Member;
}

/**
 * Writes an `@attribute` on Member from the tools' ArgumentsText: empty for `@name`, a string literal for `@name("...")`, an
 * archetype of the attribute class for `@name{...}`, read in Class's scope.
 */
static FVerseCodeModelResult AddMemberAttribute(const FVerseCodeModel& CodeModel, const FVerseCodeModelScope& Class, FVerseCodeModelMember& Member, const FString& AttributeVersePath, const FString& ArgumentsText)
{
	const UE::Core::FVersePath AttributePath = MakeVersePath(AttributeVersePath);
	if (ArgumentsText.IsEmpty() || ArgumentsText.StartsWith(TEXT("\"")))
	{
		// The member's AddAttribute of a name does not check it against the program, since it may name a constructor; an
		// attribute class it names is checked here, as CanAddFieldAttribute checks it, so the check and the edit agree.
		if (CodeModel.Query().GetVersePathKind(AttributePath) == EVersePathKind::Class)
		{
			const FVerseCodeModelResult Check = Member.CanAddAttribute(AttributePath);
			if (!Check)
			{
				return Check;
			}
		}
		return Member.AddAttribute(AttributePath, ArgumentsText.IsEmpty() ? TOptional<FString>() : TOptional<FString>(ArgumentsText.TrimQuotes()));
	}

	FString Refusal;
	const TSharedPtr<FVerseCodeModelValue> Arguments = ParseAttributeArguments(CodeModel, Class, AttributePath, ArgumentsText, Refusal);
	return Arguments.IsValid() ? Member.AddAttribute(AttributePath, Arguments.ToSharedRef()).ToResult() : FVerseCodeModelResult::Refused(FText::FromString(Refusal));
}

/** Whether AddMemberAttribute would take the attribute; the `@name("...")` form unverified, its constructor being unknown to the model until a build. */
static FVerseCodeModelCheckResult CheckMemberAttribute(const FVerseCodeModel& CodeModel, const FVerseCodeModelScope& Class, const FVerseCodeModelMember& Member, const UE::Core::FVersePath& AttributeVersePath, const FString& ArgumentsText)
{
	if (ArgumentsText.StartsWith(TEXT("\"")) && CodeModel.Query().GetVersePathKind(AttributeVersePath) != EVersePathKind::Class)
	{
		FVerseCodeModelCheckResult Unverified;
		Unverified.bAllowed = true;
		Unverified.bUnverified = true;
		Unverified.Reason = FString::Printf(TEXT("'%s' is written with a string argument through its constructor, which the next Verse build checks."), *AttributeVersePath.ToString());
		return Unverified;
	}

	const FVerseCodeModelCheckResult Check = MakeCheckResult(Member.CanAddAttribute(AttributeVersePath));
	FString Refusal;
	if (Check.bAllowed && !ArgumentsText.IsEmpty() && !ArgumentsText.StartsWith(TEXT("\"")) && !ParseAttributeArguments(CodeModel, Class, AttributeVersePath, ArgumentsText, Refusal).IsValid())
	{
		return MakeRefusedCheck(Refusal);
	}
	return Check;
}

/** Writes ValueText at ValuePath inside the arguments of Member's attribute of that class, as SetValue writes a member's value. */
static void SetMemberAttributeValue(FVerseEditScope& ChangeScope, const FVerseCodeModel& CodeModel, FVerseCodeModelMember& Member, const FString& OwnerText, const FString& AttributeClassVersePath, const FString& ValuePath, const FString& ValueText)
{
	const TSharedPtr<FVerseCodeModelValue> Arguments = Member.GetMutableAttributeValue(MakeVersePath(AttributeClassVersePath)).Pin();
	if (!Arguments.IsValid())
	{
		FinishEdit(ChangeScope, FVerseCodeModelResult::Refused(FText::FromString(FString::Printf(TEXT("it has no attribute of '%s' with arguments."), *AttributeClassVersePath))),
			TEXT("set the arguments of attribute"), OwnerText, AttributeClassVersePath);
		return;
	}

	const TSharedPtr<FVerseCodeModelValue> Value = FindMutableValueUnder(Arguments.ToSharedRef(), ValuePath, FString::Printf(TEXT("The attribute '%s' of '%s'"), *AttributeClassVersePath, *OwnerText));
	if (!Value.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return;
	}

	FinishEdit(ChangeScope, Value->ImportVerseText(ValueText), TEXT("set the attribute value at"), OwnerText, ValuePath);
}

/** What the value tools report of Value: its kind and type, its Verse text, its parts and what it names. */
static FVerseCodeModelValueInfo MakeValueInfo(const FVerseCodeModel& CodeModel, const FVerseCodeModelValue& Value)
{
	FVerseCodeModelValueInfo Info;
	Info.Kind = Value.GetNodeKind();
	Info.DeclaredTypeText = Value.GetDeclaredType().ToDisplayText();
	Info.DeclaredTypeKind = Value.GetDeclaredType().GetKind();
	Info.DeclaredTypeVersePath = Value.GetDeclaredType().GetVersePath().ToString();
	Info.DeclaredTypeStructure = MakeTypeStructure(Value.GetDeclaredType());
	if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Value))
	{
		Info.ArchetypeClassVersePath = Archetype->GetTypeVersePath().ToString();
	}
	if (const FVerseCodeModelRationalValue* Rational = CastNode<FVerseCodeModelRationalValue>(&Value))
	{
		Info.Numerator = Rational->GetValue().Numerator;
		Info.Denominator = Rational->GetValue().Denominator;
	}

	Info.ValueText = Value.ExportVerseText().Get(FString());

	Info.bIsModified = Value.IsModified();
	if (const FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(&Value))
	{
		for (int32 Index = 0; Index < Composite->GetElementNum(); ++Index)
		{
			Info.ElementNames.Add(Composite->GetElementName(Index).ToString());
		}
	}
	if (const FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Value))
	{
		Info.ElementKind = Array->GetDefaultElement().GetNodeKind();
	}
	else if (const FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Value))
	{
		Info.ElementKind = Option->GetDefaultValue().GetNodeKind();
	}
	else if (const FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Value))
	{
		Info.ElementKind = Map->GetDefaultEntry().GetNodeKind();
	}

	Info.bIsEdited = Value.IsEdited();
	Info.DisplayText = Value.ToDisplayString();
	if (const TSharedPtr<const FVerseCodeModelValue>& Original = Value.GetOriginal())
	{
		Info.OriginalDisplayText = Original->ToDisplayString();
	}
	if (const FVerseCodeModelAssetValue* Asset = CastNode<FVerseCodeModelAssetValue>(&Value))
	{
		Info.AssetClassVersePath = Asset->GetTypeVersePath().ToString();
		Info.AssetObjectPath = Asset->GetObjectPath();
	}
	if (const FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(&Value))
	{
		Info.ReferencedVersePath = Reference->GetReferencedVersePath().IsValid() ? Reference->GetReferencedVersePath().ToString() : FString();
	}
	if (const FVerseCodeModelExpressionValue* Expression = CastNode<FVerseCodeModelExpressionValue>(&Value))
	{
		if (const TSharedPtr<const FVerseCodeModelExpr> Expr = Expression->GetExpression().Pin())
		{
			Info.ExpressionText = Expr->ToVerseText();
		}
		const UE::Core::FVersePath Named = Expression->GetNamedDefinitionVersePath();
		Info.NamedDefinitionVersePath = Named.IsValid() ? Named.ToString() : FString();
	}
	if (const FVerseCodeModelUnsupportedValue* Unsupported = CastNode<FVerseCodeModelUnsupportedValue>(&Value))
	{
		Info.AstNodeName = Unsupported->GetAstNodeName();
	}

	return Info;
}

/** The value at ValuePath as an expression initializer; null with a script error raised for one the model holds otherwise. */
static TSharedPtr<FVerseCodeModelExpressionValue> FindMutableExpressionValue(FVerseCodeModelScope& Class, const FString& ValuePath)
{
	const TSharedPtr<FVerseCodeModelValue> Value = FindMutableValue(Class, ValuePath);
	const TSharedPtr<FVerseCodeModelExpressionValue> Expression = CastNode<FVerseCodeModelExpressionValue>(Value);
	if (Value.IsValid() && !Expression.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not an initializer the model holds as an expression: SetValue writes it."), *ValuePath));
	}
	return Expression;
}

/** Whether Value, and everything it holds, can be written from scratch as Verse source. */
static bool CanInstantiate(const FVerseCodeModelValue& Value)
{
	if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Value))
	{
		return Archetype->CanInstantiate();
	}
	if (const FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Value))
	{
		return Array->CanInstantiate();
	}
	if (const FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Value))
	{
		return Option->CanInstantiate();
	}
	if (const FVerseCodeModelTupleValue* Tuple = CastNode<FVerseCodeModelTupleValue>(&Value))
	{
		return Tuple->CanInstantiate();
	}
	if (const FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Value))
	{
		return Map->CanInstantiate();
	}
	return !Value.IsA<FVerseCodeModelUnsupportedValue>() && !Value.IsA<FVerseCodeModelUnknownDefaultValue>();
}

static FVerseCodeModelClassInfo MakeClassInfo(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Class)
{
	FVerseCodeModelClassInfo Info;
	Info.VersePath = Class.GetVersePath().ToString();
	Info.SourceFilePath = CodeModel.Source().GetClassSourceFilePath(Class.GetVersePath());
	Info.Kind = Class.GetClassKind();
	Info.bCanInstantiate = Class.CanInstantiate();
	Info.bIsSourceEditable = CodeModel.Source().IsSourceTextEditable(Class.GetVersePath());
	Info.bHasSourceFileOnDisk = !Info.SourceFilePath.IsEmpty() && IFileManager::Get().FileExists(*Info.SourceFilePath);
	for (const FVerseCodeModelAttribute& Attribute : Class.GetAttributes())
	{
		Info.Attributes.Add(Attribute.ClassVersePath.ToString());
	}
	Info.AttributeInfos = MakeAttributeInfos(Class.GetAttributes());
	Info.SourceVersePath = Class.GetSourceVersePath().IsValid() ? Class.GetSourceVersePath().ToString() : FString();
	Info.bIsDeclarationAdded = Class.IsDeclarationAdded();
	Info.bIsDeclarationRemoved = Class.IsDeclarationRemoved();
	Info.Authorship = Class.GetAuthorship();
	Info.bIsModified = Class.IsModified();
	Info.Access = Class.GetAccess().GetLevel();
	Info.bIsAccessExplicit = Class.GetAccess().IsExplicit();
	for (const FVerseCodeModelModulePath& Scope : Class.GetAccess().GetScopes())
	{
		Info.AccessScopes.Add(Scope.GetSpelling());
	}
	Info.AccessInfo = MakeAccessInfo(Class.GetAccess());
	Info.bIsConstructorAccessExplicit = Class.GetConstructorAccess().IsExplicit();
	Info.ConstructorAccessInfo = MakeAccessInfo(Class.GetConstructorAccess());
	Info.ConstructorAccess = Info.bIsConstructorAccessExplicit ? Class.GetConstructorAccess().GetLevel() : Class.GetAccess().GetLevel();
	Info.Specifiers = Class.GetSpecifiers();
	Info.Effects = Class.GetEffects().ToArray();
	for (const FVerseCodeModelSupertype& Supertype : Class.GetSupertypes())
	{
		if (!Supertype.IsRemoved())
		{
			Info.Supertypes.Add(Supertype.GetVersePath().ToString());
			Info.SupertypeTexts.Add(Supertype.Type.ToDisplayText());
		}
	}

	return Info;
}

} // namespace VerseCodeModelToolsetPrivate

bool UVerseCodeModelTools::IsProgramAvailable()
{
	const FVerseCodeModel* CodeModel = FindCodeModel();
	return CodeModel != nullptr && CodeModel->IsProgramAvailable();
}

FVerseCodeModelBuildInfo UVerseCodeModelTools::GetBuildInfo()
{
	using namespace VerseCodeModelToolsetPrivate;

	FVerseCodeModelBuildInfo Info;
	const FVerseCodeModel* CodeModel = FindCodeModel();
	if (CodeModel == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("There is no Verse code model outside the editor."));
		return Info;
	}

	Info.State = ToBuildState(CodeModel->GetState());
	Info.ProgramGeneration = CodeModel->GetProgramGeneration();

	const TSharedPtr<FVerseCodeModelCompiler> Compiler = FindCompiler();
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler.IsValid() ? Compiler->GetProgram().Pin() : nullptr;
	if (Program.IsValid())
	{
		Info.bHasProgram = true;
		Info.bSucceeded = Program->Succeeded();
		for (const FVerseCodeModelDiagnostic& Diagnostic : Program->GetDiagnostics())
		{
			FVerseCodeModelDiagnosticInfo& DiagnosticInfo = Info.Diagnostics.AddDefaulted_GetRef();
			DiagnosticInfo.Path = Diagnostic.Path;
			DiagnosticInfo.Line = Diagnostic.Line;
			DiagnosticInfo.Column = Diagnostic.Column;
			DiagnosticInfo.StartLine = Diagnostic.Range.StartLine;
			DiagnosticInfo.StartColumn = Diagnostic.Range.StartColumn;
			DiagnosticInfo.EndLine = Diagnostic.Range.EndLine;
			DiagnosticInfo.EndColumn = Diagnostic.Range.EndColumn;
			DiagnosticInfo.Message = Diagnostic.Message;
			DiagnosticInfo.bIsError = Diagnostic.bIsError;
		}
	}

	return Info;
}

bool UVerseCodeModelTools::ProgramHasVersePath(const FString& VersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	return CodeModel != nullptr && CodeModel->Program().HasVersePath(MakeVersePath(VersePath));
}

FVerseCodeModelClassInfo UVerseCodeModelTools::GetHeldClassInfo(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = FindCodeModel();
	if (CodeModel == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("There is no Verse code model outside the editor."));
		return FVerseCodeModelClassInfo();
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel->Held().FindClass(MakeVersePath(ClassVersePath)).Pin();
	return Class.IsValid() ? MakeClassInfo(*CodeModel, *Class) : FVerseCodeModelClassInfo();
}

void UVerseCodeModelTools::DiscardEdits()
{
	FVerseCodeModel* CodeModel = FindCodeModel();
	if (CodeModel == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("There is no Verse code model outside the editor."));
		return;
	}

	// Not joined to the editor transaction: the undo entries of the edits it drops no longer apply once it has run.
	const FVerseCodeModelResult Discarded = CodeModel->DiscardEdits();
	if (!Discarded)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Cannot discard the edits: %s"), *Discarded.Reason.ToString()));
	}
}
void UVerseCodeModelTools::RequestVerseBuild()
{
	if (!ISolarisLoadCompilerModule::IsLoaded())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("The Verse compiler module is not loaded."));
		return;
	}

	ISolarisLoadCompilerModule::Get().ScheduleBuild();
}

EVersePathKind UVerseCodeModelTools::GetVersePathKind(const FString& VersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	return CodeModel != nullptr ? CodeModel->Query().GetVersePathKind(MakeVersePath(VersePath)) : EVersePathKind::Unknown;
}

TArray<FString> UVerseCodeModelTools::ListClasses(const FString& RootVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<UE::Core::FVersePath> Paths;
	if (const FVerseCodeModel* CodeModel = GetCodeModel())
	{
		if (RootVersePath.IsEmpty())
		{
			CodeModel->Query().GatherAllClassVersePaths(Paths);
		}
		else
		{
			CodeModel->Query().GatherClassVersePaths(MakeVersePath(RootVersePath), Paths);
		}
	}

	return ToStrings(Paths);
}

TArray<FString> UVerseCodeModelTools::ListClassesWithAttribute(const FString& AttributeClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<UE::Core::FVersePath> Paths;
	if (const FVerseCodeModel* CodeModel = GetCodeModel())
	{
		CodeModel->Query().GatherClassVersePathsWithAttribute(MakeVersePath(AttributeClassVersePath), Paths);
	}

	return ToStrings(Paths);
}

FVerseCodeModelModuleInfo UVerseCodeModelTools::GetModuleInfo(const FString& ModuleVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	FVerseCodeModelModuleInfo Info;
	if (const TSharedPtr<FVerseCodeModelVerseModule> Module = FindModule(ModuleVersePath))
	{
		Info.VersePath = Module->GetVersePath().ToString();
		for (const UE::Core::FVersePath& Submodule : Module->GetSubmoduleVersePaths())
		{
			Info.Submodules.Add(Submodule.ToString());
		}
		for (const UE::Core::FVersePath& Class : Module->GetClassVersePaths())
		{
			Info.Classes.Add(Class.ToString());
		}
		Info.bIsEditable = Module->IsEditable();
		for (const TSharedRef<const FVerseCodeModelField>& Field : Module->GetFields())
		{
			Info.Fields.Add(Field->GetVersePath().ToString());
		}
		for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module->GetFunctions())
		{
			Info.Functions.Add(Function->GetVersePath().ToString());
		}
		Info.bIsModified = Module->IsModified();
	}
	return Info;
}

TArray<FString> UVerseCodeModelTools::GetModuleClassesDerivedFrom(const FString& ModuleVersePath, const FString& SupertypeVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<FString> Paths;
	if (const TSharedPtr<FVerseCodeModelVerseModule> Module = FindModule(ModuleVersePath))
	{
		for (const TSharedRef<FVerseCodeModelClass>& Class : Module->GetClassesDerivedFrom(MakeVersePath(SupertypeVersePath)))
		{
			Paths.Add(Class->GetVersePath().ToString());
		}
	}
	return Paths;
}

FVerseCodeModelClassInfo UVerseCodeModelTools::GetClassInfo(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	return Class.IsValid() ? MakeClassInfo(*FindCodeModel(), *Class) : FVerseCodeModelClassInfo();
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanRewriteAccess(EVerseCodeModelAccess Access)
{
	FVerseCodeModelCheckResult Check;
	Check.bAllowed = FVerseCodeModelAccess::CanRewrite(Access);
	if (!Check.bAllowed)
	{
		Check.Reason = FString::Printf(TEXT("A save never writes '%s': a declaration that states it keeps it, and none is given it."), LexToString(Access));
	}
	return Check;
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanRead(const FString& ContextVersePath, const FString& TargetVersePath)
{
	return VerseCodeModelToolsetPrivate::CheckBetween(ContextVersePath, TargetVersePath, &FVerseCodeModelValidation::CanRead);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanWrite(const FString& ContextVersePath, const FString& TargetVersePath)
{
	return VerseCodeModelToolsetPrivate::CheckBetween(ContextVersePath, TargetVersePath, &FVerseCodeModelValidation::CanWrite);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanConstruct(const FString& ContextVersePath, const FString& TargetVersePath)
{
	return VerseCodeModelToolsetPrivate::CheckBetween(ContextVersePath, TargetVersePath, &FVerseCodeModelValidation::CanConstruct);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanInherit(const FString& ClassVersePath, const FString& SupertypeVersePath)
{
	return VerseCodeModelToolsetPrivate::CheckBetween(ClassVersePath, SupertypeVersePath, &FVerseCodeModelValidation::CanInherit);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanOverride(const FString& ClassVersePath, const FString& MemberVersePath)
{
	return VerseCodeModelToolsetPrivate::CheckBetween(ClassVersePath, MemberVersePath, &FVerseCodeModelValidation::CanOverride);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanApplyAttribute(const FString& TargetVersePath, const FString& AttributeClassVersePath)
{
	return VerseCodeModelToolsetPrivate::CheckBetween(TargetVersePath, AttributeClassVersePath, &FVerseCodeModelValidation::CanApplyAttribute);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanApplyMemberAttribute(const FString& ClassVersePath, EVerseCodeModelNodeKind MemberKind, const FString& AttributeClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	const UE::Core::FVersePath Class = CodeModel != nullptr ? FindDeclaredVersePath(*CodeModel, ClassVersePath) : UE::Core::FVersePath();
	const UE::Core::FVersePath Attribute = CodeModel != nullptr && Class.IsValid() ? FindDeclaredVersePath(*CodeModel, AttributeClassVersePath) : UE::Core::FVersePath();
	return CodeModel != nullptr && Attribute.IsValid() ? MakeCheckResult(CodeModel->Validation().CanApplyMemberAttribute(Class, MemberKind, Attribute)) : FVerseCodeModelCheckResult();
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanAddBlockClause(const FString& ClassVersePath, const FString& BodyText, int32 Index)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	const int32 BlockClauseNum = Class->GetBlockClauses().Num();
	if (Index < -1 || Index > BlockClauseNum)
	{
		FVerseCodeModelCheckResult Refused;
		Refused.Reason = FString::Printf(TEXT("%d is not a block clause position of '%s', which has %d; -1 adds one last."), Index, *ClassVersePath, BlockClauseNum);
		return Refused;
	}

	return MakeCheckResult(FindCodeModel()->Validation().CanAddBlockClause(Class->GetVersePath()));
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanStateClassEffects(const TArray<EVerseCodeModelEffect>& Effects)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	return CodeModel != nullptr ? MakeCheckResult(CodeModel->Validation().CanStateClassEffects(FVerseCodeModelEffectSet(Effects))) : FVerseCodeModelCheckResult();
}

TArray<FString> UVerseCodeModelTools::GetSupertypes(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<UE::Core::FVersePath> Paths;
	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FindCodeModel()->Query().GatherSupertypes(Class->GetVersePath(), Paths);
	}

	return ToStrings(Paths);
}

TArray<FString> UVerseCodeModelTools::GetImplementors(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<UE::Core::FVersePath> Paths;
	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FindCodeModel()->Query().GatherImplementors(Class->GetVersePath(), Paths);
	}

	return ToStrings(Paths);
}

TArray<FString> UVerseCodeModelTools::GetSavedWith(const FString& VersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<UE::Core::FVersePath> Paths;
	if (const TSharedPtr<FVerseCodeModelScope> Scope = FindScope(VersePath))
	{
		FindCodeModel()->Query().GatherSavedWith(Scope->GetVersePath(), Paths);
	}

	return ToStrings(Paths);
}

TArray<FString> UVerseCodeModelTools::GetReferenceCandidates(const FString& ClassVersePath, const FString& TypeText)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<UE::Core::FVersePath> Paths;
	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TOptional<FVerseCodeModelType> Type = Class.IsValid() ? ParseTypeOrRaise(*Class, TypeText) : TOptional<FVerseCodeModelType>();
	if (Type.IsSet())
	{
		FindCodeModel()->Query().GatherReferenceCandidates(*Type, Paths);
	}

	return ToStrings(Paths);
}

TArray<FString> UVerseCodeModelTools::GetConstantCandidates(const FString& ClassVersePath, const FString& TypeText)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<UE::Core::FVersePath> Paths;
	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TOptional<FVerseCodeModelType> Type = Class.IsValid() ? ParseTypeOrRaise(*Class, TypeText) : TOptional<FVerseCodeModelType>();
	if (Type.IsSet())
	{
		FindCodeModel()->Query().GatherConstantCandidates(*Type, Class->GetVersePath(), Paths);
	}

	return ToStrings(Paths);
}

TArray<FString> UVerseCodeModelTools::GetAttributeCandidates(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<UE::Core::FVersePath> Paths;
	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FindCodeModel()->Query().GatherAttributeCandidates(Class->GetVersePath(), Paths);
	}

	return ToStrings(Paths);
}

TArray<FVerseCodeModelFieldInfo> UVerseCodeModelTools::GetFields(const FString& ClassVersePath, EVerseCodeModelFieldFilter Filter)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<FVerseCodeModelFieldInfo> Result;
	if (const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath))
	{
		const FVerseCodeModel& CodeModel = *FindCodeModel();
		for (const TSharedRef<const FVerseCodeModelField>& Field : Class->GetFields(Filter))
		{
			Result.Add(MakeFieldInfo(CodeModel, *Class, *Field));
		}
	}

	return Result;
}

FVerseCodeModelFieldInfo UVerseCodeModelTools::GetFieldInfo(const FString& FieldVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	const TSharedPtr<FVerseCodeModelField> Field = CodeModel != nullptr ? CodeModel->FindField(MakeVersePath(FieldVersePath)).Pin() : nullptr;
	const FVerseCodeModelScope* Class = Field.IsValid() ? Field->GetOwningScope() : nullptr;
	if (CodeModel == nullptr || Class == nullptr)
	{
		if (CodeModel != nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("No field at Verse path '%s'."), *FieldVersePath));
		}
		return FVerseCodeModelFieldInfo();
	}

	return MakeFieldInfo(*CodeModel, *Class, *Field);
}

FVerseCodeModelMemberNameInfo UVerseCodeModelTools::GetMemberNameInfo(const FString& ClassVersePath, FName Name)
{
	using namespace VerseCodeModelToolsetPrivate;

	FVerseCodeModelMemberNameInfo Info;
	if (const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath))
	{
		Info.bIsDeclaredOwn = Class->IsNameDeclared(Name, EVerseCodeModelFieldFilter::Own);
		Info.bIsDeclared = Class->IsNameDeclared(Name, EVerseCodeModelFieldFilter::All);
		Info.bIsAmbiguous = Class->IsNameAmbiguous(Name);
	}
	return Info;
}

void UVerseCodeModelTools::SetFieldVarAccess(const FString& ClassVersePath, FName FieldName, EVerseCodeModelAccess Access)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Field.IsValid() ? MakeKeywordSpecifier(Access) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Field->SetVarAccess(Specifier.GetValue()), TEXT("change the var access of"), ClassVersePath, FieldName.ToString());
	}
}

void UVerseCodeModelTools::SetFieldVarScopedAccess(const FString& ClassVersePath, FName FieldName, const TArray<FString>& Scopes)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Field.IsValid() ? MakeScopedSpecifier(Scopes) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Field->SetVarAccess(Specifier.GetValue()), TEXT("change the var access of"), ClassVersePath, FieldName.ToString());
	}
}

void UVerseCodeModelTools::ClearFieldVarAccess(const FString& ClassVersePath, FName FieldName)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	if (const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr)
	{
		FinishEdit(ChangeScope, Field->ClearVarAccess(), TEXT("clear the var access of"), ClassVersePath, FieldName.ToString());
	}
}

void UVerseCodeModelTools::AddFieldAttribute(const FString& ClassVersePath, FName FieldName, const FString& AttributeVersePath, const FString& ArgumentsText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	if (const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr)
	{
		FinishEdit(ChangeScope, AddMemberAttribute(*FindCodeModel(), *Class, *Field, AttributeVersePath, ArgumentsText), TEXT("add the attribute"), ClassVersePath, FString::Printf(TEXT("%s to %s"), *AttributeVersePath, *FieldName.ToString()));
	}
}

void UVerseCodeModelTools::RemoveFieldAttribute(const FString& ClassVersePath, FName FieldName, const FString& AttributeVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	if (const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr)
	{
		FinishEdit(ChangeScope, Field->RemoveAttribute(MakeVersePath(AttributeVersePath)), TEXT("remove the attribute"), ClassVersePath, FString::Printf(TEXT("%s from %s"), *AttributeVersePath, *FieldName.ToString()));
	}
}

void UVerseCodeModelTools::SetFieldAttributeValue(const FString& ClassVersePath, FName FieldName, const FString& AttributeClassVersePath, const FString& ValuePath, const FString& ValueText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	if (const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr)
	{
		SetMemberAttributeValue(ChangeScope, *FindCodeModel(), *Field, FString::Printf(TEXT("%s/%s"), *ClassVersePath, *FieldName.ToString()), AttributeClassVersePath, ValuePath, ValueText);
	}
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetFieldStorage(const FString& ClassVersePath, FName FieldName, EVerseCodeModelFieldStorage Storage)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	return Field.IsValid() ? MakeCheckResult(Field->CanSetStorage(Storage)) : FVerseCodeModelCheckResult();
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetFieldAccess(const FString& ClassVersePath, FName FieldName, EVerseCodeModelAccess Access)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	if (!Field.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	FString Refusal;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = MakeKeywordSpecifierForCheck(Access, TEXT("CanSetFieldScopedAccess"), Refusal);
	return Specifier.IsSet() ? MakeCheckResult(Field->CanSetAccess(*Specifier)) : MakeRefusedCheck(Refusal);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetFieldScopedAccess(const FString& ClassVersePath, FName FieldName, const TArray<FString>& Scopes)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	if (!Field.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	FString Refusal;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = MakeScopedSpecifierForCheck(Scopes, Refusal);
	return Specifier.IsSet() ? MakeCheckResult(Field->CanSetAccess(*Specifier)) : MakeRefusedCheck(Refusal);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanAddFieldAttribute(const FString& ClassVersePath, FName FieldName, const FString& AttributeVersePath, const FString& ArgumentsText)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	const UE::Core::FVersePath Attribute = Field.IsValid() ? FindDeclaredVersePath(*FindCodeModel(), AttributeVersePath) : UE::Core::FVersePath();
	return Attribute.IsValid() ? CheckMemberAttribute(*FindCodeModel(), *Class, *Field, Attribute, ArgumentsText) : FVerseCodeModelCheckResult();
}

FString UVerseCodeModelTools::GetFieldText(const FString& ClassVersePath, FName FieldName)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelField> Field = Class.IsValid() ? FindField(*Class, FieldName) : nullptr;
	return Field.IsValid() ? Field->ExportVerseText().Get(FString()) : FString();
}

FString UVerseCodeModelTools::GetValueText(const FString& ClassVersePath, const FString& ValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelValue> Value = Class.IsValid() ? FindValue(*Class, ValuePath) : nullptr;
	return Value.IsValid() ? Value->ExportVerseText().Get(FString()) : FString();
}

bool UVerseCodeModelTools::CanImportValueText(const FString& ClassVersePath, const FString& ValuePath, const FString& Text)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelValue> Value = Class.IsValid() ? FindValue(*Class, ValuePath) : nullptr;
	return Value.IsValid() && Value->CanImportVerseText(Text);
}

bool UVerseCodeModelTools::CanImportMemberText(const FString& ClassVersePath, const FString& Text)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<const FVerseCodeModelScope> Scope = FindScope(ClassVersePath);
	if (!Scope.IsValid())
	{
		return false;
	}

	const FVerseCodeModelClass* Class = CastNode<FVerseCodeModelClass>(Scope.Get());
	return Scope->CanImportFieldVerseText(Text) || Scope->CanImportFunctionVerseText(Text) || (Class != nullptr && Class->CanImportMembersVerseText(Text));
}

FVerseCodeModelValueInfo UVerseCodeModelTools::GetValueInfo(const FString& ClassVersePath, const FString& ValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelValue> Value = Class.IsValid() ? FindValue(*Class, ValuePath) : nullptr;
	return Value.IsValid() ? MakeValueInfo(*FindCodeModel(), *Value) : FVerseCodeModelValueInfo();
}
FVerseCodeModelValueInfo UVerseCodeModelTools::ParseValueText(const FString& ClassVersePath, const FString& TypeText, const FString& ValueText)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TOptional<FVerseCodeModelType> Type = Class.IsValid() ? ParseTypeOrRaise(*Class, TypeText) : TOptional<FVerseCodeModelType>();
	if (!Type.IsSet())
	{
		return FVerseCodeModelValueInfo();
	}

	const FVerseCodeModel& CodeModel = *FindCodeModel();
	const TSharedPtr<FVerseCodeModelValue> Value = CodeModel.Text().ParseValue(ValueText, *Type, Class->GetVersePath());
	if (!Value.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not a value of '%s'."), *ValueText, *TypeText));
		return FVerseCodeModelValueInfo();
	}
	return MakeValueInfo(CodeModel, *Value);
}

FString UVerseCodeModelTools::InsertArrayElement(const FString& ClassVersePath, const FString& ValuePath, int32 Index)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelArrayValue> Array = CastNode<FVerseCodeModelArrayValue>(Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr);
	if (!Array.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("insert an element into"), ClassVersePath, ValuePath);
		return FString();
	}

	const FVerseCodeModelResult Inserted = Array->InsertElement(Index).ToResult();
	FinishEdit(ChangeScope, Inserted, TEXT("insert an element into"), ClassVersePath, ValuePath);
	return Inserted ? FString::Printf(TEXT("%s.%s"), *ValuePath, *Array->GetElementName(Index).ToString()) : FString();
}

void UVerseCodeModelTools::MoveArrayElement(const FString& ClassVersePath, const FString& ElementValuePath, int32 ToIndex)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	FString ArrayPath;
	FString ElementName;
	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelArrayValue> Array = Class.IsValid() && ElementValuePath.Split(TEXT("."), &ArrayPath, &ElementName, ESearchCase::CaseSensitive, ESearchDir::FromEnd)
		? CastNode<FVerseCodeModelArrayValue>(FindMutableValue(*Class, ArrayPath))
		: nullptr;
	if (!Array.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("move the array element"), ClassVersePath, ElementValuePath);
		return;
	}

	FinishEdit(ChangeScope, Array->MoveElement(Array->GetElementIndex(FName(*ElementName)), ToIndex), TEXT("move the array element"), ClassVersePath, ElementValuePath);
}

FString UVerseCodeModelTools::InsertMapEntry(const FString& ClassVersePath, const FString& ValuePath, int32 Index)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelMapValue> Map = CastNode<FVerseCodeModelMapValue>(Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr);
	if (!Map.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("insert an entry into"), ClassVersePath, ValuePath);
		return FString();
	}

	const FVerseCodeModelResult Inserted = Map->InsertEntry(Index).ToResult();
	FinishEdit(ChangeScope, Inserted, TEXT("insert an entry into"), ClassVersePath, ValuePath);
	return Inserted ? FString::Printf(TEXT("%s.%s"), *ValuePath, *Map->GetElementName(Index).ToString()) : FString();
}

void UVerseCodeModelTools::MoveMapEntry(const FString& ClassVersePath, const FString& EntryValuePath, int32 ToIndex)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	FString MapPath;
	FString EntryName;
	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelMapValue> Map = Class.IsValid() && EntryValuePath.Split(TEXT("."), &MapPath, &EntryName, ESearchCase::CaseSensitive, ESearchDir::FromEnd)
		? CastNode<FVerseCodeModelMapValue>(FindMutableValue(*Class, MapPath))
		: nullptr;
	if (!Map.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("move the map entry"), ClassVersePath, EntryValuePath);
		return;
	}

	FinishEdit(ChangeScope, Map->MoveEntry(Map->GetElementIndex(FName(*EntryName)), ToIndex), TEXT("move the map entry"), ClassVersePath, EntryValuePath);
}

void UVerseCodeModelTools::RenameArchetypeMember(const FString& ClassVersePath, const FString& MemberValuePath, FName NewName)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	FString ArchetypePath;
	FString MemberName;
	const TSharedPtr<FVerseCodeModelClass> Class = MemberValuePath.Split(TEXT("."), &ArchetypePath, &MemberName, ESearchCase::CaseSensitive, ESearchDir::FromEnd) ? FindClass(ClassVersePath) : nullptr;
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Class.IsValid() ? FindMutableValue(*Class, ArchetypePath) : nullptr);
	// The model's rename takes any name; one the archetype initializes already would make two of a member.
	const bool bNameFree = Archetype.IsValid() && Archetype->GetElementIndex(NewName) == INDEX_NONE;
	FinishEdit(ChangeScope, bNameFree && Archetype->RenameMember(FName(*MemberName), NewName), TEXT("rename the archetype member"), ClassVersePath, MemberValuePath);
}

void UVerseCodeModelTools::SetAssetObjectPath(const FString& ClassVersePath, const FString& ValuePath, const FString& ObjectPath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelAssetValue> Asset = CastNode<FVerseCodeModelAssetValue>(Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr);
	FinishEdit(ChangeScope, Asset.IsValid() ? Asset->SetObjectPath(ObjectPath) : FVerseCodeModelResult::Refused(FText::FromString(TEXT("the value is not an asset."))), TEXT("set the object of"), ClassVersePath, ValuePath);
}

void UVerseCodeModelTools::SetReferencedVersePath(const FString& ClassVersePath, const FString& ValuePath, const FString& DefinitionVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelReferenceValue> Reference = CastNode<FVerseCodeModelReferenceValue>(Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr);
	const UE::Core::FVersePath Definition = Reference.IsValid() ? FindDeclaredVersePath(*FindCodeModel(), DefinitionVersePath) : UE::Core::FVersePath();
	if (Reference.IsValid() && !Definition.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return;
	}
	FinishEdit(ChangeScope, Reference.IsValid() ? Reference->SetReferencedVersePath(Definition) : FVerseCodeModelResult::Refused(FText::FromString(TEXT("the value is not a reference."))), TEXT("set the definition named by"), ClassVersePath, ValuePath);
}

void UVerseCodeModelTools::SetValueExpression(const FString& ClassVersePath, const FString& ValuePath, const FString& ExpressionText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelExpressionValue> Expression = Class.IsValid() ? FindMutableExpressionValue(*Class, ValuePath) : nullptr;
	if (!Expression.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return;
	}

	const FVerseCodeModelResult Initializer = FVerseCodeModelExpressionValue::CheckInitializerText(ExpressionText);
	const TSharedPtr<FVerseCodeModelExpr> Parsed = Initializer ? FVerseCodeModelExpr::ParseExprText(ExpressionText) : nullptr;
	FinishEdit(ChangeScope, Parsed.IsValid() ? Expression->SetExpression(Parsed.ToSharedRef()) : Initializer, TEXT("set the expression of"), ClassVersePath, ValuePath);
}

void UVerseCodeModelTools::NameValueDefinition(const FString& ClassVersePath, const FString& ValuePath, const FString& DefinitionVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelExpressionValue> Expression = Class.IsValid() ? FindMutableExpressionValue(*Class, ValuePath) : nullptr;
	if (!Expression.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return;
	}
	FinishEdit(ChangeScope, Expression->NameDefinition(MakeVersePath(DefinitionVersePath)), TEXT("name a constant at"), ClassVersePath, ValuePath);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanInstantiateValue(const FString& ClassVersePath, const FString& ValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelValue> Value = Class.IsValid() ? FindValue(*Class, ValuePath) : nullptr;
	if (!Value.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	FVerseCodeModelCheckResult Check;
	Check.bAllowed = CanInstantiate(*Value);
	if (!Check.bAllowed)
	{
		Check.Reason = FString::Printf(TEXT("'%s' holds what Verse source cannot write from scratch: a class that cannot be instantiated, a value the model has no form for, or a default it does not know."), *ValuePath);
	}
	return Check;
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetValueExpression(const FString& ClassVersePath, const FString& ValuePath, const FString& ExpressionText)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelValue> Value = Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr;
	if (!Value.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	const FVerseCodeModelExpressionValue* Expression = CastNode<FVerseCodeModelExpressionValue>(Value.Get());
	if (Expression == nullptr)
	{
		return MakeRefusedCheck(FString::Printf(TEXT("'%s' is not an initializer the model holds as an expression: SetValue writes it."), *ValuePath));
	}

	const FVerseCodeModelResult Initializer = FVerseCodeModelExpressionValue::CheckInitializerText(ExpressionText);
	const TSharedPtr<FVerseCodeModelExpr> Parsed = Initializer ? FVerseCodeModelExpr::ParseExprText(ExpressionText) : nullptr;
	return Parsed.IsValid() ? MakeCheckResult(Expression->CanSetExpression(*Parsed)) : MakeCheckResult(Initializer);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanNameValueDefinition(const FString& ClassVersePath, const FString& ValuePath, const FString& DefinitionVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelValue> Value = Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr;
	if (!Value.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	const FVerseCodeModelExpressionValue* Expression = CastNode<FVerseCodeModelExpressionValue>(Value.Get());
	return Expression != nullptr
		? MakeCheckResult(Expression->CanNameDefinition(MakeVersePath(DefinitionVersePath)))
		: MakeRefusedCheck(FString::Printf(TEXT("'%s' is not an initializer the model holds as an expression."), *ValuePath));
}

FString UVerseCodeModelTools::GetClassText(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	return Class.IsValid() ? FindCodeModel()->Text().ExportClassText(Class->GetVersePath()) : FString();
}

FString UVerseCodeModelTools::GetClassDeclarationText(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	FString Text;
	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		RaiseIfFailed(FindCodeModel()->Text().BuildClassDeclarationText(Class->GetVersePath(), Text),
			TEXT("build the declaration of"), ClassVersePath, ClassVersePath);
	}

	return Text;
}

FString UVerseCodeModelTools::GetSourceText(const FString& VersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	const UE::Core::FVersePath Path = MakeVersePath(VersePath);
	return CodeModel != nullptr && HasVersePath(*CodeModel, Path) ? CodeModel->Source().GetSourceText(Path) : FString();
}

FVerseCodeModelTextRangeInfo UVerseCodeModelTools::GetClassDeclarationRange(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	FVerseCodeModelTextRangeInfo Info;
	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FVerseCodeModelTextRange Range;
		Info.bIsFound = FindCodeModel()->Source().FindClassDeclarationRange(Class->GetVersePath(), Range);
		if (Info.bIsFound)
		{
			Info.StartLine = Range.StartLine;
			Info.StartColumn = Range.StartColumn;
			Info.EndLine = Range.EndLine;
			Info.EndColumn = Range.EndColumn;
		}
	}
	return Info;
}

void UVerseCodeModelTools::SaveSourceText(const FString& ClassVersePath, const FString& SourceText)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return;
	}

	FVerseCodeModel& CodeModel = *FindCodeModel();
	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(Class->GetVersePath());
	if (FilePath.IsEmpty() || !CodeModel.Source().IsSourceTextEditable(Class->GetVersePath()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("The source of '%s' may not be written by hand."), *ClassVersePath));
		return;
	}

	if (!CodeModel.Source().SaveSourceText(FilePath, SourceText))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Could not write '%s'. See the Output Log."), *FilePath));
	}
}

FString UVerseCodeModelTools::GetClassNameFromText(const FString& ClassText)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	return CodeModel != nullptr ? CodeModel->Text().GetClassNameFromText(ClassText) : FString();
}

FString UVerseCodeModelTools::SpellReference(const FString& ClassVersePath, const FString& TargetVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const UE::Core::FVersePath Target = Class.IsValid() ? FindDeclaredVersePath(*FindCodeModel(), TargetVersePath) : UE::Core::FVersePath();
	if (!Target.IsValid())
	{
		return FString();
	}
	return FindCodeModel()->Text().SpellReference(Target, Class->GetVersePath()).Get(FString());
}

FString UVerseCodeModelTools::PreviewClassSource(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	FString SourceText;
	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		if (Class->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated)
		{
			RaiseIfFailed(FindCodeModel()->Text().BuildClassDeclarationText(Class->GetVersePath(), SourceText),
				TEXT("build the declaration of"), ClassVersePath, ClassVersePath);
		}
		else
		{
			RaiseIfFailed(FindCodeModel()->Source().RegenerateClassSourceText(Class->GetVersePath(), SourceText),
				TEXT("build the source of"), ClassVersePath, ClassVersePath);
		}
	}

	return SourceText;
}

FString UVerseCodeModelTools::PrintAst(const FString& VersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	const UE::Core::FVersePath Path = MakeVersePath(VersePath);
	return CodeModel != nullptr && HasVersePath(*CodeModel, Path) ? CodeModel->Debug().PrintAst(Path) : FString();
}

FString UVerseCodeModelTools::PrintVst(const FString& VersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	const UE::Core::FVersePath Path = MakeVersePath(VersePath);
	return CodeModel != nullptr && HasVersePath(*CodeModel, Path) ? CodeModel->Debug().PrintVst(Path) : FString();
}

void UVerseCodeModelTools::AddClass(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	FVerseCodeModel* CodeModel = GetCodeModel();
	if (CodeModel == nullptr)
	{
		return;
	}

	FinishEdit(ChangeScope, CodeModel->AddClass(MakeVersePath(ClassVersePath)).ToResult(), TEXT("add class"), ClassVersePath, ClassVersePath);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanAddModule(const FString& ModuleVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	return CodeModel != nullptr ? MakeCheckResult(CodeModel->CanAddModule(MakeVersePath(ModuleVersePath))) : FVerseCodeModelCheckResult();
}

void UVerseCodeModelTools::AddModule(const FString& ModuleVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		if (const TVerseCodeModelNodeResult<FVerseCodeModelVerseModule> Added = CodeModel->AddModule(MakeVersePath(ModuleVersePath)); !Added.IsValid())
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Could not add module '%s': %s"), *ModuleVersePath, *Added.Reason.ToString()));
		}
	}
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanRemoveModule(const FString& ModuleVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	return CodeModel != nullptr ? MakeCheckResult(CodeModel->CanRemoveModule(MakeVersePath(ModuleVersePath))) : FVerseCodeModelCheckResult();
}

void UVerseCodeModelTools::RemoveModule(const FString& ModuleVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		if (const FVerseCodeModelResult Removed = CodeModel->RemoveModule(MakeVersePath(ModuleVersePath)); !Removed)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Could not remove module '%s': %s"), *ModuleVersePath, *Removed.Reason.ToString()));
		}
	}
}

void UVerseCodeModelTools::RemoveModuleCascading(const FString& ModuleVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		if (const FVerseCodeModelResult Removed = CodeModel->RemoveModuleCascading(MakeVersePath(ModuleVersePath)); !Removed)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Could not remove module '%s' with what it declares: %s"), *ModuleVersePath, *Removed.Reason.ToString()));
		}
	}
}

void UVerseCodeModelTools::RestoreRemovedModule(const FString& ModuleVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		if (const TVerseCodeModelNodeResult<FVerseCodeModelVerseModule> Restored = CodeModel->RestoreRemovedModule(MakeVersePath(ModuleVersePath)); !Restored.IsValid())
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Could not restore module '%s': %s"), *ModuleVersePath, *Restored.Reason.ToString()));
		}
	}
}
void UVerseCodeModelTools::RemoveClass(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	// The model does not announce a class it takes out: the scope captures it by being opened on it.
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		FinishEdit(ChangeScope, CodeModel->RemoveClass(MakeVersePath(ClassVersePath)), TEXT("remove class"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::RestoreRemovedClass(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		FinishEdit(ChangeScope, CodeModel->RestoreRemovedClass(MakeVersePath(ClassVersePath)).ToResult(), TEXT("restore class"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::AuthorClass(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->Author(), TEXT("author class"), ClassVersePath, ClassVersePath);
	}
}

TArray<FString> UVerseCodeModelTools::RenameOverridesOf(const FString& ClassVersePath, const FString& MemberVersePath, FName OldName, FName NewName, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	TArray<FString> Renamed;
	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelMember> Member = Class.IsValid() ? FindMemberAt(*FindCodeModel(), MemberVersePath, Signature) : nullptr;
	if (!Member.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return Renamed;
	}

	for (const TSharedRef<FVerseCodeModelMember>& Override : Class->RenameOverridesOf(*Member, OldName, NewName))
	{
		Renamed.Add(Override->GetVersePath().ToString());
	}
	FinishEdit(ChangeScope, true, TEXT("rename the overrides of"), ClassVersePath, MemberVersePath);
	return Renamed;
}

void UVerseCodeModelTools::AddClassAttribute(const FString& ClassVersePath, const FString& AttributeClassVersePath, const FString& ArgumentsText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return;
	}

	const UE::Core::FVersePath AttributeVersePath = MakeVersePath(AttributeClassVersePath);
	if (ArgumentsText.IsEmpty())
	{
		FinishEdit(ChangeScope, Class->AddAttribute(AttributeVersePath), TEXT("add the attribute"), ClassVersePath, AttributeClassVersePath);
		return;
	}

	FString Refusal;
	const TSharedPtr<FVerseCodeModelValue> Arguments = ParseAttributeArguments(*FindCodeModel(), *Class, AttributeVersePath, ArgumentsText, Refusal);
	FinishEdit(ChangeScope,
		Arguments.IsValid() ? Class->AddAttribute(AttributeVersePath, Arguments.ToSharedRef()).ToResult() : FVerseCodeModelResult::Refused(FText::FromString(Refusal)),
		TEXT("add the attribute"), ClassVersePath, AttributeClassVersePath);
}

void UVerseCodeModelTools::RemoveClassAttribute(const FString& ClassVersePath, const FString& AttributeClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->RemoveAttribute(MakeVersePath(AttributeClassVersePath)), TEXT("remove the attribute"), ClassVersePath, AttributeClassVersePath);
	}
}

void UVerseCodeModelTools::SetClassAttributeValue(const FString& ClassVersePath, const FString& AttributeClassVersePath, const FString& ValuePath, const FString& ValueText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return;
	}

	const TSharedPtr<FVerseCodeModelValue> Arguments = Class->GetMutableAttributeValue(MakeVersePath(AttributeClassVersePath)).Pin();
	if (!Arguments.IsValid())
	{
		FinishEdit(ChangeScope, FVerseCodeModelResult::Refused(FText::FromString(FString::Printf(TEXT("the class has no attribute of '%s' with arguments."), *AttributeClassVersePath))),
			TEXT("set the arguments of attribute"), ClassVersePath, AttributeClassVersePath);
		return;
	}

	const TSharedPtr<FVerseCodeModelValue> Value = FindMutableValueUnder(Arguments.ToSharedRef(), ValuePath, FString::Printf(TEXT("The attribute '%s' of '%s'"), *AttributeClassVersePath, *ClassVersePath));
	if (!Value.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return;
	}

	FinishEdit(ChangeScope, Value->ImportVerseText(ValueText), TEXT("set the attribute value at"), ClassVersePath, ValuePath);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetClassAccess(const FString& ClassVersePath, EVerseCodeModelAccess Access)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	FString Refusal;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = MakeKeywordSpecifierForCheck(Access, TEXT("CanSetClassScopedAccess"), Refusal);
	return Specifier.IsSet() ? MakeCheckResult(Class->CanSetAccess(*Specifier)) : MakeRefusedCheck(Refusal);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetClassScopedAccess(const FString& ClassVersePath, const TArray<FString>& Scopes)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	FString Refusal;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = MakeScopedSpecifierForCheck(Scopes, Refusal);
	return Specifier.IsSet() ? MakeCheckResult(Class->CanSetAccess(*Specifier)) : MakeRefusedCheck(Refusal);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetClassConstructorAccess(const FString& ClassVersePath, EVerseCodeModelAccess Access)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	FString Refusal;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = MakeKeywordSpecifierForCheck(Access, TEXT("CanSetClassConstructorScopedAccess"), Refusal);
	return Specifier.IsSet() ? MakeCheckResult(Class->CanSetConstructorAccess(*Specifier)) : MakeRefusedCheck(Refusal);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetClassConstructorScopedAccess(const FString& ClassVersePath, const TArray<FString>& Scopes)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	FString Refusal;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = MakeScopedSpecifierForCheck(Scopes, Refusal);
	return Specifier.IsSet() ? MakeCheckResult(Class->CanSetConstructorAccess(*Specifier)) : MakeRefusedCheck(Refusal);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanAddClassSpecifier(const FString& ClassVersePath, EVerseCodeModelClassSpecifier Specifier)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	return Class.IsValid() ? MakeCheckResult(Class->CanAddSpecifier(Specifier)) : FVerseCodeModelCheckResult();
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetClassEffects(const FString& ClassVersePath, const TArray<EVerseCodeModelEffect>& Effects)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	return Class.IsValid() ? MakeCheckResult(Class->CanSetEffects(FVerseCodeModelEffectSet(Effects))) : FVerseCodeModelCheckResult();
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanAddClassEffect(const FString& ClassVersePath, EVerseCodeModelEffect Effect)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	return Class.IsValid() ? MakeCheckResult(Class->CanAddEffect(Effect)) : FVerseCodeModelCheckResult();
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanRemoveClassEffect(const FString& ClassVersePath, EVerseCodeModelEffect Effect)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	return Class.IsValid() ? MakeCheckResult(Class->CanRemoveEffect(Effect)) : FVerseCodeModelCheckResult();
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanAddSupertype(const FString& ClassVersePath, const FString& SupertypeVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const UE::Core::FVersePath Supertype = Class.IsValid() ? FindDeclaredVersePath(*FindCodeModel(), SupertypeVersePath) : UE::Core::FVersePath();
	return Supertype.IsValid() ? MakeCheckResult(Class->CanAddSupertype(Supertype)) : FVerseCodeModelCheckResult();
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanAddClassAttribute(const FString& ClassVersePath, const FString& AttributeClassVersePath, const FString& ArgumentsText)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const UE::Core::FVersePath Attribute = Class.IsValid() ? FindDeclaredVersePath(*FindCodeModel(), AttributeClassVersePath) : UE::Core::FVersePath();
	if (!Attribute.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	const FVerseCodeModelCheckResult Check = MakeCheckResult(Class->CanAddAttribute(Attribute));
	FString Refusal;
	if (Check.bAllowed && !ArgumentsText.IsEmpty() && !ParseAttributeArguments(*FindCodeModel(), *Class, Attribute, ArgumentsText, Refusal).IsValid())
	{
		return MakeRefusedCheck(Refusal);
	}
	return Check;
}

FString UVerseCodeModelTools::RenameClass(const FString& ClassVersePath, FName NewName)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return FString();
	}

	const UE::Core::FVersePath NewVersePath = FindCodeModel()->RenameClass(Class->GetVersePath(), NewName);
	FinishEdit(ChangeScope, NewVersePath.IsValid(), TEXT("rename class to"), ClassVersePath, NewName.ToString());
	return NewVersePath.IsValid() ? NewVersePath.ToString() : FString();
}

void UVerseCodeModelTools::AddInterface(const FString& InterfaceVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(InterfaceVersePath));

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		FinishEdit(ChangeScope, CodeModel->AddInterface(MakeVersePath(InterfaceVersePath)).ToResult(), TEXT("add interface"), InterfaceVersePath, InterfaceVersePath);
	}
}

void UVerseCodeModelTools::AddStruct(const FString& StructVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(StructVersePath));

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		FinishEdit(ChangeScope, CodeModel->AddStruct(MakeVersePath(StructVersePath)).ToResult(), TEXT("add struct"), StructVersePath, StructVersePath);
	}
}

void UVerseCodeModelTools::AddGeneratedClass(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		FinishEdit(ChangeScope, CodeModel->AddGeneratedClass(MakeVersePath(ClassVersePath)).ToResult(), TEXT("add generated class"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::ImportClass(const FString& ClassText, const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (FVerseCodeModel* CodeModel = GetCodeModel())
	{
		FinishEdit(ChangeScope, CodeModel->Text().ImportClassText(ClassText, MakeVersePath(ClassVersePath)), TEXT("import class"), ClassVersePath, ClassText);
	}
}

TArray<FString> UVerseCodeModelTools::AddFields(const FString& ClassVersePath, const FString& DeclarationText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	TArray<FString> Names;
	FVerseCodeModel* CodeModel = GetCodeModel();
	const TSharedPtr<FVerseCodeModelScope> Scope = FindScope(ClassVersePath);
	if (CodeModel == nullptr || !Scope.IsValid())
	{
		return Names;
	}

	if (CodeModel->Text().GetClassNameFromText(DeclarationText).IsEmpty())
	{
		const TVerseCodeModelNodeResult<FVerseCodeModelField> Imported = Scope->ImportFieldVerseText(DeclarationText);
		if (const TSharedPtr<FVerseCodeModelField> Field = Imported.Pin())
		{
			Names.Add(Field->GetName().ToString());
		}
		FinishEdit(ChangeScope, Imported.ToResult(), TEXT("add members from"), ClassVersePath, DeclarationText);

		return Names;
	}

	FVerseCodeModelClass* Class = CastNode<FVerseCodeModelClass>(Scope.Get());
	if (Class == nullptr)
	{
		FinishEdit(
			ChangeScope,
			FVerseCodeModelResult::Refused(FText::Format(
				NSLOCTEXT("VerseCodeModelTools", "ModuleTakesNoClassText", "'{0}' is a module, which takes a class's members one declaration at a time."),
				FText::FromString(ClassVersePath))),
			TEXT("add members from"),
			ClassVersePath,
			DeclarationText);
		return Names;
	}

	TSet<const FVerseCodeModelField*> FieldsBefore;
	for (const TSharedRef<FVerseCodeModelField>& Field : Class->GetMutableFields())
	{
		FieldsBefore.Add(&Field.Get());
	}

	const FVerseCodeModelResult Imported = Class->ImportMembersVerseText(DeclarationText);
	for (const TSharedRef<FVerseCodeModelField>& Field : Class->GetMutableFields())
	{
		if (!FieldsBefore.Contains(&Field.Get()))
		{
			Names.Add(Field->GetName().ToString());
		}
	}
	FinishEdit(ChangeScope, Imported, TEXT("add members from"), ClassVersePath, DeclarationText);

	return Names;
}

void UVerseCodeModelTools::RemoveField(const FString& ClassVersePath, FName FieldName)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->RemoveField(FieldName), TEXT("remove member"), ClassVersePath, FieldName.ToString());
	}
}

void UVerseCodeModelTools::RenameField(const FString& ClassVersePath, FName FieldName, FName NewFieldName)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->RenameField(FieldName, NewFieldName), TEXT("rename member"), ClassVersePath, FieldName.ToString());
	}
}

void UVerseCodeModelTools::ChangeFieldType(const FString& ClassVersePath, FName FieldName, const FString& DeclaredTypeText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	if (!Field.IsValid())
	{
		return;
	}

	FVerseCodeModel& CodeModel = *FindCodeModel();
	const TOptional<FVerseCodeModelType> Type = CodeModel.Text().ParseType(DeclaredTypeText, Class->GetVersePath());
	const TSharedPtr<FVerseCodeModelValue> NewValue = Type.IsSet() && Type->IsSupported() ? CodeModel.MakeUnauthoredValue(*Type) : nullptr;
	if (!NewValue.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not a type a member can be given: use logic, int, float, string, a class, enumeration or alias reachable from the class, subtype(t), or [] or ? of one."), *DeclaredTypeText));
		return;
	}

	// An enumeration has no default to declare the member with, so its first enumerator stands in.
	if (FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(NewValue.Get());
		Reference != nullptr && !Reference->GetReferencedVersePath().IsValid())
	{
		TArray<UE::Core::FVersePath> Candidates;
		CodeModel.Query().GatherReferenceCandidates(*Type, Candidates);
		if (!Candidates.IsEmpty())
		{
			Reference->SetReferencedVersePath(Candidates[0]);
		}
	}

	FinishEdit(ChangeScope, Field->ChangeType(NewValue.ToSharedRef()), TEXT("change the type of"), ClassVersePath, FieldName.ToString());
}

void UVerseCodeModelTools::SetFieldType(const FString& ClassVersePath, FName FieldName, const FString& DeclaredTypeText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	if (!Field.IsValid())
	{
		return;
	}

	const TOptional<FVerseCodeModelType> Type = FindCodeModel()->Text().ParseType(DeclaredTypeText, Class->GetVersePath());
	if (!Type.IsSet() || !Type->IsSupported())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not a type a member can be given: use logic, int, float, string, a class, enumeration or alias reachable from the class, subtype(t), or [] or ? of one."), *DeclaredTypeText));
		return;
	}

	FinishEdit(ChangeScope, Field->SetType(*Type), TEXT("set the type of"), ClassVersePath, FieldName.ToString());
}

void UVerseCodeModelTools::SetValue(const FString& ClassVersePath, const FString& ValuePath, const FString& ValueText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelValue> Value = Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr;
	if (Value.IsValid())
	{
		FinishEdit(ChangeScope, Value->ImportVerseText(ValueText), TEXT("set value at"), ClassVersePath, ValuePath);
	}
}

void UVerseCodeModelTools::SetCharValue(const FString& ClassVersePath, const FString& ValuePath, int32 Code)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelValue> Value = Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr;
	if (!Value.IsValid())
	{
		return;
	}

	FVerseCodeModelChar8Value* Char8 = CastNode<FVerseCodeModelChar8Value>(Value.Get());
	FVerseCodeModelChar32Value* Char32 = CastNode<FVerseCodeModelChar32Value>(Value.Get());
	if (Char8 != nullptr && Code >= 0 && Code <= 0xFF)
	{
		FinishEdit(ChangeScope, Char8->SetValue(static_cast<uint8>(Code)), TEXT("set the char at"), ClassVersePath, ValuePath);
	}
	else if (Char32 != nullptr && Code >= 0)
	{
		FinishEdit(ChangeScope, Char32->SetValue(static_cast<uint32>(Code)), TEXT("set the char at"), ClassVersePath, ValuePath);
	}
	else
	{
		FinishEdit(ChangeScope, false, TEXT("set the char at"), ClassVersePath, ValuePath);
	}
}

void UVerseCodeModelTools::SetRationalValue(const FString& ClassVersePath, const FString& ValuePath, int64 Numerator, int64 Denominator)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelValue> Value = Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr;
	if (!Value.IsValid())
	{
		return;
	}

	if (FVerseCodeModelRationalValue* Rational = CastNode<FVerseCodeModelRationalValue>(Value.Get()))
	{
		FinishEdit(ChangeScope, Rational->SetValue(FVerseCodeModelRational{ Numerator, Denominator }), TEXT("set the rational at"), ClassVersePath, ValuePath);
	}
	else
	{
		FinishEdit(ChangeScope, false, TEXT("set the rational at"), ClassVersePath, ValuePath);
	}
}

FString UVerseCodeModelTools::AddArrayElement(const FString& ClassVersePath, const FString& ValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelArrayValue> Array = CastNode<FVerseCodeModelArrayValue>(Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr);
	if (!Array.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("add an element to"), ClassVersePath, ValuePath);
		return FString();
	}

	const FVerseCodeModelResult Added = Array->AddElement().ToResult();
	FinishEdit(ChangeScope, Added, TEXT("add an element to"), ClassVersePath, ValuePath);
	return Added ? FString::Printf(TEXT("%s.%s"), *ValuePath, *Array->GetElementName(Array->GetElementNum() - 1).ToString()) : FString();
}

void UVerseCodeModelTools::AddMemberInitializer(const FString& ClassVersePath, const FString& ValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	FString ArchetypePath;
	FString MemberName;
	const TSharedPtr<FVerseCodeModelClass> Class = ValuePath.Split(TEXT("."), &ArchetypePath, &MemberName, ESearchCase::CaseSensitive, ESearchDir::FromEnd) ? FindClass(ClassVersePath) : nullptr;
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Class.IsValid() ? FindMutableValue(*Class, ArchetypePath) : nullptr);
	FinishEdit(ChangeScope, Archetype.IsValid() && Archetype->AddMemberInitializer(FName(*MemberName)).IsValid(), TEXT("give a value to"), ClassVersePath, ValuePath);
}

void UVerseCodeModelTools::RemoveArrayElement(const FString& ClassVersePath, const FString& ElementValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	FString ArrayPath;
	FString ElementName;
	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelArrayValue> Array = Class.IsValid() && ElementValuePath.Split(TEXT("."), &ArrayPath, &ElementName, ESearchCase::CaseSensitive, ESearchDir::FromEnd)
		? CastNode<FVerseCodeModelArrayValue>(FindMutableValue(*Class, ArrayPath))
		: nullptr;
	if (!Array.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("remove the array element"), ClassVersePath, ElementValuePath);
		return;
	}

	FinishEdit(ChangeScope, Array->RemoveElementByName(FName(*ElementName)), TEXT("remove the array element"), ClassVersePath, ElementValuePath);
}

FString UVerseCodeModelTools::SetOption(const FString& ClassVersePath, const FString& ValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelOptionValue> Option = CastNode<FVerseCodeModelOptionValue>(Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr);
	if (!Option.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("set the option"), ClassVersePath, ValuePath);
		return FString();
	}

	const FVerseCodeModelResult Set = Option->Set().ToResult();
	FinishEdit(ChangeScope, Set, TEXT("set the option"), ClassVersePath, ValuePath);
	return Set ? FString::Printf(TEXT("%s.%s"), *ValuePath, *Option->GetElementName(0).ToString()) : FString();
}

void UVerseCodeModelTools::UnsetOption(const FString& ClassVersePath, const FString& ValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelOptionValue> Option = CastNode<FVerseCodeModelOptionValue>(Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr);
	if (!Option.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("unset the option"), ClassVersePath, ValuePath);
		return;
	}

	FinishEdit(ChangeScope, Option->Unset(), TEXT("unset the option"), ClassVersePath, ValuePath);
}

FString UVerseCodeModelTools::AddMapEntry(const FString& ClassVersePath, const FString& ValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelMapValue> Map = CastNode<FVerseCodeModelMapValue>(Class.IsValid() ? FindMutableValue(*Class, ValuePath) : nullptr);
	if (!Map.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("add an entry to"), ClassVersePath, ValuePath);
		return FString();
	}

	const FVerseCodeModelResult Added = Map->AddEntry().ToResult();
	FinishEdit(ChangeScope, Added, TEXT("add an entry to"), ClassVersePath, ValuePath);
	return Added ? FString::Printf(TEXT("%s.%s"), *ValuePath, *Map->GetElementName(Map->GetElementNum() - 1).ToString()) : FString();
}

void UVerseCodeModelTools::RemoveMapEntry(const FString& ClassVersePath, const FString& EntryValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	FString MapPath;
	FString EntryName;
	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelMapValue> Map = Class.IsValid() && EntryValuePath.Split(TEXT("."), &MapPath, &EntryName, ESearchCase::CaseSensitive, ESearchDir::FromEnd)
		? CastNode<FVerseCodeModelMapValue>(FindMutableValue(*Class, MapPath))
		: nullptr;
	if (!Map.IsValid())
	{
		FinishEdit(ChangeScope, false, TEXT("remove the map entry"), ClassVersePath, EntryValuePath);
		return;
	}

	FinishEdit(ChangeScope, Map->RemoveEntryAt(Map->GetElementIndex(FName(*EntryName))), TEXT("remove the map entry"), ClassVersePath, EntryValuePath);
}

void UVerseCodeModelTools::SetFieldAccess(const FString& ClassVersePath, FName FieldName, EVerseCodeModelAccess Access)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Field.IsValid() ? MakeKeywordSpecifier(Access) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Field->SetAccess(Specifier.GetValue()), TEXT("change the access of"), ClassVersePath, FieldName.ToString());
	}
}

void UVerseCodeModelTools::SetFieldScopedAccess(const FString& ClassVersePath, FName FieldName, const TArray<FString>& Scopes)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Field.IsValid() ? MakeScopedSpecifier(Scopes) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Field->SetAccess(Specifier.GetValue()), TEXT("change the access of"), ClassVersePath, FieldName.ToString());
	}
}

void UVerseCodeModelTools::SetFieldStorage(const FString& ClassVersePath, FName FieldName, EVerseCodeModelFieldStorage Storage)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? FindMutableField(*Class, FieldName) : nullptr;
	if (Field.IsValid())
	{
		FinishEdit(ChangeScope, Field->SetStorage(Storage), TEXT("change the storage of"), ClassVersePath, FieldName.ToString());
	}
}

void UVerseCodeModelTools::OverrideField(const FString& ClassVersePath, FName FieldName)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->RequestFieldOverride(FieldName).ToResult(), TEXT("override member"), ClassVersePath, FieldName.ToString());
	}
}

void UVerseCodeModelTools::ClearFieldOverride(const FString& ClassVersePath, FName FieldName)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->ClearFieldOverride(FieldName).ToResult(), TEXT("clear the override of"), ClassVersePath, FieldName.ToString());
	}
}

TArray<FVerseCodeModelFunctionInfo> UVerseCodeModelTools::GetFunctions(const FString& ClassVersePath, EVerseCodeModelFieldFilter Filter)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<FVerseCodeModelFunctionInfo> Result;
	if (const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath))
	{
		for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class->GetFunctions(Filter))
		{
			Result.Add(MakeFunctionInfo(*Class, *Function));
		}
	}

	return Result;
}

TArray<FVerseCodeModelBlockClauseInfo> UVerseCodeModelTools::GetBlockClauses(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<FVerseCodeModelBlockClauseInfo> Result;
	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class->GetBlockClauses())
		{
			FVerseCodeModelBlockClauseInfo& Info = Result.AddDefaulted_GetRef();
			Info.Index = BlockClause->GetIndex();
			Info.Path = BlockClause->GetNodePath()->ToString();
			Info.BodyText = BlockClause->GetBodyText();
			Info.bIsModified = BlockClause->IsModified();
		}
	}

	return Result;
}

FVerseCodeModelFunctionInfo UVerseCodeModelTools::GetFunctionInfo(const FString& FunctionVersePath, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModel* CodeModel = GetCodeModel();
	const TSharedPtr<FVerseCodeModelFunction> Function = CodeModel != nullptr ? CodeModel->FindFunction(MakeVersePath(FunctionVersePath), Signature).Pin() : nullptr;
	const FVerseCodeModelScope* Class = Function.IsValid() ? Function->GetOwningScope() : nullptr;
	if (Class == nullptr)
	{
		if (CodeModel != nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(Signature.IsEmpty()
				? FString::Printf(TEXT("No one function at Verse path '%s': none, or several overloads, which a Signature tells apart."), *FunctionVersePath)
				: FString::Printf(TEXT("No function at Verse path '%s' for signature '%s'."), *FunctionVersePath, *Signature));
		}
		return FVerseCodeModelFunctionInfo();
	}

	return MakeFunctionInfo(*Class, *Function);
}

void UVerseCodeModelTools::AddFunctionAttribute(const FString& ClassVersePath, FName FunctionName, const FString& AttributeVersePath, const FString& ArgumentsText, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	if (const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr)
	{
		FinishEdit(ChangeScope, AddMemberAttribute(*FindCodeModel(), *Class, *Function, AttributeVersePath, ArgumentsText), TEXT("add the attribute"), ClassVersePath, FString::Printf(TEXT("%s to %s"), *AttributeVersePath, *FunctionName.ToString()));
	}
}

void UVerseCodeModelTools::RemoveFunctionAttribute(const FString& ClassVersePath, FName FunctionName, const FString& AttributeVersePath, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	if (const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr)
	{
		FinishEdit(ChangeScope, Function->RemoveAttribute(MakeVersePath(AttributeVersePath)), TEXT("remove the attribute"), ClassVersePath, FString::Printf(TEXT("%s from %s"), *AttributeVersePath, *FunctionName.ToString()));
	}
}

void UVerseCodeModelTools::SetFunctionAttributeValue(const FString& ClassVersePath, FName FunctionName, const FString& AttributeClassVersePath, const FString& ValuePath, const FString& ValueText, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	if (const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr)
	{
		SetMemberAttributeValue(ChangeScope, *FindCodeModel(), *Function, FString::Printf(TEXT("%s/%s"), *ClassVersePath, *FunctionName.ToString()), AttributeClassVersePath, ValuePath, ValueText);
	}
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetFunctionAccess(const FString& ClassVersePath, FName FunctionName, EVerseCodeModelAccess Access, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (!Function.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	FString Refusal;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = MakeKeywordSpecifierForCheck(Access, TEXT("CanSetFunctionScopedAccess"), Refusal);
	return Specifier.IsSet() ? MakeCheckResult(Function->CanSetAccess(*Specifier)) : MakeRefusedCheck(Refusal);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanSetFunctionScopedAccess(const FString& ClassVersePath, FName FunctionName, const TArray<FString>& Scopes, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (!Function.IsValid())
	{
		return FVerseCodeModelCheckResult();
	}

	FString Refusal;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = MakeScopedSpecifierForCheck(Scopes, Refusal);
	return Specifier.IsSet() ? MakeCheckResult(Function->CanSetAccess(*Specifier)) : MakeRefusedCheck(Refusal);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanAddFunctionAttribute(const FString& ClassVersePath, FName FunctionName, const FString& AttributeVersePath, const FString& ArgumentsText, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	const UE::Core::FVersePath Attribute = Function.IsValid() ? FindDeclaredVersePath(*FindCodeModel(), AttributeVersePath) : UE::Core::FVersePath();
	return Attribute.IsValid() ? CheckMemberAttribute(*FindCodeModel(), *Class, *Function, Attribute, ArgumentsText) : FVerseCodeModelCheckResult();
}

FString UVerseCodeModelTools::GetFunctionText(const FString& ClassVersePath, FName FunctionName, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelFunction> Function = Class.IsValid() ? VerseCodeModelToolsetPrivate::FindFunction(*Class, FunctionName, Signature) : nullptr;
	return Function.IsValid() ? Function->ExportVerseText().Get(FString()) : FString();
}

FString UVerseCodeModelTools::AddFunction(const FString& ClassVersePath, const FString& DeclarationText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	if (!Class.IsValid())
	{
		return FString();
	}

	const TSharedPtr<FVerseCodeModelFunction> Added = Class->ImportFunctionVerseText(DeclarationText).Pin();
	FinishEdit(ChangeScope, Added.IsValid(), TEXT("add a function from"), ClassVersePath, DeclarationText);
	return Added.IsValid() ? Added->GetName().ToString() : FString();
}

void UVerseCodeModelTools::RemoveFunction(const FString& ClassVersePath, FName FunctionName, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Class->RemoveFunction(*Function), TEXT("remove function"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::RenameFunction(const FString& ClassVersePath, FName FunctionName, FName NewFunctionName, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Class->RenameFunction(*Function, NewFunctionName), TEXT("rename function"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::RenameFunctionParameter(const FString& ClassVersePath, FName FunctionName, int32 ParameterIndex, const FString& NewName, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Function->RenameParameter(ParameterIndex, NewName), TEXT("rename a parameter of"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::AddFunctionParameter(const FString& ClassVersePath, FName FunctionName, const FString& ParameterText, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Function->AddParameter(ParameterText), TEXT("add a parameter to"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::RemoveFunctionParameter(const FString& ClassVersePath, FName FunctionName, int32 ParameterIndex, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Function->RemoveParameter(ParameterIndex), TEXT("remove a parameter of"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::SetFunctionParameterType(const FString& ClassVersePath, FName FunctionName, int32 ParameterIndex, const FString& TypeText, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Function->SetParameterType(ParameterIndex, TypeText), TEXT("change a parameter type of"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::SetFunctionReturnType(const FString& ClassVersePath, FName FunctionName, const FString& TypeText, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Function->SetReturnType(TypeText), TEXT("change the return type of"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::SetFunctionBody(const FString& ClassVersePath, FName FunctionName, const FString& BodyText, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Function->SetBodyText(BodyText), TEXT("replace the body of"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::SetFunctionScopedAccess(const FString& ClassVersePath, FName FunctionName, const TArray<FString>& Scopes, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Function.IsValid() ? MakeScopedSpecifier(Scopes) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Function->SetAccess(Specifier.GetValue()), TEXT("change the access of"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::SetFunctionAccess(const FString& ClassVersePath, FName FunctionName, EVerseCodeModelAccess Access, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Function.IsValid() ? MakeKeywordSpecifier(Access) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Function->SetAccess(Specifier.GetValue()), TEXT("change the access of"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::ReplaceFunction(const FString& ClassVersePath, FName FunctionName, const FString& DeclarationText, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Function->SetDeclarationText(DeclarationText), TEXT("replace function"), ClassVersePath, FunctionName.ToString());
	}
}

namespace VerseCodeModelToolsetPrivate
{

/** The node a dotted path names under a class, for an edit of that class; null with a script error raised. */
static FVerseCodeModelNode* FindMutableNode(const FString& ClassVersePath, const FVerseCodeModelNodePath& Path, const FString& PathText)
{
	FVerseCodeModel* CodeModel = GetCodeModel();
	if (CodeModel == nullptr)
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelNode> Root = CodeModel->FindDefinition(Path.RootVersePath).Pin();
	FVerseCodeModelNode* Node = Root.IsValid() ? Root->FindMutableDescendant(Path) : nullptr;
	if (Node == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' names nothing in class '%s'."), *PathText, *ClassVersePath));
		return nullptr;
	}

	// A member step reaches an inherited member, whose edit would be the supertype's, outside this class's transaction.
	const FVerseCodeModelClass* OwningClass = Node->GetOwningClass();
	if (OwningClass != nullptr && !(OwningClass->GetVersePath() == MakeVersePath(ClassVersePath)))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is declared by '%s', which '%s' inherits; override it first to edit it here."),
			*PathText, *OwningClass->GetVersePath().ToString(), *ClassVersePath));
		return nullptr;
	}
	return Node;
}

/** The path PathText spells under ClassVersePath; unset with a script error raised. */
static TOptional<FVerseCodeModelNodePath> ParseNodePath(const FString& ClassVersePath, const FString& PathText)
{
	const TOptional<FVerseCodeModelNodePath> Path = FVerseCodeModelNodePath::Parse(MakeVersePath(ClassVersePath), PathText);
	if (!Path.IsSet())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not a node path."), *PathText));
	}
	return Path;
}

/** The function or block clause whose body Node is in, to parse text in; null with a script error raised. */
static const FVerseCodeModelBodyOwner* FindOwningBody(const FVerseCodeModelNode& Node, const FString& PathText)
{
	const FVerseCodeModelBodyOwner* Owner = FVerseCodeModelBodyOwner::FindBodyOwner(Node);
	if (Owner == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not in the body of a function or of a block clause."), *PathText));
	}
	return Owner;
}

/** The body Node names when it is a function or a block clause, whose name or position stands for its body; null otherwise. */
static FVerseCodeModelBlockExpr* FindNamedBody(FVerseCodeModelNode* Node)
{
	if (FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(Node))
	{
		return Function->GetMutableBody().Pin().Get();
	}
	if (FVerseCodeModelBlockClause* BlockClause = CastNode<FVerseCodeModelBlockClause>(Node))
	{
		return BlockClause->GetMutableBody().Pin().Get();
	}
	return nullptr;
}

/** The function or block clause BodyPath names under the class, whose body a check is asked from; null with a script error raised. */
static const FVerseCodeModelBodyOwner* FindBodyOwnerAt(const FString& ClassVersePath, const FString& BodyPath)
{
	const FVerseCodeModel* CodeModel = GetCodeModel();
	const TOptional<FVerseCodeModelNodePath> Path = CodeModel != nullptr ? ParseNodePath(ClassVersePath, BodyPath) : TOptional<FVerseCodeModelNodePath>();
	if (CodeModel == nullptr || !Path.IsSet())
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelNode> Root = CodeModel->FindDefinition(Path->RootVersePath).Pin();
	const FVerseCodeModelNode* Node = Root.IsValid() ? Root->FindDescendant(*Path) : nullptr;
	if (Node == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' names nothing in class '%s'."), *BodyPath, *ClassVersePath));
		return nullptr;
	}
	return FindOwningBody(*Node, BodyPath);
}

/** Text as the detached trees of its statements, parsed in Owner; false with a script error raised, also for text that spells none. */
static bool ParseStatementsOrRaise(const FVerseCodeModelBodyOwner& Owner, const FString& Text, TArray<TSharedRef<FVerseCodeModelExpr>>& OutStatements)
{
	if (!Owner.ParseStatements(Text, OutStatements))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("The text does not parse as Verse statements:\n%s"), *Text));
		return false;
	}
	if (OutStatements.IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("The text spells no statement."));
		return false;
	}
	return true;
}

} // namespace VerseCodeModelToolsetPrivate

void UVerseCodeModelTools::InsertStatement(const FString& ClassVersePath, const FString& BlockPath, int32 Index, const FString& Text)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TOptional<FVerseCodeModelNodePath> Path = ParseNodePath(ClassVersePath, BlockPath);
	FVerseCodeModelNode* Node = Path.IsSet() ? FindMutableNode(ClassVersePath, *Path, BlockPath) : nullptr;
	if (Node == nullptr)
	{
		return;
	}

	// The function's name resolves to the function, a block clause's position to the block clause; its body is the block meant.
	FVerseCodeModelBlockExpr* Block = CastNode<FVerseCodeModelBlockExpr>(Node);
	if (Block == nullptr)
	{
		Block = FindNamedBody(Node);
	}
	if (Block == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not a block of statements."), *BlockPath));
		return;
	}

	if (Index < -1 || Index > Block->GetStatements().Num())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%d is not a statement position of '%s', which has %d; -1 appends."), Index, *BlockPath, Block->GetStatements().Num()));
		return;
	}

	const FVerseCodeModelBodyOwner* Owner = FindOwningBody(*Block, BlockPath);
	TArray<TSharedRef<FVerseCodeModelExpr>> Statements;
	if (Owner == nullptr || !ParseStatementsOrRaise(*Owner, Text, Statements))
	{
		return;
	}

	FinishEdit(ChangeScope, Block->InsertStatements(Index < 0 ? Block->GetStatements().Num() : Index, MoveTemp(Statements)), TEXT("insert statements into"), ClassVersePath, BlockPath);
}

void UVerseCodeModelTools::RemoveStatement(const FString& ClassVersePath, const FString& StatementPath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	TOptional<FVerseCodeModelNodePath> Path = ParseNodePath(ClassVersePath, StatementPath);
	if (!Path.IsSet())
	{
		return;
	}
	if (Path->Steps.IsEmpty() || !Path->Steps.Last().IsIndex())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' does not end on a statement position."), *StatementPath));
		return;
	}

	const int32 Index = Path->Steps.Pop().Index;
	FVerseCodeModelNode* Parent = FindMutableNode(ClassVersePath, *Path, StatementPath);
	FVerseCodeModelBlockExpr* Block = CastNode<FVerseCodeModelBlockExpr>(Parent);
	if (Block == nullptr)
	{
		Block = FindNamedBody(Parent);
	}
	if (Parent != nullptr && Block == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not a statement of a block."), *StatementPath));
	}
	if (Block != nullptr)
	{
		FinishEdit(ChangeScope, Block->RemoveStatement(Index).IsValid(), TEXT("remove the statement at"), ClassVersePath, StatementPath);
	}
}

void UVerseCodeModelTools::SetStatementComment(const FString& ClassVersePath, const FString& StatementPath, const FString& Comment)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TOptional<FVerseCodeModelNodePath> Path = ParseNodePath(ClassVersePath, StatementPath);
	FVerseCodeModelNode* Node = Path.IsSet() ? FindMutableNode(ClassVersePath, *Path, StatementPath) : nullptr;
	FVerseCodeModelExpr* Statement = CastNode<FVerseCodeModelExpr>(Node);
	if (Node != nullptr && Statement == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not a statement of a body."), *StatementPath));
	}
	if (Statement != nullptr)
	{
		FinishEdit(ChangeScope, Statement->SetPrefixComment(Comment), TEXT("set the comment above"), ClassVersePath, StatementPath);
	}
}

void UVerseCodeModelTools::ReplaceExpr(const FString& ClassVersePath, const FString& ExprPath, const FString& Text)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	TOptional<FVerseCodeModelNodePath> Path = ParseNodePath(ClassVersePath, ExprPath);
	FVerseCodeModelNode* ChildNode = Path.IsSet() ? FindMutableNode(ClassVersePath, *Path, ExprPath) : nullptr;
	FVerseCodeModelExpr* Child = CastNode<FVerseCodeModelExpr>(ChildNode);
	if (Child == nullptr)
	{
		if (ChildNode != nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(ChildNode->IsA<FVerseCodeModelFunction>()
				? FString::Printf(TEXT("'%s' is a whole body; SetFunctionBody replaces one."), *ExprPath)
				: ChildNode->IsA<FVerseCodeModelBlockClause>()
				? FString::Printf(TEXT("'%s' is a whole body; SetBlockClauseBody replaces one."), *ExprPath)
				: FString::Printf(TEXT("'%s' is not an expression."), *ExprPath));
		}
		return;
	}

	// The parent of a node FindMutableNode handed out for an edit is reached for the same edit, through the same seam.
	FVerseCodeModelExpr* Parent = const_cast<FVerseCodeModelExpr*>(CastNode<FVerseCodeModelExpr>(Child->GetParentNode()));
	if (Parent == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' is not under an expression."), *ExprPath));
		return;
	}

	const FVerseCodeModelBodyOwner* Owner = FindOwningBody(*Parent, ExprPath);
	TArray<TSharedRef<FVerseCodeModelExpr>> Statements;
	if (Owner == nullptr || !ParseStatementsOrRaise(*Owner, Text, Statements))
	{
		return;
	}
	if (Statements.Num() != 1)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("The text has to spell one expression; it spells %d statements."), Statements.Num()));
		return;
	}

	FinishEdit(ChangeScope, Parent->ReplaceChildExpression(*Child, MoveTemp(Statements[0])), TEXT("replace the expression at"), ClassVersePath, ExprPath);
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanBodyRead(const FString& ClassVersePath, const FString& BodyPath, const FString& TargetVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModelBodyOwner* Owner = FindBodyOwnerAt(ClassVersePath, BodyPath);
	const UE::Core::FVersePath Target = Owner != nullptr ? FindDeclaredVersePath(*FindCodeModel(), TargetVersePath) : UE::Core::FVersePath();
	return Owner != nullptr && Target.IsValid() ? MakeCheckResult(Owner->CanRead(Target)) : FVerseCodeModelCheckResult();
}

FVerseCodeModelCheckResult UVerseCodeModelTools::CanBodyConstruct(const FString& ClassVersePath, const FString& BodyPath, const FString& TypeVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const FVerseCodeModelBodyOwner* Owner = FindBodyOwnerAt(ClassVersePath, BodyPath);
	const UE::Core::FVersePath Type = Owner != nullptr ? FindDeclaredVersePath(*FindCodeModel(), TypeVersePath) : UE::Core::FVersePath();
	return Owner != nullptr && Type.IsValid() ? MakeCheckResult(Owner->CanConstruct(Type)) : FVerseCodeModelCheckResult();
}

void UVerseCodeModelTools::OverrideFunction(const FString& ClassVersePath, FName FunctionName, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelFunction> Function = Class.IsValid() ? VerseCodeModelToolsetPrivate::FindFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Class->RequestFunctionOverride(*Function).ToResult(), TEXT("override function"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::ClearFunctionOverride(const FString& ClassVersePath, FName FunctionName, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? FindMutableFunction(*Class, FunctionName, Signature) : nullptr;
	if (Function.IsValid())
	{
		FinishEdit(ChangeScope, Class->ClearFunctionOverride(*Function).ToResult(), TEXT("clear the override of"), ClassVersePath, FunctionName.ToString());
	}
}

void UVerseCodeModelTools::SetClassAccess(const FString& ClassVersePath, EVerseCodeModelAccess Access)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Class.IsValid() ? MakeKeywordSpecifier(Access) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Class->SetAccess(Specifier.GetValue()), TEXT("change the access of"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::AddClassSpecifier(const FString& ClassVersePath, EVerseCodeModelClassSpecifier Specifier)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->AddSpecifier(Specifier), TEXT("add a specifier to"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::SetClassEffects(const FString& ClassVersePath, const TArray<EVerseCodeModelEffect>& Effects)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		const FVerseCodeModelEffectSet EffectSet(Effects);
		FinishEdit(ChangeScope, Class->SetEffects(EffectSet), TEXT("state the effects"), ClassVersePath, EffectSet.ToText());
	}
}

void UVerseCodeModelTools::AddClassEffect(const FString& ClassVersePath, EVerseCodeModelEffect Effect)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->AddEffect(Effect), TEXT("add an effect to"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::RemoveClassEffect(const FString& ClassVersePath, EVerseCodeModelEffect Effect)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->RemoveEffect(Effect), TEXT("take an effect off"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::RemoveClassSpecifier(const FString& ClassVersePath, EVerseCodeModelClassSpecifier Specifier)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->RemoveSpecifier(Specifier), TEXT("remove a specifier from"), ClassVersePath, ClassVersePath);
	}
}

/** A keyword level a tool was given, or unset with the error raised: scoped names its modules through the scoped tools. */
static TOptional<FVerseCodeModelAccessSpecifier> MakeKeywordSpecifier(EVerseCodeModelAccess Access)
{
	if (Access == EVerseCodeModelAccess::Scoped || Access >= EVerseCodeModelAccess::Count)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' names modules: set it with the scoped access tool."), LexToString(Access)));
		return TOptional<FVerseCodeModelAccessSpecifier>();
	}

	return FVerseCodeModelAccessSpecifier(Access);
}

/** A scoped level over the modules a tool was given, or unset with the error raised. */
static TOptional<FVerseCodeModelAccessSpecifier> MakeScopedSpecifier(const TArray<FString>& Scopes)
{
	TArray<FVerseCodeModelModulePath> ModulePaths;
	if (Scopes.IsEmpty() || !FVerseCodeModelModulePath::MakeEach(Scopes, ModulePaths))
	{
		UKismetSystemLibrary::RaiseScriptError(Scopes.IsEmpty()
			? FString(TEXT("A scoped level names at least one module."))
			: FString::Printf(TEXT("'%s' is not a list of Verse paths."), *FString::Join(Scopes, TEXT(", "))));
		return TOptional<FVerseCodeModelAccessSpecifier>();
	}

	return FVerseCodeModelAccessSpecifier(MoveTemp(ModulePaths));
}

void UVerseCodeModelTools::SetClassScopedAccess(const FString& ClassVersePath, const TArray<FString>& Scopes)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Class.IsValid() ? MakeScopedSpecifier(Scopes) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Class->SetAccess(Specifier.GetValue()), TEXT("change the access of"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::SetClassConstructorAccess(const FString& ClassVersePath, EVerseCodeModelAccess Access)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Class.IsValid() ? MakeKeywordSpecifier(Access) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Class->SetConstructorAccess(Specifier.GetValue()), TEXT("change the constructor access of"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::SetClassConstructorScopedAccess(const FString& ClassVersePath, const TArray<FString>& Scopes)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Class.IsValid() ? MakeScopedSpecifier(Scopes) : TOptional<FVerseCodeModelAccessSpecifier>();
	if (Specifier.IsSet())
	{
		FinishEdit(ChangeScope, Class->SetConstructorAccess(Specifier.GetValue()), TEXT("change the constructor access of"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::ClearClassConstructorAccess(const FString& ClassVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->ClearConstructorAccess(), TEXT("clear the constructor access of"), ClassVersePath, ClassVersePath);
	}
}

void UVerseCodeModelTools::AddSupertype(const FString& ClassVersePath, const FString& SupertypeVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->AddSupertype(MakeVersePath(SupertypeVersePath)), TEXT("add supertype"), ClassVersePath, SupertypeVersePath);
	}
}

void UVerseCodeModelTools::RemoveSupertype(const FString& ClassVersePath, const FString& SupertypeVersePath)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->RemoveSupertype(MakeVersePath(SupertypeVersePath)), TEXT("remove supertype"), ClassVersePath, SupertypeVersePath);
	}
}

void UVerseCodeModelTools::Save(const FString& VersePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Scope = FindScope(VersePath);
	if (!Scope.IsValid())
	{
		return;
	}

	if (!UE::VerseCodeModel::SaveThroughSourceControl(*FindCodeModel(), Scope->GetVersePath()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Could not save '%s'. See the Output Log."), *VersePath));
	}
}

namespace VerseCodeModelToolsetPrivate
{

static const TCHAR* LexBlockForm(EVerseCodeModelBlockForm Form)
{
	switch (Form)
	{
	case EVerseCodeModelBlockForm::Lines:
		return TEXT("Lines");
	case EVerseCodeModelBlockForm::Inline:
		return TEXT("Inline");
	case EVerseCodeModelBlockForm::Let:
		return TEXT("Let");
	}
	checkf(false, TEXT("Unhandled block form %d."), static_cast<int32>(Form));
	return TEXT("");
}

/** A body tree flattened in document order, one row per expression. */struct FBodyDescriber
{
	static void Describe(const FVerseCodeModelExpr& Expr, const FString& Step, int32 Depth, TArray<FVerseCodeModelExprInfo>& OutInfos)
	{
		// By index: the array grows under the children, so a reference to this entry would not survive them.
		const int32 InfoIndex = OutInfos.AddDefaulted();
		{
			FVerseCodeModelExprInfo& Info = OutInfos[InfoIndex];
			Info.Kind = Expr.GetNodeKind();
			if (const TOptional<FVerseCodeModelNodePath> Path = Expr.GetNodePath())
			{
				Info.Path = Path->ToString();
			}
			Info.Step = Step;
			Info.Depth = Depth;
			Info.SourceText = Expr.GetSourceText();
			Info.PrefixComment = Expr.GetPrefixComment();
			Info.bIsModified = Expr.IsModified();
			Info.VerseText = Expr.ToVerseText();
			if (const TSharedPtr<const FVerseCodeModelExpr> Original = Expr.GetOriginal().Pin())
			{
				Info.OriginalText = Original->GetSourceText();
			}
			DescribeKind(Expr, Info);
		}

		TArray<const FVerseCodeModelNode*> Children;
		Expr.GetChildNodes(Children);
		int32 ChildNum = 0;
		for (const FVerseCodeModelNode* Child : Children)
		{
			// A Literal's child is the value it wraps, which the literal row already shows.
			const FVerseCodeModelExpr* ChildExpr = CastNode<FVerseCodeModelExpr>(Child);
			if (ChildExpr == nullptr)
			{
				continue;
			}

			++ChildNum;
			const TOptional<FVerseCodeModelNodeStep> ChildStep = Expr.GetStepTo(*Child);
			Describe(*ChildExpr, ChildStep.IsSet() ? ChildStep->ToString() : FString(), Depth + 1, OutInfos);
		}

		OutInfos[InfoIndex].ChildNum = ChildNum;
	}

	static void DescribeKind(const FVerseCodeModelExpr& Expr, FVerseCodeModelExprInfo& Info)
	{
		switch (Expr.GetNodeKind())
		{
		case EVerseCodeModelNodeKind::Identifier:
		{
			const FVerseCodeModelIdentifierExpr& Identifier = static_cast<const FVerseCodeModelIdentifierExpr&>(Expr);
			Info.Name = Identifier.GetQualifier().IsEmpty() ? Identifier.GetName().ToString() : FString::Printf(TEXT("(%s:)%s"), *Identifier.GetQualifier(), *Identifier.GetName().ToString());
			Info.VersePath = Identifier.GetReferentVersePath().ToString();
			Info.ReferentKind = Identifier.GetReferentKind();
			break;
		}
		case EVerseCodeModelNodeKind::Definition:
		{
			const FVerseCodeModelDefinitionExpr& Definition = static_cast<const FVerseCodeModelDefinitionExpr&>(Expr);
			Info.Name = Definition.IsVar() ? TEXT("var ") + Definition.GetName().ToString() : Definition.GetName().ToString();
			Info.DeclaredTypeText = Definition.GetDeclaredTypeText();
			break;
		}
		case EVerseCodeModelNodeKind::Invocation:
		{
			const FVerseCodeModelInvocationExpr& Call = static_cast<const FVerseCodeModelInvocationExpr&>(Expr);
			Info.Name = Call.GetBracketing() == EVerseCodeModelBracketing::Square ? TEXT("[") : TEXT("(");
			Info.VersePath = Call.GetCalleeVersePath().ToString();
			break;
		}
		case EVerseCodeModelNodeKind::ArchetypeExpr:
		{
			const FVerseCodeModelArchetypeExpr& Archetype = static_cast<const FVerseCodeModelArchetypeExpr&>(Expr);
			Info.Name = Archetype.GetTypeText();
			Info.VersePath = Archetype.GetTypeVersePath().ToString();
			break;
		}
		case EVerseCodeModelNodeKind::Operator:
			Info.Name = static_cast<const FVerseCodeModelOperatorExpr&>(Expr).GetOperator();
			break;
		case EVerseCodeModelNodeKind::Assignment:
			Info.Name = static_cast<const FVerseCodeModelAssignmentExpr&>(Expr).GetOperator();
			break;
		case EVerseCodeModelNodeKind::Cast:
			Info.Name = static_cast<const FVerseCodeModelCastExpr&>(Expr).IsFallible() ? TEXT("[") : TEXT("(");
			break;
		case EVerseCodeModelNodeKind::Loop:
			Info.Name = StaticEnum<EVerseCodeModelLoopForm>()->GetNameStringByValue(static_cast<int64>(static_cast<const FVerseCodeModelLoopExpr&>(Expr).GetForm()));
			break;
		case EVerseCodeModelNodeKind::Literal:
			Info.Name = static_cast<const FVerseCodeModelLiteralExpr&>(Expr).GetValue().Pin()->ToDisplayString();
			break;
		case EVerseCodeModelNodeKind::Block:
			Info.Name = LexBlockForm(static_cast<const FVerseCodeModelBlockExpr&>(Expr).GetForm());
			break;
		case EVerseCodeModelNodeKind::Opaque:
			Info.Name = static_cast<const FVerseCodeModelOpaqueExpr&>(Expr).GetAstNodeName();
			break;
		default:
			break;
		}
	}
};

static TArray<FVerseCodeModelExprInfo> DescribeBody(const TSharedPtr<const FVerseCodeModelBlockExpr>& Body)
{
	TArray<FVerseCodeModelExprInfo> Infos;
	if (Body.IsValid())
	{
		FBodyDescriber::Describe(*Body, FString(), 0, Infos);
	}
	return Infos;
}

/** The block clause of the class at Index; null with a script error raised. */
static TSharedPtr<FVerseCodeModelBlockClause> FindMutableBlockClause(FVerseCodeModelClass& Class, int32 Index)
{
	const TArray<TSharedRef<FVerseCodeModelBlockClause>>& BlockClauses = Class.GetMutableBlockClauses();
	if (!BlockClauses.IsValidIndex(Index))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("'%s' has no block clause at %d: it has %d."), *Class.GetVersePath().ToString(), Index, BlockClauses.Num()));
		return nullptr;
	}
	return BlockClauses[Index];
}

} // namespace VerseCodeModelToolsetPrivate

TArray<FVerseCodeModelExprInfo> UVerseCodeModelTools::GetFunctionBody(const FString& ClassVersePath, FName FunctionName, const FString& Signature)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelFunction> Function = Class.IsValid() ? VerseCodeModelToolsetPrivate::FindFunction(*Class, FunctionName, Signature) : nullptr;
	return DescribeBody(Function.IsValid() ? Function->GetBody().Pin() : nullptr);
}

TArray<FVerseCodeModelExprInfo> UVerseCodeModelTools::GetValueExpression(const FString& ClassVersePath, const FString& ValuePath)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelScope> Class = FindScope(ClassVersePath);
	const TSharedPtr<const FVerseCodeModelValue> Value = Class.IsValid() ? FindValue(*Class, ValuePath) : nullptr;
	const TSharedPtr<const FVerseCodeModelExpressionValue> Expression = CastNode<FVerseCodeModelExpressionValue>(Value);
	const TSharedPtr<const FVerseCodeModelExpr> Expr = Expression.IsValid() ? Expression->GetExpression().Pin() : nullptr;

	TArray<FVerseCodeModelExprInfo> Infos;
	if (Expr.IsValid())
	{
		FBodyDescriber::Describe(*Expr, FString(), 0, Infos);
	}
	return Infos;
}

TArray<FVerseCodeModelExprInfo> UVerseCodeModelTools::GetBlockClauseBody(const FString& ClassVersePath, int32 Index)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TSharedPtr<FVerseCodeModelBlockClause> BlockClause = Class.IsValid() ? FindMutableBlockClause(*Class, Index) : nullptr;
	return DescribeBody(BlockClause.IsValid() ? BlockClause->GetBody().Pin() : nullptr);
}

FString UVerseCodeModelTools::AddBlockClause(const FString& ClassVersePath, const FString& BodyText, int32 Index)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (!Class.IsValid())
	{
		return FString();
	}

	const TVerseCodeModelNodeResult<FVerseCodeModelBlockClause> Added = Class->AddBlockClause(BodyText, Index < 0 ? INDEX_NONE : Index);
	FinishEdit(ChangeScope, Added.ToResult(), TEXT("add a block clause at"), ClassVersePath, FString::FromInt(Index));
	const TSharedPtr<FVerseCodeModelBlockClause> BlockClause = Added.Pin();
	return BlockClause.IsValid() ? BlockClause->GetNodePath()->ToString() : FString();
}

void UVerseCodeModelTools::RemoveBlockClause(const FString& ClassVersePath, int32 Index)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->RemoveBlockClause(Index), TEXT("remove the block clause at"), ClassVersePath, FString::FromInt(Index));
	}
}

void UVerseCodeModelTools::MoveBlockClause(const FString& ClassVersePath, int32 Index, int32 ToIndex)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	if (const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath))
	{
		FinishEdit(ChangeScope, Class->MoveBlockClause(Index, ToIndex), TEXT("move the block clause at"), ClassVersePath, FString::FromInt(Index));
	}
}

void UVerseCodeModelTools::SetBlockClauseBody(const FString& ClassVersePath, int32 Index, const FString& BodyText)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	if (const TSharedPtr<FVerseCodeModelBlockClause> BlockClause = Class.IsValid() ? FindMutableBlockClause(*Class, Index) : nullptr)
	{
		FinishEdit(ChangeScope, BlockClause->SetBodyText(BodyText), TEXT("set the body of the block clause at"), ClassVersePath, FString::FromInt(Index));
	}
}

namespace VerseCodeModelToolsetPrivate
{

/** The shape named ShapeName; null with a script error raised when none is defined. */
static TSharedPtr<const FVerseShape> FindShape(const FString& ShapeName)
{
	const TSharedPtr<const FVerseShape> Shape = FVerseShapeLibrary::Find(FName(ShapeName));
	if (!Shape.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("No shape is named '%s'; DefineShape defines one."), *ShapeName));
	}
	return Shape;
}

static FString DefineShapeOrRaise(bool bRead, FVerseShape&& Shape, const FText& Error)
{
	if (!bRead)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("The shape does not read: %s"), *Error.ToString()));
		return FString();
	}
	const FString Name = Shape.Name.ToString();
	FVerseShapeLibrary::Define(MoveTemp(Shape));
	return Name;
}

static const TCHAR* LexResolution(EVerseShapeResolution Resolution)
{
	switch (Resolution)
	{
	case EVerseShapeResolution::Resolved:
		return TEXT("Resolved");
	case EVerseShapeResolution::ByName:
		return TEXT("ByName");
	case EVerseShapeResolution::Unresolved:
		return TEXT("Unresolved");
	default:
		return TEXT("NotApplicable");
	}
}

static FVerseCodeModelShapeRow MakeShapeRow(const FVerseShapeRow& Row)
{
	FVerseCodeModelShapeRow Info;
	Info.Index = Row.Index;
	Info.NodePath = Row.NodePath.ToString();
	Info.bOpaque = Row.IsOpaque();
	Info.Alternative = Row.Alternative;
	Info.Key = Row.Key;
	Info.Text = Row.Text;
	for (const FVerseShapeBinding& Binding : Row.Bindings)
	{
		FVerseCodeModelShapeBindingInfo& Hole = Info.Holes.AddDefaulted_GetRef();
		Hole.Hole = Binding.Hole.ToString();
		Hole.Text = Binding.Text;
		Hole.Items = Binding.ItemTexts;
		Hole.NodePath = Binding.ListStart != INDEX_NONE ? Binding.ListPath.ToString() : (Binding.NodePaths.IsEmpty() ? FString() : Binding.NodePaths[0].ToString());
		Hole.Attribute = Binding.Attribute.IsNone() ? FString() : Binding.Attribute.ToString();
		Hole.Referent = Binding.Referent.ToString();
		Hole.bResolved = Binding.Resolution == EVerseShapeResolution::Resolved;
		Info.Values.Add(Hole.Hole, Binding.Text);
	}
	return Info;
}

static FVerseCodeModelShapeEditInfo MakeEditInfo(const FVerseShapeEditResult& Result)
{
	FVerseCodeModelShapeEditInfo Info;
	Info.RowIndex = Result.RowIndex;
	Info.RowKey = Result.RowKey;
	Info.IndexRemap = Result.IndexRemap;
	return Info;
}

} // namespace VerseCodeModelToolsetPrivate

FString UVerseCodeModelTools::DefineShape(const FString& ShapeJson)
{
	FVerseShape Shape;
	FText Error;
	const bool bRead = FVerseShapes::FromJson(ShapeJson, Shape, Error);
	return VerseCodeModelToolsetPrivate::DefineShapeOrRaise(bRead, MoveTemp(Shape), Error);
}

FString UVerseCodeModelTools::DefineShapeFromPattern(const FString& ShapeName, const FString& Within, const FString& Pattern)
{
	FVerseShape Shape;
	FText Error;
	const bool bRead = FVerseShapes::FromPattern(FName(ShapeName), Within, Pattern, Shape, Error);
	return VerseCodeModelToolsetPrivate::DefineShapeOrRaise(bRead, MoveTemp(Shape), Error);
}

TArray<FString> UVerseCodeModelTools::ListShapes()
{
	TArray<FString> Names;
	for (const FName Name : FVerseShapeLibrary::GetNames())
	{
		Names.Add(Name.ToString());
	}
	return Names;
}

FString UVerseCodeModelTools::GetShapeJson(const FString& ShapeName)
{
	const TSharedPtr<const FVerseShape> Shape = VerseCodeModelToolsetPrivate::FindShape(ShapeName);
	return Shape.IsValid() ? FVerseShapes::ToJson(*Shape) : FString();
}

TArray<FString> UVerseCodeModelTools::ListShapeNatives()
{
	TArray<FString> Entries;
	for (const FName Id : FVerseShapeNatives::GetIds())
	{
		const TSharedPtr<const FVerseShapeNative> Native = FVerseShapeNatives::Find(Id);
		Entries.Add(FString::Printf(TEXT("native %s: %s"), *Id.ToString(), Native.IsValid() ? *Native->Description : TEXT("")));
	}
	for (const FName Id : FVerseShapeEditHooks::GetIds())
	{
		const TSharedPtr<const FVerseShapeEditHook> Hook = FVerseShapeEditHooks::Find(Id);
		Entries.Add(FString::Printf(TEXT("hook %s: %s"), *Id.ToString(), Hook.IsValid() ? *Hook->Description : TEXT("")));
	}
	return Entries;
}

TArray<FVerseCodeModelShapeRow> UVerseCodeModelTools::ReadShape(const FString& ClassVersePath, const FString& ShapeName)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<FVerseCodeModelShapeRow> Rows;
	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TSharedPtr<const FVerseShape> Shape = Class.IsValid() ? FindShape(ShapeName) : nullptr;
	if (Shape.IsValid())
	{
		for (const FVerseShapeRow& Row : FVerseShapes::Read(*Class, *Shape).Rows)
		{
			Rows.Add(MakeShapeRow(Row));
		}
	}
	return Rows;
}

int32 UVerseCodeModelTools::FindShapeRow(const FString& ClassVersePath, const FString& ShapeName, const FString& Key)
{
	using namespace VerseCodeModelToolsetPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TSharedPtr<const FVerseShape> Shape = Class.IsValid() ? FindShape(ShapeName) : nullptr;
	const FVerseShapeRead Read = Shape.IsValid() ? FVerseShapes::Read(*Class, *Shape) : FVerseShapeRead();
	const FVerseShapeRow* Row = Read.FindRow(Key);
	return Row != nullptr ? Row->Index : INDEX_NONE;
}

TArray<FVerseCodeModelShapeChoice> UVerseCodeModelTools::GetShapeHoleChoices(const FString& ClassVersePath, const FString& ShapeName, FName Hole)
{
	using namespace VerseCodeModelToolsetPrivate;

	TArray<FVerseCodeModelShapeChoice> Choices;
	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(ClassVersePath);
	const TSharedPtr<const FVerseShape> Shape = Class.IsValid() ? FindShape(ShapeName) : nullptr;
	if (Shape.IsValid() && Shape->FindHole(Hole) == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Shape '%s' has no hole $%s."), *ShapeName, *Hole.ToString()));
		return Choices;
	}
	for (const FVerseShapeChoice& Choice : Shape.IsValid() ? FVerseShapes::GetChoices(*Class, *Shape, Hole) : TArray<FVerseShapeChoice>())
	{
		FVerseCodeModelShapeChoice& Info = Choices.AddDefaulted_GetRef();
		Info.Label = Choice.Label;
		Info.Text = Choice.Text;
		Info.VersePath = Choice.VersePath.ToString();
	}
	return Choices;
}

FVerseCodeModelShapeEditInfo UVerseCodeModelTools::SetShapeHole(const FString& ClassVersePath, const FString& ShapeName, int32 RowIndex, FName Hole, const FString& Text)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<const FVerseShape> Shape = FindClass(ClassVersePath).IsValid() ? FindShape(ShapeName) : nullptr;
	if (!Shape.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return FVerseCodeModelShapeEditInfo();
	}
	const FVerseShapeEditResult Result = FVerseShapeEdits::SetHole(ChangeScope, MakeVersePath(ClassVersePath), *Shape, RowIndex, Hole, Text);
	FinishEdit(ChangeScope, Result.bOk, *FString::Printf(TEXT("set $%s of"), *Hole.ToString()), ClassVersePath, FString::Printf(TEXT("%s row %d"), *ShapeName, RowIndex));
	return MakeEditInfo(Result);
}

FVerseCodeModelShapeEditInfo UVerseCodeModelTools::AddShapeRow(const FString& ClassVersePath, const FString& ShapeName, const TMap<FString, FString>& Values, int32 Index)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<const FVerseShape> Shape = FindClass(ClassVersePath).IsValid() ? FindShape(ShapeName) : nullptr;
	if (!Shape.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return FVerseCodeModelShapeEditInfo();
	}
	TMap<FName, FString> HoleValues;
	for (const TPair<FString, FString>& Value : Values)
	{
		HoleValues.Add(FName(Value.Key), Value.Value);
	}
	const FVerseShapeEditResult Result = FVerseShapeEdits::Create(ChangeScope, MakeVersePath(ClassVersePath), *Shape, Index < 0 ? INDEX_NONE : Index, HoleValues);
	FinishEdit(ChangeScope, Result.bOk, TEXT("add row"), ClassVersePath, ShapeName);
	return MakeEditInfo(Result);
}

FVerseCodeModelShapeEditInfo UVerseCodeModelTools::RemoveShapeRow(const FString& ClassVersePath, const FString& ShapeName, int32 RowIndex)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<const FVerseShape> Shape = FindClass(ClassVersePath).IsValid() ? FindShape(ShapeName) : nullptr;
	if (!Shape.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return FVerseCodeModelShapeEditInfo();
	}
	const FVerseShapeEditResult Result = FVerseShapeEdits::Remove(ChangeScope, MakeVersePath(ClassVersePath), *Shape, RowIndex);
	FinishEdit(ChangeScope, Result.bOk, TEXT("remove row"), ClassVersePath, FString::Printf(TEXT("%s row %d"), *ShapeName, RowIndex));
	return MakeEditInfo(Result);
}

FVerseCodeModelShapeEditInfo UVerseCodeModelTools::MoveShapeRow(const FString& ClassVersePath, const FString& ShapeName, int32 RowIndex, int32 ToIndex)
{
	using namespace VerseCodeModelToolsetPrivate;
	FVerseEditScope ChangeScope = JoinEditTransaction(MakeVersePath(ClassVersePath));

	const TSharedPtr<const FVerseShape> Shape = FindClass(ClassVersePath).IsValid() ? FindShape(ShapeName) : nullptr;
	if (!Shape.IsValid())
	{
		ChangeScope.Fail(FText::GetEmpty());
		return FVerseCodeModelShapeEditInfo();
	}
	const FVerseShapeEditResult Result = FVerseShapeEdits::Move(ChangeScope, MakeVersePath(ClassVersePath), *Shape, RowIndex, ToIndex);
	FinishEdit(ChangeScope, Result.bOk, TEXT("move row"), ClassVersePath, FString::Printf(TEXT("%s row %d"), *ShapeName, RowIndex));
	return MakeEditInfo(Result);
}
