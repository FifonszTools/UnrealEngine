// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/NameTypes.h"

class FDetailsPanelFieldNode;
class FVerseCodeModelClass;
class FVerseCodeModelCompositeValue;
class FVerseCodeModelExpr;
class FVerseCodeModelField;
class FVerseCodeModelFunction;
class FVerseCodeModelValue;
struct FVerseCodeModelAttribute;

enum class EDetailsPanelNodeKind : uint8
{
	/** Organisation only: the tree's root, the Attributes, Fields and Functions headings, and the declaring-type groups under them. */
	Group,
	/** One row: an `@attribute` written before the class's declaration. */
	Attribute,
	/** One row: a field of the class, or a slot inside one of their values. */
	Field,
	/** One row: a function of the class, shown by its signature. */
	Function,
	/** One row: an expression of a function's body, from the body block down to an identifier. */
	Expression
};

/**
 * What a group's rows are.
 *
 * Part of a group's identity: a type's inherited fields and its inherited functions are two groups standing
 * for the same type, and expansion is remembered by identity.
 */
enum class EDetailsPanelGroupContent : uint8
{
	Attributes,
	Fields,
	Functions,
	/** The rows of one argument of a call that initializes a field: the members of an archetype, the arguments of a nested call. */
	CallArgument
};

/** Base of the details panel's presentation tree. Built by FDetailsPanelTreeBuilder, read by the UI. */
class FDetailsPanelNode
{
public:
	UE_NONCOPYABLE(FDetailsPanelNode)

	virtual ~FDetailsPanelNode() = default;

	EDetailsPanelNodeKind GetKind() const { return Kind; }

	/**
	 * Stable identity for this row, for UI state that has to survive a rebuild - expansion, in particular.
	 */
	virtual FString GetIdentity() const = 0;

	const TArray<TSharedRef<FDetailsPanelNode>>& GetChildren() const { return Children; }

	void AddChild(TSharedRef<FDetailsPanelNode> Child) { Children.Emplace(MoveTemp(Child)); }

	virtual bool IsModified() const;

protected:
	explicit FDetailsPanelNode(EDetailsPanelNodeKind InKind)
		: Kind(InKind)
	{
	}

private:
	EDetailsPanelNodeKind Kind;

	TArray<TSharedRef<FDetailsPanelNode>> Children;
};

/**
 * A labelled container. Carries no value of its own.
 *
 * The tree's root is one of these, labelled with the class being shown; so are the Attributes, Fields and Functions
 * headings under it, the groups of inherited members by the type that declares them, and, under a field a call
 * initializes, the group of each argument that has rows of its own.
 */
class FDetailsPanelGroupNode : public FDetailsPanelNode
{
public:
	FDetailsPanelGroupNode(
		FString InLabel,
		UE::Core::FVersePath InVersePath,
		EDetailsPanelGroupContent InContent = EDetailsPanelGroupContent::Fields)
		: FDetailsPanelNode(EDetailsPanelNodeKind::Group)
		, Label(MoveTemp(InLabel))
		, VersePath(MoveTemp(InVersePath))
		, Content(InContent)
	{
	}

	/**
	 * The group of one argument of a call, under the row of the field the call initializes or under the group of the
	 * argument it is in: `[0] vector3` over the rows of `Left`, `Up` and `Forward`.
	 *
	 * @param InIdentity	What GetIdentity answers: the field row's identity and the way down to the argument. A label
	 *						or a type path would be shared by every call of the class that takes such an argument.
	 */
	FDetailsPanelGroupNode(FString InLabel, FString InIdentity)
		: FDetailsPanelNode(EDetailsPanelNodeKind::Group)
		, Label(MoveTemp(InLabel))
		, Content(EDetailsPanelGroupContent::CallArgument)
		, CallArgumentIdentity(MoveTemp(InIdentity))
	{
	}

	virtual FString GetIdentity() const override;

	const FString& GetLabel() const { return Label; }

	/** Verse path of whatever the group stands for, when it stands for something. Empty otherwise. */
	const UE::Core::FVersePath& GetVersePath() const { return VersePath; }

	EDetailsPanelGroupContent GetContent() const { return Content; }

	/** Whether this is the Attributes, Fields or Functions heading: the one group of its content standing for no type. */
	bool IsHeading() const { return !VersePath.IsValid() && Content != EDetailsPanelGroupContent::CallArgument; }

private:
	FString Label;

	UE::Core::FVersePath VersePath;

	EDetailsPanelGroupContent Content;

	/** Set for a call argument's group only. */
	FString CallArgumentIdentity;
};

/**
 * One row: an attribute of the class being shown, or of one of its fields. Only the class's own: Verse does not
 * inherit attributes. A field's sit under the field's row and are shown while that row is being edited.
 *
 * An edit addresses the attribute by its class, which is what the model's attribute API takes. Arguments that are an
 * archetype have a row per member under this one; an argument that is one value is edited on this row.
 */
class FDetailsPanelAttributeNode : public FDetailsPanelNode
{
public:
	FDetailsPanelAttributeNode(const TSharedRef<const FVerseCodeModelClass>& InClass, const FVerseCodeModelAttribute& InAttribute);

	/** An attribute written before the declaration of InField. */
	FDetailsPanelAttributeNode(const TSharedRef<const FVerseCodeModelField>& InField, const FVerseCodeModelAttribute& InAttribute);

	virtual FString GetIdentity() const override;

	/** Verse path of the attribute's class, whatever form the source writes it in. */
	const UE::Core::FVersePath& GetClassVersePath() const { return ClassVersePath; }

	/** The name written after the `@`: the constructor for `@name(...)`, the attribute class otherwise. */
	const FString& GetName() const { return Name; }

	/** The name of the field that carries the attribute, to find it by on every edit; NAME_None for an attribute of the class. */
	FName GetOwnerFieldName() const { return OwnerFieldName; }

	/**
	 * Addresses the arguments as a whole, as a field's row addresses its value. Not a row of the tree: the rows of an
	 * archetype's members sit under this node. Null for a bare attribute and for a call the model holds no value for.
	 */
	const TSharedPtr<FDetailsPanelFieldNode>& GetArgumentsNode() const { return ArgumentsNode; }

	/**
	 * The arguments as they are now, as the panel shows values: `("text")` through a constructor, `{Text := "text",
	 * Count := 0}` braced, with every member the model has a value for: the unwritten ones at their defaults, less
	 * those left to a default it does not know. Empty for a bare attribute.
	 */
	FString MakeArgumentsText() const;

	/** Whether the source writes arguments the model does not read, such as a constructor of several parameters. */
	bool HasUnsupportedArguments() const { return bUnsupportedArguments; }

	virtual bool IsModified() const override;

private:
	UE::Core::FVersePath ClassVersePath;

	FString Name;

	FName OwnerFieldName;

	/** Empty for an attribute of the class; the carrying field's identity and a slash otherwise. */
	FString IdentityPrefix;

	/** The text of a member's `@name("text")`, which the model holds as text rather than as a value. */
	TOptional<FString> TextArgument;

	TSharedPtr<FDetailsPanelFieldNode> ArgumentsNode;

	bool bUnsupportedArguments = false;
};

/**
 * One row: a function of the class being shown, or one it inherits.
 *
 * Holds the function weakly, as a field row holds its field: a Verse build replaces the model's members, and
 * a row outliving its function should read as gone rather than serve the pre-build declaration.
 */
class FDetailsPanelFunctionNode : public FDetailsPanelNode
{
public:
	FDetailsPanelFunctionNode(TSharedRef<const FVerseCodeModelFunction> InFunction, bool bInInherited);

	virtual FString GetIdentity() const override;

	FName GetName() const { return Name; }

	const UE::Core::FVersePath& GetVersePath() const { return VersePath; }

	const FString& GetSignature() const { return Signature; }

	/** The function, or null once a Verse build has replaced it. */
	TSharedPtr<const FVerseCodeModelFunction> ResolveFunction() const;

	/**
	 * Whether a supertype declares this function rather than the class being shown. A requested override
	 * still counts: until a build has seen it, the row is the inherited one with a dot lit.
	 */
	bool IsInherited() const;

	/** Whether the class declares this function as an override a build has seen. */
	bool IsOverride() const;

	/** Whether the class asked to override this function and nothing has been written yet. */
	bool IsOverridePending() const;

	/** Whether this class's declaration of the function is to be taken out on the next save. */
	bool IsDeclarationRemoved() const;

	/** Whether the function is declared <final>, so no class may override it. */
	bool IsFinal() const;

	virtual bool IsModified() const override;

private:
	FName Name;

	UE::Core::FVersePath VersePath;

	/** The function's compiled path while it has one, so the row's identity survives a rename of it; marked for one no build has seen. */
	FString IdentityKey;

	FString Signature;

	TWeakPtr<const FVerseCodeModelFunction> Function;

	bool bInherited = false;
};

/**
 * One row: a field of the class being shown, a slot inside another field's value, a literal argument of the call a
 * field or a slot is initialized with, or a slot inside the arguments of one of the class's attributes.
 *
 * All look identical here on purpose - the only difference is the address: the field or the attribute the value
 * hangs from, then the steps down. The name is copied in when the tree is built; the value is not, and is resolved
 * live. See ResolveValue.
 */
class FDetailsPanelFieldNode : public FDetailsPanelNode
{
public:
	/** @param InPath	Where the row's value sits, from FVerseCodeModelNode::GetNodePath. */
	FDetailsPanelFieldNode(
		TSharedRef<const FVerseCodeModelField> InRootField,
		FVerseCodeModelNodePath InPath,
		bool bInInherited,
		bool bInNameAmbiguous);

	/**
	 * A row for a literal argument of the call that initializes a field or a slot of its value, as the `45.0` of
	 * `Tilt:rotation = MakeRotationFromYawPitchRollDegrees(45.0, 0.0, 0.0)`.
	 *
	 * @param InPath			Where the argument's value sits, from FVerseCodeModelNode::GetNodePath: under the literal
	 *							expression, itself under the call.
	 * @param InArgumentName	What the row is called: the parameter's name when the callee is known, the position otherwise.
	 */
	FDetailsPanelFieldNode(
		TSharedRef<const FVerseCodeModelField> InRootField,
		FVerseCodeModelNodePath InPath,
		FName InArgumentName,
		bool bInInherited,
		bool bInNameAmbiguous);

	/**
	 * A row inside the arguments of the attribute of class InAttributeClassVersePath that InAttributeOwner carries.
	 *
	 * @param InValueSteps	The steps from the arguments down to the row's value, each as the composite above reports
	 *						it: an attribute's arguments are not nodes of the class, so they have no node path to
	 *						read the steps from. Empty for the arguments as a whole.
	 */
	FDetailsPanelFieldNode(
		TSharedRef<const FVerseCodeModelClass> InAttributeOwner,
		UE::Core::FVersePath InAttributeClassVersePath,
		TArray<FVerseCodeModelNodeStep> InValueSteps);

	/** The same for an attribute that InAttributeField carries. */
	FDetailsPanelFieldNode(
		TSharedRef<const FVerseCodeModelField> InAttributeField,
		UE::Core::FVersePath InAttributeClassVersePath,
		TArray<FVerseCodeModelNodeStep> InValueSteps);

	virtual FString GetIdentity() const override;

	FName GetName() const { return Name; }

	/** Verse path of the field or declared member this row shows. What customization matches a row on. */
	const UE::Core::FVersePath& GetVersePath() const { return VersePath; }

	/**
	 * Resolves this row's value from the model, walking the steps each time.
	 *
	 * Deliberately not cached: a Verse build replaces the whole value graph, and a stored pointer would
	 * keep the pre-build value alive so edits would land on an object nothing reads.
	 *
	 * @return The value, or null when this row no longer addresses one.
	 */
	TSharedPtr<const FVerseCodeModelValue> ResolveValue() const;

	TSharedPtr<FVerseCodeModelValue> ResolveMutableValue();

	/** Whether this row is a field of the class rather than a slot inside a field's value or an attribute's arguments. */
	bool IsRootField() const { return !IsAttributeArgument() && ValueSteps.IsEmpty(); }

	/** Whether this row's value is in the arguments of an attribute, of the class or of one of its fields, rather than in a field's value. */
	bool IsAttributeArgument() const { return AttributeClassVersePath.IsValid(); }

	/** Whether this row's value is a literal argument of a call, which no composite holds: ResolveEnclosingValue is null. */
	bool IsCallArgument() const { return CallArgumentLiteralPath.IsSet(); }

	/**
	 * The steps below the field's value or the attribute's arguments: the archetype members and array positions down
	 * to this row. Empty for the field itself, and for an attribute's arguments as a whole.
	 */
	TConstArrayView<FVerseCodeModelNodeStep> GetValueSteps() const { return ValueSteps; }

	/** The class's field this row's value lives inside: the row's own field when IsRootField. Null for an attribute's argument. */
	TWeakPtr<const FVerseCodeModelField> GetRootField() const { return RootField; }

	bool IsInherited() const;

	/** * Whether another member of the class answers to this row's name. */
	bool IsNameAmbiguous() const;

	/** Whether an override of the field this row lives in is waiting to be written into the class. */
	bool IsOverridePending() const;

	/** Whether the field this row lives in is read and written through accessors, so has no value to edit. */
	bool HasAccessors() const;

	/**
	 * Whether the class declares this row's field *and* an ancestor does too.
	 *
	 * What a written override looks like once a build has seen it. Distinct from IsInherited, which is
	 * the state before one exists, and the pair is what the override toggle switches between.
	 */
	bool IsOverride() const;

	/**
	 * Whether this class's declaration of the field is to be taken out on the next save.
	 *
	 * Orthogonal to IsOverride, which still answers yes: the source says override, the model says it is
	 * going. Both are needed - the first keeps the toggle on the row, the second unlights it.
	 */
	bool IsDeclarationRemoved() const;

	/**
	 * The composite this row is an element of, or null when this row is a field of the class.
	 */
	TSharedPtr<const FVerseCodeModelCompositeValue> ResolveEnclosingValue() const;

	TSharedPtr<FVerseCodeModelCompositeValue> ResolveMutableEnclosingValue();

	/**
	 * The name this row is known by inside its enclosing composite, which is what the model addresses an
	 * element by. NAME_None for a field of the class.
	 */
	FName GetElementName() const;

	virtual bool IsModified() const override;

private:
	/** The field's value, or the attribute's arguments: what GetValueSteps descends from. */
	TSharedPtr<const FVerseCodeModelValue> ResolveRootValue() const;

	/** The value the literal at CallArgumentLiteralPath holds now, found from the class the field is in. */
	TSharedPtr<const FVerseCodeModelValue> ResolveCallArgumentValue() const;

	/** Names the row after its last step, or after its root when it has no steps. */
	void SetNameFromSteps(FName RootName, const UE::Core::FVersePath& RootVersePath);

	/** How the model names an element: a member's name, an array position as text. */
	static FName GetStepName(const FVerseCodeModelNodeStep& Step);

	FName Name;

	UE::Core::FVersePath VersePath;

	/**
	 * The class's field this row's value lives inside. Weak, so a field removed by a Verse build expires
	 * instead of serving its pre-build value.
	 */
	TWeakPtr<const FVerseCodeModelField> RootField;

	/** For an argument of a class's attribute, the class that carries the attribute. Its attributes are searched on every resolve. */
	TWeakPtr<const FVerseCodeModelClass> AttributeOwner;

	/** For an argument of a field's attribute, the field that carries it, searched the same way. Not RootField: the row's value is not inside the field's. */
	TWeakPtr<const FVerseCodeModelField> AttributeField;

	/** Set for an attribute's argument only: which of the class's attributes the value is in. */
	UE::Core::FVersePath AttributeClassVersePath;

	TArray<FVerseCodeModelNodeStep> ValueSteps;

	/**
	 * Set for a call's argument only: the path of the literal expression holding the row's value. The walk through
	 * composites that ValueSteps serves does not pass through an expression, so the value is found by this path.
	 */
	TOptional<FVerseCodeModelNodePath> CallArgumentLiteralPath;

	/** The field's compiled path while it has one, kept so the row's identity survives the field and any rename of it. */
	UE::Core::FVersePath FieldVersePath;

	/** What the identity starts with: FieldVersePath, marked for a field no build has seen; `Attributes/` and the attribute's class for an attribute's argument. */
	FString IdentityKey;

	bool bInherited = false;

	bool bNameAmbiguous = false;
};

/**
 * One row: an expression of a function's body, the body block included.
 *
 * Addressed by node path and resolved live, as a field row resolves its value: a Verse build or a text edit of the
 * function replaces the tree, and a stored pointer would edit nodes nothing reads. Paths are positional, so after an
 * insertion above it a row names the node now at that position; the panel rebuilds its rows after every edit, so no
 * row outlives the tree it was built from.
 */
class FDetailsPanelExpressionNode : public FDetailsPanelNode
{
public:
	/**
	 * @param InFunctionRow	The row of the function the expression is in; its identity and inheritance are copied.
	 * @param InPath		The expression's node path: the function's member step, its implied Body step, then the steps down.
	 * @param InStepLabel	How the parent names this child: `Body`, `[2]`, `Then`, `Argument{Name}`.
	 */
	FDetailsPanelExpressionNode(
		const FDetailsPanelFunctionNode& InFunctionRow,
		FVerseCodeModelNodePath InPath,
		EVerseCodeModelNodeKind InExprKind,
		FString InStepLabel);

	virtual FString GetIdentity() const override;

	/** GetIdentity of a row at InPath in the function InFunctionIdentity names, for a row that moved. */
	static FString MakeIdentity(const FString& InFunctionIdentity, const FVerseCodeModelNodePath& InPath);

	const FString& GetFunctionIdentity() const { return FunctionIdentity; }

	const FString& GetStepLabel() const { return StepLabel; }

	/** The kind when the tree was built; the node at the path is cast again on every resolve. */
	EVerseCodeModelNodeKind GetExprKind() const { return ExprKind; }

	const FVerseCodeModelNodePath& GetPath() const { return Path; }

	/**
	 * Whether a supertype declares the function, so the tree is its declaration's and not this class's to edit. An
	 * override requested here and not written yet is this class's: its tree is read from the declaration the save
	 * will write.
	 */
	bool IsInherited() const { return bInherited; }

	/** Whether this row is the body block itself, whose parent is the function rather than an expression. */
	bool IsBodyRoot() const { return Path.Steps.Num() == 2; }

	/** The row's position in its parent's list; INDEX_NONE under a named slot. */
	int32 GetIndexInParent() const;

	TSharedPtr<const FVerseCodeModelFunction> ResolveFunction() const;

	/** The function from the model, for an edit; null once a build has replaced it. */
	FVerseCodeModelFunction* ResolveMutableFunction();

	/** The expression at the path, or null when the tree no longer has one there. */
	const FVerseCodeModelExpr* ResolveExpr() const;

	FVerseCodeModelExpr* ResolveMutableExpr();

	/** The expression holding this one; null for the body block, whose holder is the function. */
	const FVerseCodeModelExpr* ResolveParentExpr() const;

	FVerseCodeModelExpr* ResolveMutableParentExpr();

	virtual bool IsModified() const override;

private:
	FVerseCodeModelNodePath GetParentPath() const;

	TWeakPtr<const FVerseCodeModelFunction> Function;

	FString FunctionIdentity;

	FVerseCodeModelNodePath Path;

	FString StepLabel;

	EVerseCodeModelNodeKind ExprKind;

	bool bInherited = false;
};
