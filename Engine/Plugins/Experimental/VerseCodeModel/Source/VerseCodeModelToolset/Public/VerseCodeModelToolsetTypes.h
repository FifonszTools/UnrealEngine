// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/ObjectMacros.h"

#include "VerseCodeModelToolsetTypes.generated.h"

/**
 * The answer of a check tool: whether the edit it asks about would be accepted, without making it. A refusal is an
 * answer, not a script error; a check raises only for an argument that names nothing.
 */
USTRUCT(BlueprintType)
struct FVerseCodeModelCheckResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bAllowed = false;

	/**
	 * Allowed, but the compiler could not verify it yet: something it involves exists only in the model so far, such as a
	 * class AddClass made, and the next Verse build decides.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bUnverified = false;

	/** Why it is refused or unverified; empty when it is allowed outright. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Reason;
};

/** What a part of a declared type is to the part it is formed from, as FVerseCodeModelTypeInfo lists them. */
UENUM(BlueprintType)
enum class EVerseCodeModelTypePartRole : uint8
{
	/** The declared type itself, first in the list. */
	Declared,
	/** An argument a parametric class is given: int in `box(int)`. */
	TypeArgument,
	/** An element of a tuple: int and float in `tuple(int, float)`. */
	TupleElement,
	/** The key of a map: int in `[int]string`. */
	MapKey,
	/** The value of a map: string in `[int]string`. */
	MapValue
};

/**
 * One part of a declared type. A type's structure is a list of them: the declared type first, and each part before the
 * parts its terminal is formed from, so `[]?box(int)` lists `[]?box(int)`, then int as the argument of box.
 */
USTRUCT(BlueprintType)
struct FVerseCodeModelTypeInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelTypePartRole Role = EVerseCodeModelTypePartRole::Declared;

	/** The index in the list of the part whose terminal this one is formed from; -1 for the declared type. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 Parent = INDEX_NONE;

	/** The part as a declaration spells it, a named type by its simple name: `[]?box(int)`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Text;

	/** The outermost kind: Array for `[]?int`, the terminal kind for a part with no former. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelTypeKind Kind = EVerseCodeModelTypeKind::Unsupported;

	/** The formers applied over the terminal, outermost first, each as the kind it makes: Array, then Option for `[]?int`. Empty for `int`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<EVerseCodeModelTypeKind> Formers;

	/** The kind under every former: Int for `[]?int`, Named for `?box(int)`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelTypeKind TerminalKind = EVerseCodeModelTypeKind::Unsupported;

	/** The terminal as a declaration spells it, with its type arguments: `box(int)` for `[]?box(int)`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString TerminalText;

	/** The definition a Named terminal names, under any formers; empty for any other terminal. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString VersePath;

	/** What the Subtype former adds, Castable for `castable_subtype(t)`; None without one. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelSubtypeConstraint SubtypeConstraint = EVerseCodeModelSubtypeConstraint::None;

	/** Whether the model has a form for every part of it; false for `?t` of a type parameter t, a weak map, a function type. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsSupported = false;
};

/**
 * An access level as a declaration states it, with this session's edits, and as the source states it. The same for a
 * class, its constructor, a member and the `var` of a field.
 */
USTRUCT(BlueprintType)
struct FVerseCodeModelAccessInfo
{
	GENERATED_BODY()

	/** The level as the next save writes it. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelAccess Level = EVerseCodeModelAccess::Internal;

	/** The level as a declaration spells it: `public`, `scoped{/Domain.com/Module}`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Text;

	/** Whether the declaration states the level, as opposed to taking the default. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsExplicit = false;

	/** The modules a scoped level names, as Verse spells them; empty for every other level. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> Scopes;

	/** Scopes as Verse paths, which lowercase a domain: what the path tools take. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> ScopeVersePaths;

	/** The level as the source states it, before this session's edits. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelAccess SourceLevel = EVerseCodeModelAccess::Internal;

	/** Whether the source states a level. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsExplicitInSource = false;

	/** The modules the source's scoped level names, as Verse spells them. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> SourceScopes;

	/** Whether an edit made the level, or whether it is stated, differ from the source. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsChanged = false;
};

/** How far the code model can be trusted, which follows the Verse builds. */
UENUM(BlueprintType)
enum class EVerseCodeModelBuildState : uint8
{
	/** The last build succeeded: the tools answer from it, and edit and save. */
	Available,
	/** A build is running: nothing that needs a program is answered until it completes. */
	Building,
	/** The last build that compiled anything failed: answers come from what it left, and nothing is extracted, added or saved. */
	LastBuildFailed
};

/** One thing the Verse compiler said about a build, at a place in a source file. */
USTRUCT(BlueprintType)
struct FVerseCodeModelDiagnosticInfo
{
	GENERATED_BODY()

	/** The file, as the build knows it. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Path;

	/** One-based, as the compiler reports it. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 Line = 0;

	/** One-based, a byte offset into the UTF-8 line, as the compiler reports it. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 Column = 0;

	/** The span the diagnostic names, zero-based and end-exclusive. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 StartLine = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 StartColumn = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 EndLine = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 EndColumn = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Message;

	/** Whether it made the build fail, as opposed to a warning or a note. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsError = false;
};

/** Where the code model stands against the Verse builds, and what the last one said. */
USTRUCT(BlueprintType)
struct FVerseCodeModelBuildInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelBuildState State = EVerseCodeModelBuildState::Building;

	/** How many programs the model has taken in, failed builds included: it moves at each build, which discards unsaved edits. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int64 ProgramGeneration = 0;

	/** Whether there is a last build to report on: none before the first and while one runs. bSucceeded and Diagnostics are empty without one. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bHasProgram = false;

	/** Whether the last build compiled without an error. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bSucceeded = false;

	/** What the compiler said about the last build, errors, warnings and notes, in its order. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FVerseCodeModelDiagnosticInfo> Diagnostics;
};

/** A Verse module as the last Verse build declares it: a package, a folder, or one declared inline with `name := module:`. */
USTRUCT(BlueprintType)
struct FVerseCodeModelModuleInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString VersePath;

	/** Its direct submodules, by Verse path; GetModuleInfo on each descends. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> Submodules;

	/** The classes, interfaces and structs it declares itself, not those of its submodules, by Verse path. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> Classes;

	/** Whether the module has source in this project, so a class can be authored into it; false for one a dependency declares. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsEditable = false;

	/** Whether the module's own data members and functions carry an unsaved edit. Its classes report theirs, GetClassInfo's bIsModified. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsModified = false;

	/** The data members it declares itself, from every file of it, by Verse path: GetFieldInfo on each, or GetFields on the module. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> Fields;

	/** The functions it declares itself, by Verse path, once per overload: GetFunctions on the module gives each one's signature. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> Functions;
};

/** One `@attribute` written before a declaration, as the next save writes it. */
USTRUCT(BlueprintType)
struct FVerseCodeModelAttributeInfo
{
	GENERATED_BODY()

	/** What the source names: the constructor for `@name(...)`, the attribute class otherwise. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString VersePath;

	/** The attribute's class, whatever form it is written in. Empty for one a member was given by name, until a Verse build reads it back. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ClassVersePath;

	/** Whether it is written `@name("...")`, with Argument. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bHasArgument = false;

	/** The argument of `@name("...")`, the string without its quotes. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Argument;

	/**
	 * The arguments of `@name{...}`, or of a constructor on a class, as the model displays a value: `marker{Note := "hello"}`,
	 * every member the arguments hold. Empty for a bare `@name`.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ArgumentsText;
};

/** Where a declaration sits in its file's text: zero-based lines and columns, the end exclusive. */
USTRUCT(BlueprintType)
struct FVerseCodeModelTextRangeInfo
{
	GENERATED_BODY()

	/** False when there is no text to point into: a class no build has seen, or one the program holds without source. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsFound = false;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 StartLine = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 StartColumn = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 EndLine = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 EndColumn = 0;
};

/** A Verse class, interface or struct as the code model holds it, with its unsaved edits applied. */
USTRUCT(BlueprintType)
struct FVerseCodeModelClassInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString VersePath;

	/** Empty for a class added this session that has no file yet. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString SourceFilePath;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelClassKind Kind = EVerseCodeModelClassKind::Class;

	/** Superclass first, then interfaces, as the next save will write them. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> Supertypes;

	/** Each entry of Supertypes as the declaration spells it, with the type arguments a parametric one is given: `input_action(logic)`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> SupertypeTexts;

	/** Whether an instance of the class can be written from scratch, as an archetype member or array element. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bCanInstantiate = false;

	/** Whether Save can rewrite the source file. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsSourceEditable = false;

	/** Whether the declaration's file exists: false for a generated class and for an added class no save has written yet. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bHasSourceFileOnDisk = false;

	/** Verse paths of the attribute classes of the `@attribute`s written before the declaration. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> Attributes;
	/** The `@attribute`s written before the declaration, each with its arguments, in the order Attributes lists their classes. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FVerseCodeModelAttributeInfo> AttributeInfos;

	/** The path the last Verse build compiled the class under, which a rename leaves behind until a save and a build. Empty for a class no build has seen. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString SourceVersePath;

	/** Added this session and not built yet: the next save writes its declaration. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsDeclarationAdded = false;

	/**
	 * Taken out by RemoveClass: saves leave it out of its file until a build no longer has it. No tool finds a removed class
	 * (GetVersePathKind reads Unknown until RestoreRemovedClass), so a class a tool reports has this false.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsDeclarationRemoved = false;

	/** Who the declaration belongs to: the source the user writes, or a generator declaring it in memory, which no save writes. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelClassAuthorship Authorship = EVerseCodeModelClassAuthorship::Authored;

	/** Whether there are edits Save has not written yet. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsModified = false;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelAccess Access = EVerseCodeModelAccess::Internal;

	/** Whether the declaration states its access level, as opposed to taking the module's. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsAccessExplicit = false;

	/** The modules a scoped level names, as Verse spells them; empty for every other level. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> AccessScopes;

	/** The class's access level in full: Access, bIsAccessExplicit and AccessScopes, and what the source states. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FVerseCodeModelAccessInfo AccessInfo;

	/** Who may construct the class: what `class<internal>` states, or the class's own level when the macro states nothing. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelAccess ConstructorAccess = EVerseCodeModelAccess::Internal;

	/** Whether the class macro states who may construct the class, as `class<internal>` does. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsConstructorAccessExplicit = false;
	/**
	 * What the class macro states about who may construct the class, in full: the level, its scopes, and what the source
	 * states. Unlike ConstructorAccess, the level is not the class's own when the macro states none: bIsExplicit says it does.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FVerseCodeModelAccessInfo ConstructorAccessInfo;

	/** The class macro's specifiers, `class<abstract><unique>`, as the next save writes them. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<EVerseCodeModelClassSpecifier> Specifiers;

	/** The effect specifiers the class macro states, `class<transacts>`, as the next save writes them; empty when it states none. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<EVerseCodeModelEffect> Effects;
};

/** One parameter of a function as its declaration spells it. */
USTRUCT(BlueprintType)
struct FVerseCodeModelParameterInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Name;

	/** The type as a declaration spells it, a named one by its simple name: `[]agent` for `[](/Verse.org/Simulation:)agent`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString TypeText;

	/** The outermost kind: Array for `[]int`. Unsupported for a name the program does not have. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelTypeKind TypeKind = EVerseCodeModelTypeKind::Unsupported;

	/** The kind under every former: Int for `[]int`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelTypeKind TypeTerminalKind = EVerseCodeModelTypeKind::Unsupported;

	/** The definition a named type names, under any formers: agent's path for `[]agent`. Empty for a literal. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString TypeVersePath;

	/** The type part by part: its formers, type arguments, tuple elements, map key and value, subtype constraint. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FVerseCodeModelTypeInfo> TypeStructure;
};

/** One member of a class, with its current value spelled as Verse. */
USTRUCT(BlueprintType)
struct FVerseCodeModelFieldInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Name;

	/** The declaring path, which tells two inherited members of the same name apart. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString VersePath;

	/** The type as the declaration spells it, e.g. `int` or `[]color`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString DeclaredTypeText;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelTypeKind DeclaredTypeKind = EVerseCodeModelTypeKind::Unsupported;

	/** The definition the declared type names, under any array or option: color for `[]color`. Empty for a literal or unsupported type. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString DeclaredTypeVersePath;

	/** The class an archetype value instantiates, which may be a subtype of the declared type: M_Rock for `Surface:material = M_Rock{}`. Empty for any other value. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ArchetypeClassVersePath;

	/** The value as Verse source, in the form SetValue accepts. Empty for a value the model cannot spell. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ValueText;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelAccess Access = EVerseCodeModelAccess::Internal;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelFieldStorage Storage = EVerseCodeModelFieldStorage::Value;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelMemberOrigin Origin = EVerseCodeModelMemberOrigin::Declared;

	/** Declared by a supertype rather than by the class that was asked. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsInherited = false;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsModified = false;

	/** Save will drop this declaration, so the member reads as inherited again: what ClearFieldOverride leaves behind until the save. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsDeclarationRemoved = false;

	/** The argument of the declaration's @category attribute, as the editor groups members by; empty when it has none. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Category;

	/** The member's access level in full: Access, whether the declaration states it, its scopes, and what the source states. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FVerseCodeModelAccessInfo AccessInfo;

	/** The declared type part by part, as FVerseCodeModelParameterInfo::TypeStructure. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FVerseCodeModelTypeInfo> DeclaredTypeStructure;

	/** The path the last Verse build compiled the member under, which a rename leaves behind until a save and a build. Empty for a member no build has seen. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString SourceVersePath;

	/**
	 * Who may set a var, where that is narrower than who may read it: the level `var<private>` states, in full. bIsExplicit is
	 * false for a var that states none, which whoever reads it may set, and for a field that is no var.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FVerseCodeModelAccessInfo VarAccessInfo;

	/** Whether the field is declared with accessors, which run when it is read or set. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bHasAccessors = false;

	/** Whether the declaration gives the field a value, `X:int = 3`, rather than a type alone, `X:int`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bHasInitializer = false;

	/** The `@attribute`s written before the declaration, each with its arguments. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FVerseCodeModelAttributeInfo> AttributeInfos;

	/** For an override, the member it overrides, in the supertype declaring it. Empty for any other member. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString OverriddenVersePath;

	/** An override this session made, which the next save writes: what OverrideField leaves until then. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsOverridePending = false;
};

/** What a member name means in a class, as GetMemberNameInfo reads it. */
USTRUCT(BlueprintType)
struct FVerseCodeModelMemberNameInfo
{
	GENERATED_BODY()

	/** Whether the class itself declares a field or a function of that name. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsDeclaredOwn = false;

	/** Whether the class has a field or a function of that name, its own or inherited. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsDeclared = false;

	/** Whether more than one field or function of that name is in the class, own or inherited: overloads of a function, say, which then need a signature. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsAmbiguous = false;
};

/** One block clause of a class: a `block:` of its body, run when an instance is created. */
USTRUCT(BlueprintType)
struct FVerseCodeModelBlockClauseInfo
{
	GENERATED_BODY()

	/** The clause's position among the block clauses of its class, which is the order they run in and what names it. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 Index = 0;

	/** The clause as a path the statement tools take: "block[0]". */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Path;

	/** The body's statements as source, starting at no indentation. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString BodyText;

	/** Whether the clause has edits Save has not written: one added, moved or given another body this session. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsModified = false;
};

/** One function of a class. Its whole declaration, body included, is GetFunctionText. */
USTRUCT(BlueprintType)
struct FVerseCodeModelFunctionInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Name;

	/** The declaring path, which overloads of one name share. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString VersePath;

	/**
	 * The parameter types as the compiler spells them, which tells overloads apart: pass it as the Signature of a
	 * function tool. Empty for a function added this session until a Verse build has seen it; its ParametersText
	 * serves as the Signature until then.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Signature;

	/** The parameter list with its parentheses, e.g. `(Count:int, ?Label:string = "")`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ParametersText;

	/** ParametersText one parameter at a time. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FVerseCodeModelParameterInfo> Parameters;

	/** The body's statements as source, starting at no indentation; empty for a function without a body. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString BodyText;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ReturnTypeText;

	/** Every specifier on the call without the angle brackets: `transacts`, `decides`, `suspends`, `native`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> CallSpecifiers;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelFunctionImplementation Implementation = EVerseCodeModelFunctionImplementation::Declared;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelAccess Access = EVerseCodeModelAccess::Internal;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelMemberOrigin Origin = EVerseCodeModelMemberOrigin::Declared;

	/** Declared by a supertype rather than by the class that was asked. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsInherited = false;

	/** Declared <final>, so no class may override it. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsFinal = false;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsModified = false;

	/** The function's access level in full: Access, whether the declaration states it, its scopes, and what the source states. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FVerseCodeModelAccessInfo AccessInfo;

	/** The `@attribute`s written before the declaration, each with its arguments. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FVerseCodeModelAttributeInfo> AttributeInfos;

	/** For an override, the function it overrides, in the supertype declaring it. Empty for any other function. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString OverriddenVersePath;
};

/** A value inside a class, located by a dotted path, with what it holds and how to descend into it. */
USTRUCT(BlueprintType)
struct FVerseCodeModelValueInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelNodeKind Kind = EVerseCodeModelNodeKind::Unsupported;

	/** The type as the declaration spells it. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString DeclaredTypeText;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelTypeKind DeclaredTypeKind = EVerseCodeModelTypeKind::Unsupported;

	/** The definition the declared type names, under any array or option: color for `[]color`. Empty for a literal or unsupported type. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString DeclaredTypeVersePath;

	/** The class an archetype value instantiates, which may be a subtype of the declared type: M_Rock for `Surface:material = M_Rock{}`. Empty for any other value. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ArchetypeClassVersePath;

	/** The value as Verse source, in the form SetValue accepts. Empty for a value the model cannot spell. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ValueText;

	/**
	 * For a Rational only: its fraction in lowest terms, Numerator over Denominator. ValueText spells it as Verse source,
	 * `3` or `2/3 or 0`; these are the two numbers themselves, to show or compute with.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int64 Numerator = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int64 Denominator = 1;

	/**
	 * The next steps of the dotted path: member names under an archetype, indices as text under an array, a tuple and a map,
	 * Value under a set option. A map's steps are its entries, each a tuple of its key, `0`, and its value, `1`. Empty for a literal.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> ElementNames;

	/**
	 * What an array's elements, an option's value or a map's entries hold, known even when there is none: Asset for `[]mesh`
	 * and `?mesh`, Tuple for a map. Unsupported for any other value.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelNodeKind ElementKind = EVerseCodeModelNodeKind::Unsupported;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsModified = false;

	/**
	 * Whether the value was edited since the source was read. Unlike bIsModified, a member renamed since does not count:
	 * that is something to write only where the source spells the member.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsEdited = false;

	/** The value as the model displays it, `color{R := 0.5}`, `Red`, `option{3}`; given for a value ValueText cannot spell too. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString DisplayText;

	/** The value as it was before this session's edits, displayed as DisplayText is; empty for a value not edited. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString OriginalDisplayText;

	/** For an asset: its asset class, `MakeAsset(mesh, ...)`'s mesh. Empty for any other value. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString AssetClassVersePath;

	/** For an asset: the object it names, `/Game/Meshes/Cube.Cube`. Empty for any other value. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString AssetObjectPath;

	/** For a reference, an enumerator or a class under `subtype(t)`: the definition it names. Empty for any other value. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ReferencedVersePath;

	/** For an initializer the model holds as an expression, a call or arithmetic: the expression's Verse text. Empty for any other value. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString ExpressionText;

	/** For an expression that is the name of a module-level constant and nothing more: the constant. Empty otherwise. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString NamedDefinitionVersePath;

	/** For a value the model has no form for: the name of the compiler's node it stands for. Empty for any other value. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString AstNodeName;

	/** The declared type part by part, as FVerseCodeModelParameterInfo::TypeStructure. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FVerseCodeModelTypeInfo> DeclaredTypeStructure;
};

/**
 * One node of a function body, as GetFunctionBody lists them: pre-order, so a node comes before everything under it.
 * Paths are what FVerseCodeModelNode::FindDescendant and the node tools take.
 */
USTRUCT(BlueprintType)
struct FVerseCodeModelExprInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelNodeKind Kind = EVerseCodeModelNodeKind::Opaque;

	/** The node's path under its class, as a dotted string: "OnReceive.1.Then.0". The body block shares the function's. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Path;

	/** The step down from the parent: a slot such as Then or Callee, a member name under an archetype, or a position. Empty for the body block. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Step;

	/** How many nodes above this one, the body block at zero. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 Depth = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 ChildNum = 0;

	/** The text the source spelled for the node, the first line at no indentation. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString SourceText;

	/** Comment lines written above the node, without the `#`. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString PrefixComment;

	/**
	 * What the kind carries: an identifier's or a definition's name, an archetype's type as spelled, an operator or an
	 * assignment's operator, a cast's `[` or `(`, a call's `(` or `[`, a loop's form, a block's form (Lines, Inline or Let),
	 * an opaque node's AST class.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Name;

	/** The definition the node resolved to at the last build: an identifier's referent, a call's callee, an archetype's class. Empty when unresolved. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString VersePath;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bIsModified = false;

	/** What a save writes for the node: the source text while unmodified, a rendering from its structure once changed. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString VerseText;

	/** The node as it was at its first change of its own, as the source spelled it; empty while the node itself is unchanged. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString OriginalText;

	/** A definition's declared type as the source spells it, `int` in `X:int = 1`; empty for `X := 1` and for any other kind. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString DeclaredTypeText;

	/** What an identifier resolved to at the last build: a data definition, a function, a class... Unresolved for any other kind. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	EVerseCodeModelReferentKind ReferentKind = EVerseCodeModelReferentKind::Unresolved;
};

/** What one hole of a shape bound in a row, as ReadShape reports it. */
USTRUCT(BlueprintType)
struct FVerseCodeModelShapeBindingInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Hole;

	/** The bound text: the node's Verse text, the attribute's value, or a sequence's statements one per line. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Text;

	/** For a sequence hole (`$$$Name`): each item's text, in order. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FString> Items;

	/** The bound node as a dotted path from the class ("OnEvent.0.Condition.0"); for a sequence, the list holding it. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString NodePath;

	/** For a hole on an attribute, such as the name in `$E := X`: the attribute ("Name"); empty for a node. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Attribute;

	/** The definition the bound name refers to, by the last build or found by name; empty when not known. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Referent;

	/** Whether the last build resolved the name. False in a body edited since, where Referent may come from a lookup by name. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bResolved = false;
};

/** One statement of the block a shape reads: a row of the shape, or an opaque statement it does not read. */
USTRUCT(BlueprintType)
struct FVerseCodeModelShapeRow
{
	GENERATED_BODY()

	/** The statement's position in the block, which is the row index the shape edits take. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 Index = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString NodePath;

	/** True for a statement no pattern of the shape matches. It keeps its place; the shape edits refuse it. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	bool bOpaque = false;

	/** Which pattern matched, 0 for the shape's "pattern"; -1 for an opaque row. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 Alternative = INDEX_NONE;

	/** The texts of the shape's key holes joined by `|`, `#2` after a repeated key; stays with the row across moves and inserts. Empty for an opaque row. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Key;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Text;

	/** Hole name to bound text, for each hole the row binds. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TMap<FString, FString> Values;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<FVerseCodeModelShapeBindingInfo> Holes;
};

/** One value a hole's picker offers. */
USTRUCT(BlueprintType)
struct FVerseCodeModelShapeChoice
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Label;

	/** What SetShapeHole writes for this choice. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString Text;

	/** The definition the choice leads to. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString VersePath;
};

/** Where a shape edit left the block's statements. */
USTRUCT(BlueprintType)
struct FVerseCodeModelShapeEditInfo
{
	GENERATED_BODY()

	/** The row written: set, added or moved; -1 after a removal. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	int32 RowIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	FString RowKey;

	/** For each statement index before the edit, its index after; -1 for the statement removed. */
	UPROPERTY(BlueprintReadOnly, Category = "VerseCodeModel")
	TArray<int32> IndexRemap;
};
