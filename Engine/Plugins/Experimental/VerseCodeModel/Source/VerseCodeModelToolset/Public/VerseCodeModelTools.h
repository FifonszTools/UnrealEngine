// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelNode.h"
#include "ToolsetCore/ToolsetProvider.h"
#include "Types/VerseCodeModelEffect.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelToolsetTypes.h"

#include "VerseCodeModelTools.generated.h"

/**
 * Reads and edits Verse classes through the editor's code model: the classes a project declares, their
 * members and values, and the source a save would write. Values and declarations travel as Verse source
 * text. Edits are held in memory until Save rewrites the class's file, and enter the editor's undo history
 * only when a transaction is open around the call (unreal.ScopedEditorTransaction from Python); Save does
 * not build, RequestVerseBuild does, and the next Verse build discards unsaved edits.
 *
 * Classes are named by Verse path (/Domain.com/Module/class_name). Values inside a class are named by a
 * dotted path from a field name, through archetype members and array indices: Tint.R, Slots.0.Material.
 *
 * A module holds data members and functions of its own, as a class does: every tool that reads or edits a field, a
 * function or a value takes a module's path where it says ClassVersePath, and Save writes the module's edits. What
 * only a class has (supertypes, overrides, block clauses, specifiers) takes a class. A module's edits do not enter the
 * undo history, which records classes only.
 */
UCLASS(MinimalAPI)
class UVerseCodeModelTools : public UObject, public IToolsetProvider
{
	GENERATED_BODY()

public:
	/** Whether a Verse program has been built this session. Every other tool raises until one has. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static bool IsProgramAvailable();

	/**
	 * Where the code model stands against the Verse builds: Available, Building or LastBuildFailed; how many programs it has
	 * taken in, which moves at each build and so tells a caller that unsaved edits were discarded; and whether the last
	 * build succeeded, with what the compiler said about it. Answers before any build too, unlike the other tools.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelBuildInfo GetBuildInfo();

	/**
	 * Whether the last Verse build declared VersePath, this session's edits aside: false for a class added and not built,
	 * true for one RemoveClass took out until a build no longer has it. GetVersePathKind answers with the edits.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static bool ProgramHasVersePath(const FString& VersePath);

	/**
	 * The class at ClassVersePath as GetClassInfo gives it, but only when the model already holds it: one a tool read,
	 * added, generated or edited. Nothing is read from the program, so it answers while a build runs. A class not held is
	 * no error: the result's VersePath is empty.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelClassInfo GetHeldClassInfo(const FString& ClassVersePath);

	/**
	 * Drop every unsaved edit and put each class back as the last Verse build compiled it, as a build of unchanged files
	 * would: added classes are forgotten, removals and renames put back, saved files left as they are. Not undoable, and
	 * the undo entries of earlier edits no longer apply. Refused while the last build is not Available.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void DiscardEdits();

	/** What kind of declaration a Verse path names; Unknown for a path the program does not declare. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static EVersePathKind GetVersePathKind(const FString& VersePath);

	/**
	 * Verse paths of the classes, interfaces and structs the built program declares under a module path. A
	 * class added this session is not listed until it is saved and built.
	 * @param RootVersePath The module to list under; empty lists the whole program.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> ListClasses(const FString& RootVersePath = TEXT(""));

	/**
	 * Verse paths of the classes, interfaces and structs whose declaration carries an `@attribute` of a given attribute
	 * class, without loading any of them.
	 * @param AttributeClassVersePath Path of the attribute class, as FVerseCodeModelClassInfo::Attributes lists it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> ListClassesWithAttribute(const FString& AttributeClassVersePath);

	/**
	 * A module as the model has it: its submodules, the classes it declares itself, whether a class can be authored into it,
	 * and its own data members and functions, which this reads. What AddClass and AddModule made is listed, what RemoveClass
	 * and RemoveModule took out is not.
	 * Raises for a path that names no module.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelModuleInfo GetModuleInfo(const FString& ModuleVersePath);

	/**
	 * The classes the module declares itself, not those of its submodules, that are SupertypeVersePath or derive from it,
	 * with this session's edits to their supertypes. Reads each class of the module. Raises for a path that names no module.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> GetModuleClassesDerivedFrom(const FString& ModuleVersePath, const FString& SupertypeVersePath);

	/**
	 * A class, interface or struct as the model has it, with this session's edits: its kind, file, supertypes, access levels,
	 * specifiers, effects and attributes, and where it stands against the last build. Raises for a path that names no class.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelClassInfo GetClassInfo(const FString& ClassVersePath);

	/**
	 * Whether a save can write Access as the level of a declaration: every level but epic_internal, which the access tools
	 * neither set nor replace outside a generated class, whose declaration no save writes. A refusal is the answer, not an error.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanRewriteAccess(EVerseCodeModelAccess Access);

	/**
	 * Whether code at ContextVersePath may read the definition at TargetVersePath, by the compiler's access rules. The
	 * context is a module, class or function; any other definition is checked from the scope declaring it. A context or
	 * target the last build has not compiled, such as a class AddClass made, is allowed and reported unverified where the
	 * compiler cannot tell. Refused while no Verse build has succeeded since the last failed one. Raises only for a path
	 * that names nothing.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanRead(const FString& ContextVersePath, const FString& TargetVersePath);

	/** Whether code at ContextVersePath may assign the var at TargetVersePath: it may read it, and the level its `var` states allows it. As CanRead. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanWrite(const FString& ContextVersePath, const FString& TargetVersePath);

	/**
	 * Whether code at ContextVersePath may construct the class or struct at TargetVersePath: it may read it, its
	 * constructor access allows it, and it is neither an interface nor abstract. As CanRead.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanConstruct(const FString& ContextVersePath, const FString& TargetVersePath);

	/**
	 * Whether the class at ClassVersePath may name the class or interface at SupertypeVersePath as a supertype: it may read
	 * it and its constructor access allows it, as the compiler requires of every supertype. AddSupertype checks more,
	 * such as the class's effects. As CanRead.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanInherit(const FString& ClassVersePath, const FString& SupertypeVersePath);

	/**
	 * Whether the class at ClassVersePath may override the inherited member at MemberVersePath, by the compiler's access
	 * rules: as CanRead, except that a protected member is allowed. As CanRead.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanOverride(const FString& ClassVersePath, const FString& MemberVersePath);

	/**
	 * Whether the class, struct or interface at TargetVersePath may be written with a bare `@attribute` of the attribute class
	 * at AttributeClassVersePath: the attribute class allows the target's kind, as its @attribscope_ attributes say, and the
	 * target may read it. The attribute class as the last build compiled it: one it has not is refused.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanApplyAttribute(const FString& TargetVersePath, const FString& AttributeClassVersePath);

	/**
	 * The same for a member of the class at ClassVersePath: the attribute class carries @attribscope_data for a Field,
	 * @attribscope_function for a Function, and the class may read it. Any other MemberKind is refused.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanApplyMemberAttribute(const FString& ClassVersePath, EVerseCodeModelNodeKind MemberKind, const FString& AttributeClassVersePath);

	/**
	 * Whether AddBlockClause would take a block clause, with the same parameters: refused for an interface, a struct, a
	 * <predicts> class, a class being removed, and an Index past the clauses there are; unverified for a class no build has
	 * seen. The body is left to the next Verse build, as AddBlockClause leaves it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanAddBlockClause(const FString& ClassVersePath, const FString& BodyText = TEXT(""), int32 Index = -1);

	/**
	 * Whether a class macro may state Effects, `class<transacts>`, for any class: refused for an effect a class may not
	 * state and for effects that cannot be stated together. What a given class adds to that, its specifiers, fields and
	 * supertypes, SetClassEffects checks.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanStateClassEffects(const TArray<EVerseCodeModelEffect>& Effects);

	/** Every class and interface a class derives from, transitively. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> GetSupertypes(const FString& ClassVersePath);

	/** Every class that derives from a class or implements an interface, transitively. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> GetImplementors(const FString& ClassVersePath);

	/**
	 * What Save writes when it saves VersePath, VersePath first. For a class: every other unsaved class of its file, and the
	 * classes a rename of it respelled. For a module: every unsaved class and other module whose members the same files
	 * declare, then the classes a rename of its members respelled. GetVersePathKind tells modules from classes. What to ask
	 * whether anything is unsaved.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> GetSavedWith(const FString& VersePath);
	/**
	 * What a reference value declared as TypeText may name, with this session's edits: for `subtype(t)` the classes that
	 * are t or derive from it, an added class among them and a removed one not, less those a constraint such as
	 * `castable_subtype(t)` does not admit; for an enumeration, its enumerators. Empty for a type that holds no reference.
	 * Raises for text that is not a type.
	 * @param TypeText The type as a declaration in the class spells it, as ChangeFieldType takes it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> GetReferenceCandidates(const FString& ClassVersePath, const FString& TypeText);

	/**
	 * The constants an initializer declared as TypeText may name from the class: the module-level data definitions, not
	 * var, of that type that the class may read, sorted by path, as the last Verse build declares them. Raises for text
	 * that is not a type.
	 * @param TypeText The type as a declaration in the class spells it, as ChangeFieldType takes it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> GetConstantCandidates(const FString& ClassVersePath, const FString& TypeText);

	/**
	 * The attribute classes a bare `@attribute` may name before the declaration of the class, struct or interface at
	 * ClassVersePath: those CanApplyAttribute allows, among every class deriving from `attribute`.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> GetAttributeCandidates(const FString& ClassVersePath);

	/**
	 * The members of a class, its own by default or including those inherited from its supertypes. ClassVersePath may name a
	 * module: its own data members, read from every file of it, which inherits nothing.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FVerseCodeModelFieldInfo> GetFields(const FString& ClassVersePath, EVerseCodeModelFieldFilter Filter = EVerseCodeModelFieldFilter::Own);

	/**
	 * The field declared at FieldVersePath, `/Domain.com/Module/a_class/AField`, as GetFields gives it: found by its own path,
	 * so a field a class only inherits is not found under that class's path. A data member of a module is found under the
	 * module's path. A field renamed since the last build is found at the path it was built under too. Raises for a path that
	 * names no field.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelFieldInfo GetFieldInfo(const FString& FieldVersePath);

	/** What Name means in the class, or the module ClassVersePath names: whether it declares a field or function of that name, has one inherited, or more than one. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelMemberNameInfo GetMemberNameInfo(const FString& ClassVersePath, FName Name);

	/**
	 * State who may set a var the class declares, `var<private> X<public>:int`, narrower than who may read it. Refused for a
	 * field that is no var, for an override, for epic_internal on any class but a generated one, and for scoped, which names its modules: see SetFieldVarScopedAccess.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFieldVarAccess(const FString& ClassVersePath, FName FieldName, EVerseCodeModelAccess Access);

	/** State that only the given modules may set a var the class declares, `var<scoped{/Domain.com/Module}>`, each as its Verse path, at least one. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFieldVarScopedAccess(const FString& ClassVersePath, FName FieldName, const TArray<FString>& Scopes);

	/** Take the level off a var's `var`, so whoever reads it may set it. Refused for an override and a declaration on its way out. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void ClearFieldVarAccess(const FString& ClassVersePath, FName FieldName);

	/**
	 * Write an `@attribute` before the declaration of a member the class declares. Refused on an override, on a declaration on
	 * its way out, for an attribute a data member may not carry or the class may not read, and for one it already has.
	 * @param AttributeVersePath The attribute class, or for `@name("...")` the constructor.
	 * @param ArgumentsText Empty for `@name`, which also puts back one the source writes; a string literal, `"Rate"`, for
	 *        `@name("Rate")`, whose constructor is not checked until the next Verse build; otherwise the arguments as an
	 *        archetype of the attribute class, `bound{Parameter := "Rate"}`.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddFieldAttribute(const FString& ClassVersePath, FName FieldName, const FString& AttributeVersePath, const FString& ArgumentsText = TEXT(""));

	/** Take off every attribute of a member the class declares that AttributeVersePath names, by its class or its constructor. Refused where AddFieldAttribute is, and for one it does not have. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveFieldAttribute(const FString& ClassVersePath, FName FieldName, const FString& AttributeVersePath);

	/**
	 * Write Verse source to a value inside the arguments of the member's `@name{...}` of that attribute class, as SetValue writes
	 * a member's. Refused for an attribute with no such arguments, and one the member does not have.
	 * @param ValuePath A dotted path inside the arguments, `Parameter`; empty for the arguments whole.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFieldAttributeValue(const FString& ClassVersePath, FName FieldName, const FString& AttributeClassVersePath, const FString& ValuePath, const FString& ValueText);

	/** Whether SetFieldStorage would take Storage: refused for a member that does not declare its own storage here, such as an override, and for var in a struct. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetFieldStorage(const FString& ClassVersePath, FName FieldName, EVerseCodeModelFieldStorage Storage);

	/**
	 * Whether SetFieldAccess would take Access: refused for a member that does not declare its own level here, for a level the
	 * source states that a save does not rewrite, for epic_internal on any class but a generated one, for anything but public in a struct, and for scoped, which
	 * names its modules (CanSetFieldScopedAccess).
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetFieldAccess(const FString& ClassVersePath, FName FieldName, EVerseCodeModelAccess Access);

	/** Whether SetFieldScopedAccess would take Scopes: refused as CanSetFieldAccess refuses, and for an empty list or one that is not Verse paths. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetFieldScopedAccess(const FString& ClassVersePath, FName FieldName, const TArray<FString>& Scopes);

	/**
	 * Whether AddFieldAttribute would take the attribute with ArgumentsText. `@name("...")` comes back unverified: its constructor
	 * is not known to the model until the next Verse build reads it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanAddFieldAttribute(const FString& ClassVersePath, FName FieldName, const FString& AttributeVersePath, const FString& ArgumentsText = TEXT(""));

	/** A member's whole declaration as Verse source, in the form AddFields accepts. ClassVersePath may name a module, for one of its own. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString GetFieldText(const FString& ClassVersePath, FName FieldName);

	/**
	 * The functions of a class, its own by default or including those inherited from its supertypes. A class may
	 * declare one name more than once; each function's Signature tells the function tools which one is meant.
	 * ClassVersePath may name a module: its own functions, read from every file of it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FVerseCodeModelFunctionInfo> GetFunctions(const FString& ClassVersePath, EVerseCodeModelFieldFilter Filter = EVerseCodeModelFieldFilter::Own);

	/**
	 * The function declared at FunctionVersePath, `/Domain.com/Module/a_class/AFunction`, as GetFunctions gives it: found by its
	 * own path, so a function a class only inherits is not found under that class's path; a module's under the module's path. Raises for a path that names no
	 * function, and for one that names several overloads without a Signature to pick one.
	 * @param Signature Which overload, as GetFunctions reports it; empty when the class declares the name once.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelFunctionInfo GetFunctionInfo(const FString& FunctionVersePath, const FString& Signature = TEXT(""));

	/**
	 * Write an `@attribute` before the declaration of a function the class declares. Refused for a function the source already
	 * declares, whose attributes a save does not write: add the function, or replace its declaration with ReplaceFunction. Also
	 * refused on an override, on a declaration on its way out, for an attribute a function may not carry, and for one it has.
	 * @param ArgumentsText As AddFieldAttribute takes it: empty, a string literal, or an archetype of the attribute class.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddFunctionAttribute(const FString& ClassVersePath, FName FunctionName, const FString& AttributeVersePath, const FString& ArgumentsText = TEXT(""), const FString& Signature = TEXT(""));

	/** Take off every attribute of a function the class declares that AttributeVersePath names. Refused where AddFunctionAttribute is, and for one it does not have. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveFunctionAttribute(const FString& ClassVersePath, FName FunctionName, const FString& AttributeVersePath, const FString& Signature = TEXT(""));

	/**
	 * Write Verse source to a value inside the arguments of the function's `@name{...}` of that attribute class, as SetValue
	 * writes a member's. Refused for an attribute with no such arguments, and one the function does not have.
	 * @param ValuePath A dotted path inside the arguments; empty for the arguments whole.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFunctionAttributeValue(const FString& ClassVersePath, FName FunctionName, const FString& AttributeClassVersePath, const FString& ValuePath, const FString& ValueText, const FString& Signature = TEXT(""));

	/**
	 * Whether SetFunctionAccess would take Access: refused for an override, which inherits its level, for a level the source
	 * states that a save does not rewrite, for epic_internal on any class but a generated one, and for scoped, which names its modules (CanSetFunctionScopedAccess).
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetFunctionAccess(const FString& ClassVersePath, FName FunctionName, EVerseCodeModelAccess Access, const FString& Signature = TEXT(""));

	/** Whether SetFunctionScopedAccess would take Scopes: refused as CanSetFunctionAccess refuses, and for an empty list or one that is not Verse paths. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetFunctionScopedAccess(const FString& ClassVersePath, FName FunctionName, const TArray<FString>& Scopes, const FString& Signature = TEXT(""));

	/** Whether AddFunctionAttribute would take the attribute with ArgumentsText. `@name("...")` comes back unverified, as CanAddFieldAttribute answers. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanAddFunctionAttribute(const FString& ClassVersePath, FName FunctionName, const FString& AttributeVersePath, const FString& ArgumentsText = TEXT(""), const FString& Signature = TEXT(""));

	/**
	 * A function's whole declaration as Verse source, body included and preceded by the file's `using` lines, in
	 * the form AddFunction and ReplaceFunction accept. ClassVersePath may name a module, for one of its own.
	 * @param Signature Which overload, as GetFunctions reports it; leave empty when the class declares the name once.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString GetFunctionText(const FString& ClassVersePath, FName FunctionName, const FString& Signature = TEXT(""));

	/**
	 * The block clauses of a class, its own only, in the order they run when an instance is created, with this
	 * session's edits. The order says nothing about where a clause sits among the fields and functions.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FVerseCodeModelBlockClauseInfo> GetBlockClauses(const FString& ClassVersePath);

	/**
	 * The body of a function as a tree, flattened in document order: statements, conditions, calls, their arguments,
	 * down to each identifier and literal, each with its path. Read from the last Verse build, with what each name
	 * resolved to, or from the text alone once the declaration was edited this session, with nothing resolved. Empty
	 * for a function without a body.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FVerseCodeModelExprInfo> GetFunctionBody(const FString& ClassVersePath, FName FunctionName, const FString& Signature = TEXT(""));

	/**
	 * Whether code in a function body or a block clause may read the definition at TargetVersePath: CanRead from the
	 * function, or from the class of the block clause. Raises for a body path or a target that names nothing.
	 * @param BodyPath The body as GetFunctionBody and GetBlockClauses name it: "OnReceive", "Pick(:float)", "block[0]".
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanBodyRead(const FString& ClassVersePath, const FString& BodyPath, const FString& TargetVersePath);

	/** Whether code in a function body or a block clause may construct the class or struct at TypeVersePath, `type{}`: CanConstruct from where CanBodyRead checks. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanBodyConstruct(const FString& ClassVersePath, const FString& BodyPath, const FString& TypeVersePath);

	/** The value at a dotted path as Verse source, in the form SetValue accepts. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString GetValueText(const FString& ClassVersePath, const FString& ValuePath);

	/** Whether SetValue would take Text as the value at a dotted path: a value, or a declaration's initializer. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static bool CanImportValueText(const FString& ClassVersePath, const FString& ValuePath, const FString& Text);

	/** Whether AddFields or AddFunction would take Text: the declaration of a member or a function of the class, or of a class whose members it takes. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static bool CanImportMemberText(const FString& ClassVersePath, const FString& Text);

	/**
	 * The value at a dotted path: its kind, type, Verse text and the element names to descend with. Under an initializer
	 * held as an expression the path goes on into the expression, to a literal: see GetValueExpression.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelValueInfo GetValueInfo(const FString& ClassVersePath, const FString& ValuePath);

	/**
	 * The expression of an initializer the model holds as an expression, a call or arithmetic, as a tree flattened in
	 * document order, the way GetFunctionBody gives a body: the call, its callee, its arguments, down to each identifier
	 * and literal, each with its path. A literal's path is a value path, which every value tool takes: `Tilt.0` for the
	 * first argument of `Tilt:rotation = MakeRotationFromYawPitchRollDegrees(45.0, 0.0, 0.0)`, `Spin.0.Up` for a member
	 * of an archetype passed as the first argument, so GetValueInfo reads the number and SetValue writes it. The path
	 * of any other node names no value. Empty for a value held otherwise.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FVerseCodeModelExprInfo> GetValueExpression(const FString& ClassVersePath, const FString& ValuePath);

	/**
	 * Read Verse source as a value of the type TypeText, as an initializer in the class reads it, without setting anything:
	 * what SetValue would make of it, its kind and parts. The value is held by nothing, so its ValueText is empty: DisplayText
	 * shows it. Raises for a type text that is not a type, and for text that is not a value of the type.
	 * @param TypeText The type as a declaration in the class spells it, as ChangeFieldType takes it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelValueInfo ParseValueText(const FString& ClassVersePath, const FString& TypeText, const FString& ValueText);

	/**
	 * Insert a default element at Index into the array at a dotted path the class declares itself; the elements from Index on
	 * move up one. Index may be the element count, to append.
	 * @return The new element's value path, `Counts.1`; empty when refused.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString InsertArrayElement(const FString& ClassVersePath, const FString& ValuePath, int32 Index);

	/** Move the array element at a dotted path such as `Counts.0` to ToIndex, counted after it is taken out; the elements between shift by one. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void MoveArrayElement(const FString& ClassVersePath, const FString& ElementValuePath, int32 ToIndex);

	/**
	 * Insert an entry at Index into the map at a dotted path, its key and value at the defaults of their types, which SetValue
	 * then sets; the entries from Index on move up one. Index may be the entry count, to append.
	 * @return The new entry's value path, `Scores.1`; empty when refused.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString InsertMapEntry(const FString& ClassVersePath, const FString& ValuePath, int32 Index);

	/** Move the map entry at a dotted path such as `Scores.0` to ToIndex, counted after it is taken out. A map's order is the order a save writes its entries in. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void MoveMapEntry(const FString& ClassVersePath, const FString& EntryValuePath, int32 ToIndex);

	/**
	 * Rename the member an archetype initializes, at a dotted path such as `Surface.Roughness`, after the member was renamed in
	 * its class. Refused for a name the archetype does not initialize and for a new name it already does.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RenameArchetypeMember(const FString& ClassVersePath, const FString& MemberValuePath, FName NewName);

	/** Make the asset value at a dotted path name another object, `/Game/Meshes/SM_Rock.SM_Rock`, of the same asset class. SetValue takes the same as `MakeAsset(...)` text. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetAssetObjectPath(const FString& ClassVersePath, const FString& ValuePath, const FString& ObjectPath);

	/**
	 * Make the reference value at a dotted path, an enumerator or a class under `subtype(t)`, name the definition at
	 * DefinitionVersePath. GetReferenceCandidates lists what its type allows; this does not check it, and the next Verse build does.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetReferencedVersePath(const FString& ClassVersePath, const FString& ValuePath, const FString& DefinitionVersePath);

	/**
	 * Replace the expression of an initializer the model holds as an expression, a call or arithmetic, with ExpressionText.
	 * Refused for text that is no initializer: several statements, a definition, an assignment, a `return`, a loop.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetValueExpression(const FString& ClassVersePath, const FString& ValuePath, const FString& ExpressionText);

	/**
	 * Make an initializer held as an expression the name of the module-level constant at DefinitionVersePath, spelled as the
	 * class reaches it. Refused for a constant GetConstantCandidates does not list for the value's type.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void NameValueDefinition(const FString& ClassVersePath, const FString& ValuePath, const FString& DefinitionVersePath);

	/**
	 * Whether the value at a dotted path can be written from scratch as Verse source: an archetype of a class that can be
	 * instantiated, and containers whose every element can be. A literal always can; an unsupported value or a member
	 * whose default is unknown cannot.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanInstantiateValue(const FString& ClassVersePath, const FString& ValuePath);

	/** Whether SetValueExpression would take ExpressionText at the value: an initializer the model holds as an expression, and text that spells one expression an initializer may be. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetValueExpression(const FString& ClassVersePath, const FString& ValuePath, const FString& ExpressionText);

	/** Whether NameValueDefinition would take DefinitionVersePath: a constant GetConstantCandidates lists for the value's type. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanNameValueDefinition(const FString& ClassVersePath, const FString& ValuePath, const FString& DefinitionVersePath);

	/** A class's declaration as Verse source with its unsaved edits applied, in the form ImportClass accepts. A generated class, which no file declares, is exported from the model alone. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString GetClassText(const FString& ClassVersePath);

	/**
	 * A class's declaration alone, regenerated from the model: no `using` lines, every name spelled plain, nothing elided.
	 * What a host embeds where those names are in scope, such as the Verse asset manifest; GetClassText is the form to paste.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString GetClassDeclarationText(const FString& ClassVersePath);

	/** The source text of a declaration as it is on disk. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString GetSourceText(const FString& VersePath);

	/**
	 * Where the class's declaration sits in the text GetSourceText gives, as the last Verse build parsed it: the span of its
	 * `class(...)` expression, which starts on the declaration's line after `name :=`. Not found for a class no build has
	 * seen. Raises for a path that names no class.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelTextRangeInfo GetClassDeclarationRange(const FString& ClassVersePath);

	/**
	 * Write SourceText as the whole of the class's source file, where the next Verse build reads it. The model is not told:
	 * its classes change with that build. Not undoable, and nothing of the model's unsaved edits is written: Save writes
	 * those. Refused for a class whose source may not be written by hand (see GetClassInfo's bIsSourceEditable) and when the
	 * file cannot be written.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SaveSourceText(const FString& ClassVersePath, const FString& SourceText);

	/** The name of the class, interface or struct a Verse text declares, `my_class` for `my_class<public> := class {}`; empty when it declares none. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString GetClassNameFromText(const FString& ClassText);

	/**
	 * How code in the class spells a reference to the definition at TargetVersePath: its simple name where the class's scope
	 * reaches it by name, otherwise the name read through the nearest definition it does reach, `module.a_class`. Access is
	 * not checked (see CanRead). Empty when no name in scope leads to it, which takes a `using` first, and for a member of a
	 * class the class does not derive from. Raises for a class or target that names nothing.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString SpellReference(const FString& ClassVersePath, const FString& TargetVersePath);

	/** The source file Save would write for a class, with the unsaved edits applied. A generated class, which no file declares, gives its declaration as GetClassDeclarationText does. Writes nothing. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString PreviewClassSource(const FString& ClassVersePath);

	/** The semantic tree under a declaration, as the compiler prints it. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString PrintAst(const FString& VersePath);

	/** The syntax tree under a declaration: node types and source positions. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString PrintVst(const FString& VersePath);

	/**
	 * Declare a new empty public class. The next Save writes it to a file of its own, class_name.verse in the module's folder.
	 * @param ClassVersePath Path of the class to add; its parent must be a module of this project.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddClass(const FString& ClassVersePath);

	/**
	 * Whether AddModule would declare a module at ModuleVersePath: refused, with the reason, for a path already declared, a
	 * parent that is no module, a dependency's module, a file of the module's name already there.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanAddModule(const FString& ModuleVersePath);

	/**
	 * Declare a new empty public module, `name<public> := module:`, in a file of its own named after it in the folder of
	 * the module that declares it, in memory until Save. Its path takes AddFields, AddFunction and AddClass before
	 * any build. Raises unless CanAddModule.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddModule(const FString& ModuleVersePath);

	/**
	 * Whether RemoveModule would take the module out: refused for one that declares anything (a class, a member, a
	 * submodule), a folder module, a package's root, a dependency's module.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanRemoveModule(const FString& ModuleVersePath);

	/**
	 * Take out an empty module: one AddModule made is forgotten; one the source declares is left out of its file by the next
	 * Save, and a file left with nothing in it is deleted. `using` lines that name it are left for the next build to
	 * report. RestoreRemovedModule brings it back until the save. Raises unless CanRemoveModule.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveModule(const FString& ModuleVersePath);

	/** RemoveModule with every class, member and submodule the module declares, which go with it at Save. Raises where RemoveModule does, emptiness apart. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveModuleCascading(const FString& ModuleVersePath);

	/** Undo RemoveModule for a module the source declares, until its save. Raises for one not being removed. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RestoreRemovedModule(const FString& ModuleVersePath);

	/**
	 * Take a class out. One added this session is forgotten at once. One a source file declares is left out of that file
	 * by the next Save of a class the file still declares, and a Verse build that still has it puts it back. Until
	 * then the class is gone to every read and its path is not free to AddClass. What names the class elsewhere is left
	 * as written.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveClass(const FString& ClassVersePath);

	/**
	 * Put back a class RemoveClass took out, as it was: kept, or still to be inserted, with its edits. Refused for a path that
	 * names no class being removed, such as one AddClass made alone, which RemoveClass forgets at once.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RestoreRemovedClass(const FString& ClassVersePath);

	/**
	 * Make a generated class the user's: it keeps its members, and the next Save writes it to a file of its own,
	 * class_name.verse in the module's folder. Refused for a class that is already the user's.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AuthorClass(const FString& ClassVersePath);

	/**
	 * Rename the class's overrides of the member at MemberVersePath, which was renamed from OldName to NewName, and point
	 * them at it. RenameField and RenameFunction do this already for every class they reach; this is for a class they did not.
	 * @param MemberVersePath The renamed member in the class that declares it, by either of its names.
	 * @param Signature For a function, which overload, as GetFunctions reports it; empty for a field or a name declared once.
	 * @return The overrides renamed, by Verse path; none when the class overrides nothing of that member.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static TArray<FString> RenameOverridesOf(const FString& ClassVersePath, const FString& MemberVersePath, FName OldName, FName NewName, const FString& Signature = TEXT(""));

	/**
	 * Write an `@attribute` of the attribute class before the class's declaration: bare, or `@name{...}` from ArgumentsText.
	 * With no arguments, one the source writes and an edit took off is put back as the source writes it. Refused for an
	 * attribute the class may not carry (see CanApplyAttribute), one it already has, and arguments that are not an archetype of
	 * the attribute class.
	 * @param ArgumentsText Empty for `@name`; otherwise the arguments as an archetype of the attribute class, `marker{Note := "x"}`.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddClassAttribute(const FString& ClassVersePath, const FString& AttributeClassVersePath, const FString& ArgumentsText = TEXT(""));

	/** Take the class's attribute of that attribute class off its declaration, whatever form the source writes it in. Refused for one it does not have. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveClassAttribute(const FString& ClassVersePath, const FString& AttributeClassVersePath);

	/**
	 * Write Verse source to a value inside the arguments of the class's attribute of that class, as SetValue writes a member's.
	 * Refused for a bare attribute, which has no arguments, and one the class does not have.
	 * @param ValuePath A dotted path inside the arguments, `Note` or `Tags.0`; empty for the arguments whole.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetClassAttributeValue(const FString& ClassVersePath, const FString& AttributeClassVersePath, const FString& ValuePath, const FString& ValueText);

	/** Whether SetClassAccess would take Access: refused for a level the source states that a save does not rewrite, for epic_internal on any class but a generated one, for private and protected on a class, and for scoped, which names its modules (CanSetClassScopedAccess). */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetClassAccess(const FString& ClassVersePath, EVerseCodeModelAccess Access);

	/** Whether SetClassScopedAccess would take Scopes: refused as CanSetClassAccess refuses, and for an empty list or one that is not Verse paths. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetClassScopedAccess(const FString& ClassVersePath, const TArray<FString>& Scopes);

	/** Whether SetClassConstructorAccess would take Access: refused for an interface, for a level the source states that a save does not rewrite, for epic_internal on any class but a generated one, for private, for protected on a struct, and for scoped (CanSetClassConstructorScopedAccess). */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetClassConstructorAccess(const FString& ClassVersePath, EVerseCodeModelAccess Access);

	/** Whether SetClassConstructorScopedAccess would take Scopes: refused as CanSetClassConstructorAccess refuses, and for an empty list or one that is not Verse paths. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetClassConstructorScopedAccess(const FString& ClassVersePath, const TArray<FString>& Scopes);

	/** Whether AddClassSpecifier would take Specifier: refused for one the class's kind does not take, unique without allocating effects, and a class on its way out. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanAddClassSpecifier(const FString& ClassVersePath, EVerseCodeModelClassSpecifier Specifier);

	/** Whether SetClassEffects would take Effects, by the rules SetClassEffects lists. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanSetClassEffects(const FString& ClassVersePath, const TArray<EVerseCodeModelEffect>& Effects);

	/** Whether AddClassEffect would take Effect: CanSetClassEffects of the effects stated and Effect. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanAddClassEffect(const FString& ClassVersePath, EVerseCodeModelEffect Effect);

	/** Whether RemoveClassEffect would take Effect off: refused for one not stated, else CanSetClassEffects of the effects left. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanRemoveClassEffect(const FString& ClassVersePath, EVerseCodeModelEffect Effect);

	/** Whether AddSupertype would take SupertypeVersePath: a class or interface the class may inherit and the model can write, whose construction its effects allow. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanAddSupertype(const FString& ClassVersePath, const FString& SupertypeVersePath);

	/** Whether AddClassAttribute would take the attribute with ArgumentsText: refused as AddClassAttribute refuses. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FVerseCodeModelCheckResult CanAddClassAttribute(const FString& ClassVersePath, const FString& AttributeClassVersePath, const FString& ArgumentsText = TEXT(""));

	/**
	 * Rename a class, in memory until its save: the class and its members move to the new path, and every class that
	 * names it is respelled where it does, in its supertypes, declared types, archetypes and function bodies; those
	 * classes are saved with this one. Definitions outside classes are not respelled. Refused for a name that is not
	 * an identifier or that the module already declares, and for a generated class.
	 * @return The class's new Verse path; empty when refused.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString RenameClass(const FString& ClassVersePath, FName NewName);

	/**
	 * Declare a new empty public interface in a file of its own in the module's folder. Edited and read with the class
	 * functions, which apply an interface's rules to it; GetClassInfo reports its Kind.
	 * @param InterfaceVersePath Path of the interface to add; its parent must be a module of this project.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddInterface(const FString& InterfaceVersePath);

	/**
	 * Declare a new empty public struct in a file of its own in the module's folder. Edited and read with the class
	 * functions, which apply a struct's rules to it; GetClassInfo reports its Kind.
	 * @param StructVersePath Path of the struct to add; its parent must be a module of this project.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddStruct(const FString& StructVersePath);

	/**
	 * Declare a new empty public class in memory only, as a generator does for a class the Verse asset manifest will
	 * declare on the next build. Never saved; a build neither drops nor refreshes it; declaring it again replaces it.
	 * @param ClassVersePath Path of the class; refused over a class the user added or edited, or one a source file declares.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddGeneratedClass(const FString& ClassVersePath);

	/**
	 * Declare a new class from Verse source, as GetClassText spells it: its supertypes, members and functions are
	 * taken, nested types are skipped.
	 * @param ClassText A class, interface or struct declaration, optionally preceded by `using` lines.
	 * @param ClassVersePath Path of the class to add; nothing may be declared there yet.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void ImportClass(const FString& ClassText, const FString& ClassVersePath);

	/** Refused for epic_internal on any class but a generated one, and for scoped, which names its modules: see SetClassScopedAccess. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetClassAccess(const FString& ClassVersePath, EVerseCodeModelAccess Access);

	/**
	 * Make the class scoped to the given modules, `name<scoped{/Domain.com/Module}>`.
	 * @param Scopes The modules' Verse paths as Verse spells them, at least one.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetClassScopedAccess(const FString& ClassVersePath, const TArray<FString>& Scopes);

	/** State who may construct the class, as `class<internal>` does. Refused for an interface, for epic_internal on any class but a generated one, and for scoped, which names its modules: see SetClassConstructorScopedAccess. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetClassConstructorAccess(const FString& ClassVersePath, EVerseCodeModelAccess Access);

	/** State that only the given modules may construct the class, `class<scoped{/Domain.com/Module}>`, each as its Verse path, at least one. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetClassConstructorScopedAccess(const FString& ClassVersePath, const TArray<FString>& Scopes);

	/** Drop the constructor access the class macro states, so constructing the class takes its own access level. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void ClearClassConstructorAccess(const FString& ClassVersePath);

	/**
	 * Put a specifier on the class macro, as `class<abstract>` does. Refused for unique on a class whose effects do not
	 * allocate. The build checks what else the compiler requires of it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddClassSpecifier(const FString& ClassVersePath, EVerseCodeModelClassSpecifier Specifier);

	/** Take a specifier off the class macro. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveClassSpecifier(const FString& ClassVersePath, EVerseCodeModelClassSpecifier Specifier);

	/**
	 * State these effect specifiers on the class macro, `class<transacts>`, in place of the ones it states; an empty
	 * list takes them all off. GetClassInfo reports them as Effects. Refused for an effect a class may not state
	 * (decides, suspends) and for effects that cannot be stated together (transacts with reads, writes, allocates or
	 * computes). Also refused: predicts on a class or an interface of user code, or on a class with a block clause;
	 * effects that do not allocate on a unique class or a class with a var field; effects that allow less than
	 * constructing a supertype needs. Whether the rest of the class fits the effects is checked by the next Verse build.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetClassEffects(const FString& ClassVersePath, const TArray<EVerseCodeModelEffect>& Effects);

	/**
	 * State one more effect specifier on the class macro, beside the ones it states. Refused as SetClassEffects refuses
	 * the resulting effects. To replace several effects at once, use SetClassEffects: here every step is checked.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddClassEffect(const FString& ClassVersePath, EVerseCodeModelEffect Effect);

	/** Take one effect specifier off the class macro. Refused for one it does not state, and as SetClassEffects refuses the effects left. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveClassEffect(const FString& ClassVersePath, EVerseCodeModelEffect Effect);

	/**
	 * Declare members from Verse source at the end of a class body.
	 * @param DeclarationText One member declaration, e.g. `Count<public>:int = 3` or
	 *        `var Tint<public>:color = color{R := 0.5}`, or one class declaration whose members and
	 *        supertypes are all taken. Types resolve from the class's scope; a full Verse path is accepted too.
	 * @return The names of the data members added; the functions of a class declaration are added and not
	 *         listed. A name already taken gets a numeric suffix. Nothing is added when any declaration does
	 *         not fit.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static TArray<FString> AddFields(const FString& ClassVersePath, const FString& DeclarationText);

	/** Drop a member the class itself declares. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveField(const FString& ClassVersePath, FName FieldName);

	/** Rename a member in its declaration. References to it elsewhere are not updated. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RenameField(const FString& ClassVersePath, FName FieldName, FName NewFieldName);

	/**
	 * Give a member the class itself declares another type, and that type's default as its value: the kind's zero,
	 * an empty array, an unset option, a class's own defaults, an enumeration's first enumerator.
	 * @param DeclaredTypeText The type as a declaration in the class spells it: `logic`, `int`, `float`, `string`,
	 *        a class, enumeration or alias by name or full Verse path, `subtype(t)`, or `[]` or `?` of any of these.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void ChangeFieldType(const FString& ClassVersePath, FName FieldName, const FString& DeclaredTypeText);

	/**
	 * Give a member the class itself declares without an initializer another type, written as the type alone: what
	 * narrows an override, `Owner<override>:some_subclass`. Refused for a member with an initializer, whose value is
	 * what spells its type: ChangeFieldType gives one another type and that type's default.
	 * @param DeclaredTypeText The type, spelled as ChangeFieldType takes it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFieldType(const FString& ClassVersePath, FName FieldName, const FString& DeclaredTypeText);

	/**
	 * Write Verse source to the value at a dotted path. The value keeps its type; the text must spell that
	 * type: `7` onto an int, `color{R := 0.5}` onto a color archetype, `array{1, 2}` onto an array,
	 * `MakeAsset(mesh, "/Game/...")` onto an asset. Nothing is written when any part does not fit.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetValue(const FString& ClassVersePath, const FString& ValuePath, const FString& ValueText);

	/**
	 * Set the char or char32 at a dotted path to a character given as its number: a UTF-8 code unit, 0 to 255, for a char,
	 * a Unicode code point for a char32. SetValue takes the same as Verse source: `'a'`, `0o41`, `0u1F600`.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetCharValue(const FString& ClassVersePath, const FString& ValuePath, int32 Code);

	/**
	 * Set the rational at a dotted path to the fraction Numerator over Denominator, held in lowest terms. Refused for a zero
	 * denominator. SetValue takes the same as Verse source: `3`, `2/3`, or `2/3 or 0`, the form a save writes a fraction in.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetRationalValue(const FString& ClassVersePath, const FString& ValuePath, int64 Numerator, int64 Denominator);

	/**
	 * Append a default element to the array at a dotted path the class declares itself.
	 * @return	The new element's value path, e.g. `Counts.2`; empty when the array cannot hold another element.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString AddArrayElement(const FString& ClassVersePath, const FString& ValuePath);

	/**
	 * Give an archetype's member at a dotted path, e.g. `Surface.Roughness`, a value where the archetype writes none: an
	 * inherited member, or one whose default is unknown (GetValueInfo's Kind is UnknownDefault). It starts from the value the
	 * class declares for an inherited member, from the type's default for an unknown one, and the next save writes it whatever
	 * SetValue then sets it to.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddMemberInitializer(const FString& ClassVersePath, const FString& ValuePath);

	/** Remove the array element at a dotted path such as `Counts.0`; the elements after it move down one index. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveArrayElement(const FString& ClassVersePath, const FString& ElementValuePath);

	/**
	 * Make the option at a dotted path hold a value: the default of its value type when it held none, which SetValue then
	 * sets. An option that is already set keeps the value it holds.
	 * @return	The held value's path, e.g. `Limit.Value`; empty when the path names no option.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString SetOption(const FString& ClassVersePath, const FString& ValuePath);

	/** Make the option at a dotted path hold no value, which Verse spells `false`. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void UnsetOption(const FString& ClassVersePath, const FString& ValuePath);

	/**
	 * Append an entry to the map at a dotted path, its key and its value at the defaults of their types, which SetValue then
	 * sets at `<entry>.0` for the key and `<entry>.1` for the value. The new key may equal another entry's until it is set.
	 * @return	The new entry's value path, e.g. `Scores.2`; empty when the map cannot hold another entry.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString AddMapEntry(const FString& ClassVersePath, const FString& ValuePath);

	/** Remove the map entry at a dotted path such as `Scores.0`; the entries after it move down one index. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveMapEntry(const FString& ClassVersePath, const FString& EntryValuePath);

	/** Refused for epic_internal on any class but a generated one, and for scoped, which names its modules: see SetFieldScopedAccess. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFieldAccess(const FString& ClassVersePath, FName FieldName, EVerseCodeModelAccess Access);

	/** Make a member the class declares scoped to the given modules, each as its Verse path, at least one. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFieldScopedAccess(const FString& ClassVersePath, FName FieldName, const TArray<FString>& Scopes);

	/**
	 * Make a member the class itself declares a `var`, or a plain value again. Refused for an override, whose
	 * storage must match the member it shadows, and for a struct member, which cannot be var.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFieldStorage(const FString& ClassVersePath, FName FieldName, EVerseCodeModelFieldStorage Storage);

	/** Make the class redeclare an inherited member with <override>, so SetValue can change it here. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void OverrideField(const FString& ClassVersePath, FName FieldName);

	/** Drop the class's override of an inherited member, restoring the supertype's value. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void ClearFieldOverride(const FString& ClassVersePath, FName FieldName);

	/**
	 * Declare a function from Verse source at the end of a class body.
	 * @param DeclarationText One function declaration, body included, e.g. `Twice<public>(X:int):int = X * 2`,
	 *        optionally preceded by `using` lines. With <override> it redeclares an inherited function here.
	 * @return The name declared. A name already taken gets a numeric suffix. Empty when the text does not fit.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString AddFunction(const FString& ClassVersePath, const FString& DeclarationText);

	/** Drop a function the class itself declares. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveFunction(const FString& ClassVersePath, FName FunctionName, const FString& Signature = TEXT(""));

	/** Rename a function in its declaration. Calls to it elsewhere are not updated. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RenameFunction(const FString& ClassVersePath, FName FunctionName, FName NewFunctionName, const FString& Signature = TEXT(""));

	/**
	 * Rename the parameter at a zero-based index and its uses in the function's body. A member access such as
	 * `Other.Name` and the left of a `:=` are left alone. Calls passing it by name, `?Name := ...`, are not updated.
	 * Refused for a name another parameter of the function has.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RenameFunctionParameter(const FString& ClassVersePath, FName FunctionName, int32 ParameterIndex, const FString& NewName, const FString& Signature = TEXT(""));

	/**
	 * Append a parameter to a function the class declares, leaving the others as they are.
	 * @param ParameterText One parameter as Verse spells it: `Count:int`, `?Times:int = 2`. Refused for a name the
	 *        function's other parameters have.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddFunctionParameter(const FString& ClassVersePath, FName FunctionName, const FString& ParameterText, const FString& Signature = TEXT(""));

	/** Drop the parameter at a zero-based index. The body is kept, so a use of it left there no longer compiles. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveFunctionParameter(const FString& ClassVersePath, FName FunctionName, int32 ParameterIndex, const FString& Signature = TEXT(""));

	/**
	 * Give the parameter at a zero-based index another type, keeping its name, default and `?`.
	 * @param TypeText The type as Verse spells it in a declaration: `float`, `[]int`, `(/Verse.org/Simulation:)agent`.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFunctionParameterType(const FString& ClassVersePath, FName FunctionName, int32 ParameterIndex, const FString& TypeText, const FString& Signature = TEXT(""));

	/** Give a function another return type, spelled as SetFunctionParameterType takes it. The body is kept, so it may no longer compile. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFunctionReturnType(const FString& ClassVersePath, FName FunctionName, const FString& TypeText, const FString& Signature = TEXT(""));

	/**
	 * Replace a function's body. Refused for one without a body, native or abstract.
	 * @param BodyText The statements starting at no indentation, as FVerseCodeModelFunctionInfo::BodyText gives them;
	 *        empty writes `{}`.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFunctionBody(const FString& ClassVersePath, FName FunctionName, const FString& BodyText, const FString& Signature = TEXT(""));

	/**
	 * The body of the block clause at Index as a tree, flattened as GetFunctionBody flattens a function's: each row's
	 * path starts at the clause ("block[0].1"), and is what the statement tools take.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FVerseCodeModelExprInfo> GetBlockClauseBody(const FString& ClassVersePath, int32 Index);

	/**
	 * Add a block clause to a class: statements run when an instance is created, in the order the class's block
	 * clauses are listed. Refused for an interface and for a struct, which Verse allows none in. On save it is written
	 * in the class body; where among the fields and functions is not the caller's to choose. The body's rules (no
	 * <decides>, no <suspends>, <transacts> callees) are checked by the next Verse build.
	 * @param BodyText The statements at no indentation; empty for an empty block.
	 * @param Index The position among the class's block clauses, as GetBlockClauses lists them; -1 adds it last.
	 * @return The new clause's path, "block[2]"; empty when refused.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString AddBlockClause(const FString& ClassVersePath, const FString& BodyText, int32 Index = -1);

	/** Remove the block clause at Index, as GetBlockClauses lists them; the ones after it move up. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveBlockClause(const FString& ClassVersePath, int32 Index);

	/** Move the block clause at Index so that it is at ToIndex among the class's block clauses; fields and functions stay where they are. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void MoveBlockClause(const FString& ClassVersePath, int32 Index, int32 ToIndex);

	/** Replace the whole body of the block clause at Index with BodyText, statements at no indentation. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetBlockClauseBody(const FString& ClassVersePath, int32 Index, const FString& BodyText);

	/**
	 * Insert statements into a block of a function body or of a block clause, leaving the rest of the body as written.
	 * Refused for a block of a function the class inherits: override the function first.
	 * @param BlockPath The block's path as GetFunctionBody reports it: the function's name for its body ("OnReceive",
	 *        or "Pick(:float)" for an overload), or a block under it ("OnReceive.1.Then", "OnReceive.1.Condition");
	 *        for a block clause, its path as GetBlockClauses reports it ("block[0]"), or a block under it.
	 * @param Index Where the first new statement goes, up to the statement count; -1 appends.
	 * @param Text One or more statements at no indentation, each becoming a statement of the block in order.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void InsertStatement(const FString& ClassVersePath, const FString& BlockPath, int32 Index, const FString& Text);

	/** Remove the statement at StatementPath ("OnReceive.1", "OnReceive.1.Then.0", "block[0].1") from its block. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveStatement(const FString& ClassVersePath, const FString& StatementPath);

	/**
	 * Write Comment above the statement at StatementPath, each of its lines as a `#` line, in place of the lines there;
	 * empty takes them away. Refused for an expression that is not a statement on a line of its own, such as a
	 * condition or an argument, and for a body the class inherits.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetStatementComment(const FString& ClassVersePath, const FString& StatementPath, const FString& Comment);

	/**
	 * Replace the expression at ExprPath with Text, which has to spell one expression: a statement, a condition, a call's
	 * callee ("OnReceive.1.Condition.2.Value.Callee") or argument, an array element, in a function body or a block
	 * clause ("block[0].1"). Refused for a function's whole body, which SetFunctionBody replaces, for a block clause's,
	 * which SetBlockClauseBody replaces, and for a body the class inherits.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void ReplaceExpr(const FString& ClassVersePath, const FString& ExprPath, const FString& Text);

	/** Refused for epic_internal on any class but a generated one, for scoped, which names its modules (see SetFunctionScopedAccess), and for an override, which inherits its level. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFunctionAccess(const FString& ClassVersePath, FName FunctionName, EVerseCodeModelAccess Access, const FString& Signature = TEXT(""));

	/** Make a function the class declares scoped to the given modules, each as its Verse path, at least one. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void SetFunctionScopedAccess(const FString& ClassVersePath, FName FunctionName, const TArray<FString>& Scopes, const FString& Signature = TEXT(""));

	/**
	 * Rewrite a function's whole declaration, written in its place on save. The text must declare the same name,
	 * say <override> exactly when the function overrides, and not be native. An access level the text states is
	 * taken; one it leaves unsaid stays as it was.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void ReplaceFunction(const FString& ClassVersePath, FName FunctionName, const FString& DeclarationText, const FString& Signature = TEXT(""));

	/** Make the class redeclare an inherited function with <override> and a body that calls the inherited one. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void OverrideFunction(const FString& ClassVersePath, FName FunctionName, const FString& Signature = TEXT(""));

	/** Drop the class's override of an inherited function. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void ClearFunctionOverride(const FString& ClassVersePath, FName FunctionName, const FString& Signature = TEXT(""));

	/**
	 * Name a class or interface in the class's super list, or put back the one the source writes when an edit took it off.
	 * Refused as CanAddSupertype answers: for a type the class may not inherit or the model cannot write, and for one whose
	 * construction does more than the class's effects allow.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void AddSupertype(const FString& ClassVersePath, const FString& SupertypeVersePath);

	/** Take a supertype out of the class's super list. Refused for one the class does not name. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RemoveSupertype(const FString& ClassVersePath, const FString& SupertypeVersePath);

	/**
	 * Define a shape: one declaration that reads a convention's statements in a block as rows, creates them, and
	 * addresses each editable part. Replaces a shape of the same name. Raises with the reason when the JSON does not
	 * read. JSON:
	 *
	 *   { "shape": "quest_handler", "within": "OnEvent", "insert": "before-last",
	 *     "pattern": "if ($E := $EventType[Event], $$$Guards):\n    return $Factory()",
	 *     "alternatives": ["...another spelling..."],
	 *     "holes": { "EventType": { "kind": "Identifier", "constraint": { "subtype_of": "/x/event" }, "choices": "Types" },
	 *                "Factory": { "kind": "Identifier", "native": "SomeNativeId", "choices": "Functions" } },
	 *     "defaults": { "E": "E" }, "key": ["EventType", "Factory"], "hooks": ["OverrideOnCreate", "ClearBareOverride"] }
	 *
	 * Patterns are Verse with holes: `$Name` binds one expression, or a name where a name stands (`$E := ...` binds the
	 * definition's name); `$$$Name` binds a run of statements or arguments, possibly empty; `$_` matches anything.
	 * "within" is the function whose body holds the rows ("OnEvent"), or a block under it ("OnEvent.0.Then").
	 * "insert" is where AddShapeRow puts a row given no index: "end" (default), "start" or "before-last".
	 * A hole's "kind" restricts what it binds, by the node kinds GetFunctionBody reports: Block, If, Loop, Return,
	 * Definition, Assignment, Invocation, ArchetypeExpr, Identifier, Literal, ArrayExpr, Operator, Opaque (a cast
	 * reads as an Invocation). A dotted name such as `Guild.Make_x` is one Identifier (Make_x read through Guild), so a
	 * hole of kind Identifier binds `Make_x` and `Guild.Make_x` alike. A hole on a name (`$E := ...`) binds text, not a
	 * node, so it never has a referent. A constraint is one of
	 * {"refers_to": path}, {"subtype_of": path} (a class deriving from path, or a function returning one; a path is a
	 * Verse path or a bare class name, looked up in the module of the class read),
	 * {"spells": text}, {"same": hole}, {"native": id}; "fallback": "name" (default), "accept" or "reject" decides one
	 * that needs a referent the body does not have, as after any edit until the next build. "choices" is where
	 * GetShapeHoleChoices looks: "Types" (classes of the class's module satisfying its subtype_of), "Functions" (the
	 * parameterless functions the class has, own or inherited, and those of the classes its fields hold, as
	 * `Field.Function`, whose return type satisfies its subtype_of), or a native id. "defaults" fill holes AddShapeRow is not given
	 * and may name other holes as $Name; a sequence hole defaults to empty. "key" names the holes whose texts identify
	 * a row across edits. "hooks" are edit hooks by id, run around the edits (see ListShapeNatives).
	 * @return The shape's name.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString DefineShape(const FString& ShapeJson);

	/** Define a shape from one pattern, its holes unconstrained, reading the block Within names. See DefineShape. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FString DefineShapeFromPattern(const FString& ShapeName, const FString& Within, const FString& Pattern);

	/** The shapes defined this session, by name: those DefineShape made and those the editor's panels define. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> ListShapes();

	/** A defined shape as the JSON DefineShape reads, pretty-printed. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static FString GetShapeJson(const FString& ShapeName);

	/**
	 * The ids a shape may name, each as "Id: what it does": natives (for a "native" constraint or "choices") first,
	 * then edit hooks (for "hooks"), each list prefixed "native " or "hook ".
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FString> ListShapeNatives();

	/**
	 * Every statement of the class's own block the shape reads, in order: a row per match with what each hole bound,
	 * and an opaque row for each statement no pattern matches. None for a class without the block (one that only
	 * inherits the function). Row indices are statement positions: the index the edits below take.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FVerseCodeModelShapeRow> ReadShape(const FString& ClassVersePath, const FString& ShapeName);

	/**
	 * The index of the row whose key is Key, or -1: how a row is found again after edits that moved it. A key is made of
	 * hole texts, so setting a key hole gives the row a new key, which the edit returns as RowKey.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static int32 FindShapeRow(const FString& ClassVersePath, const FString& ShapeName, const FString& Key);

	/** The values a picker offers for a hole (named without the `$`), from the hole's "choices". */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"), Category = "VerseCodeModel")
	static TArray<FVerseCodeModelShapeChoice> GetShapeHoleChoices(const FString& ClassVersePath, const FString& ShapeName, FName Hole);

	/**
	 * Write Text into what Hole (named without the `$`) bound in the row at RowIndex, and nothing else: an expression is replaced by Text
	 * parsed, a name set to it, a sequence's statements replaced by those Text spells one per line ("" for none).
	 * Refused, with the edit put back, when the row no longer reads as the shape with Text in the hole (a constraint
	 * the new text fails, say).
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FVerseCodeModelShapeEditInfo SetShapeHole(const FString& ClassVersePath, const FString& ShapeName, int32 RowIndex, FName Hole, const FString& Text);

	/**
	 * Add a row of the shape's first pattern, each hole filled from Values (hole name to text) or else its default.
	 * @param Index Where the row goes among the block's statements, up to their count; -1 for the shape's "insert" rule.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FVerseCodeModelShapeEditInfo AddShapeRow(const FString& ClassVersePath, const FString& ShapeName, const TMap<FString, FString>& Values, int32 Index = -1);

	/** Remove the row at RowIndex. Refused for an opaque row. */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FVerseCodeModelShapeEditInfo RemoveShapeRow(const FString& ClassVersePath, const FString& ShapeName, int32 RowIndex);

	/**
	 * Move the row at RowIndex to ToIndex among the block's statements, counted after it is taken out; the
	 * statements between shift by one. Refused for an opaque row.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static FVerseCodeModelShapeEditInfo MoveShapeRow(const FString& ClassVersePath, const FString& ShapeName, int32 RowIndex, int32 ToIndex);

	/**
	 * Write the unsaved edits of a class or a module to disk. A class: its source file. A module: every file that declares
	 * an unsaved edit of the module's own data members and functions, since a module is spread over files. Each file is
	 * regenerated whole, with the other unsaved classes and module members it declares, so formatting may change; the
	 * classes a rename respelled are written too. Files are checked out of source control first, or marked for add when
	 * new. Not undoable. Does not build: a new class stays Unknown to the Verse program until the next Verse build runs.
	 * Raises for a path that names no class and no module, a member's path included, and when a file could not be written.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void Save(const FString& VersePath);
	/**
	 * Schedule an incremental Verse build of the project, which is what turns saved classes into ones the
	 * program knows. Returns before the build runs: poll GetVersePathKind or GetClassInfo until the saved
	 * class resolves.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"), Category = "VerseCodeModel")
	static void RequestVerseBuild();
};
