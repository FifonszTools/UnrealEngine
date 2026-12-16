// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AudioDefines.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/Color.h"
#include "Math/Vector2D.h"
#include "MetasoundFrontendDocument.h"
#include "Misc/Guid.h"
#include "Types/SlateEnums.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "MetasoundEditorGraphTypes.generated.h"

/** A graph input, output or variable. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundGraphMember
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FName Name;

	UPROPERTY(meta = (PythonReadOnly))
	FName DataType;

	/** Read once at construction rather than every block. False for variables. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsConstructor = false;

	/**
	 * Interface the member comes from, which fixes its name and type. None for a member the author added, and
	 * for variables.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	FName InterfaceName;

	/** Shown in place of Name. Empty when Name shows. */
	UPROPERTY(meta = (PythonReadOnly))
	FText DisplayName;

	UPROPERTY(meta = (PythonReadOnly))
	FText Description;

	/** Orders the member's pin on this MetaSound's node in other graphs. Higher sorts lower. 0 for variables. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 SortOrder = 0;

	/** True when the member's pin sits under the advanced arrow on this MetaSound's node in other graphs. False for variables. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsAdvancedDisplay = false;

	/**
	 * True when a preset input keeps its own value instead of the parent's. False for inputs that follow the parent,
	 * for inputs of a MetaSound that isn't a preset, and for outputs and variables.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	bool bOverridesDefault = false;
};

/**
 * How the editor shows a float graph input: the default's range, and the input node's widget. Editor-only metadata.
 * It never changes the default, which is what plays.
 */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundFloatSettings
{
	GENERATED_BODY()

	/** True when the details panel holds the default inside Range. A widget holds it there anyway. */
	UPROPERTY(meta = (PythonReadWrite))
	bool bClampDefault = false;

	/**
	 * Min (X) and max (Y) of the default in the details panel, and of the widget. Covers the Default page's default.
	 * Linear, unless a Volume widget outputs dB. A Volume widget with linear output computes it from VolumeDecibelRange.
	 */
	UPROPERTY(meta = (PythonReadWrite))
	FVector2D Range = FVector2D(0.0f, 1.0f);

	/** Control on the input node, from UMetaSoundEditorSubsystem::GetGraphInputWidgetNames. */
	UPROPERTY(meta = (PythonReadWrite))
	FName Widget = NAME_None;

	/** Direction of a Slider. */
	UPROPERTY(meta = (PythonReadWrite))
	TEnumAsByte<EOrientation> WidgetOrientation = EOrientation::Orient_Horizontal;

	/** Scale the widget shows, from UMetaSoundEditorSubsystem::GetWidgetUnitNames. Frequency is log, Volume is dB. */
	UPROPERTY(meta = (PythonReadWrite))
	FName WidgetUnit = FName("Linear");

	/** For a Volume widget: True outputs a linear gain, False outputs dB. The widget shows dB either way. */
	UPROPERTY(meta = (PythonReadWrite))
	bool bVolumeOutputLinear = true;

	/** For a Volume widget that outputs linear gain: the range in dB the widget shows, within -160 to 770. Sets Range. */
	UPROPERTY(meta = (PythonReadWrite))
	FVector2D VolumeDecibelRange = FVector2D(MIN_VOLUME_DECIBELS, 0.0f);
};

/** What other graphs show for a MetaSound used as a node: its title, tooltip and place in the node menu. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundAssetMetadata
{
	GENERATED_BODY()

	/** Node title in other graphs. Empty when the asset name shows. */
	UPROPERTY(meta = (PythonReadOnly))
	FText DisplayName;

	/** Node tooltip in other graphs. */
	UPROPERTY(meta = (PythonReadOnly))
	FText Description;

	UPROPERTY(meta = (PythonReadOnly))
	FString Author;

	/** Extra search terms for the node menu. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FText> Keywords;

	/** Node menu path, outermost first. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FText> CategoryHierarchy;

	/** Set by MetaSound versioning. No script function sets it. */
	UPROPERTY(meta = (PythonReadOnly))
	FMetasoundFrontendVersionNumber Version;

	/** Deprecated and Referenceable flags, in enum order. Only a Referenceable MetaSound can be a node in other graphs or a preset parent. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<EMetasoundFrontendClassAccessFlags> AccessFlags;
};

/** A graph input's default value on one page. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundGraphInputPageDefault
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FName InputName;

	UPROPERTY(meta = (PythonReadOnly))
	FName DataType;

	/**
	 * Read as DataType. Scalars bare ("true", "440", "0.5", the string, an object's asset path), arrays as JSON.
	 * Empty for a type with no default, such as Trigger. A default stored with no value reads as the data type's
	 * default, which is what plays. UMetaSoundEditorSubsystem::SetGraphInputPageDefault takes the same text.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	FString Value;

	/** Page Value is stored on. When resolved, this can differ from the page asked for. */
	UPROPERTY(meta = (PythonReadOnly))
	FName PageName;
};

/** A node on one page of a MetaSound graph. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundNodeInstance
{
	GENERATED_BODY()

	/**
	 * Name to pass as Node to the other node functions. A graph input or output node uses the member name. Other
	 * nodes use a class or variable prefix and a node ID slice, such as "Sine_3f2a". The slice widens only when two
	 * refs on the page would collide. Adding or removing a node can change a colliding node's ref, so hold NodeID to
	 * keep a node across edits.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	FString Ref;

	/**
	 * Also accepted as Node, as NodeID.ToString(). A page duplicated from another keeps its node IDs, so an ID names a
	 * node only on one page.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	FGuid NodeID;

	/** Empty when the document has no class for the node. */
	UPROPERTY(meta = (PythonReadOnly))
	FMetasoundFrontendClassName ClassName;

	UPROPERTY(meta = (PythonReadOnly))
	FMetasoundFrontendVersionNumber Version;

	/**
	 * True when the editor offers a newer version of the node's class, as the canvas's upgrade warning shows.
	 * UMetaSoundEditorSubsystem::UpdateNodeClasses updates the node to it.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	bool bHasNewerVersion = false;

	/** Empty for a class with no display name. */
	UPROPERTY(meta = (PythonReadOnly))
	FString DisplayName;

	/** MetaSound asset the node plays, whose class name is a GUID. Empty for a native class. */
	UPROPERTY(meta = (PythonReadOnly))
	FString AssetPath;

	/** Graph input, output or variable the node belongs to. None for other nodes. */
	UPROPERTY(meta = (PythonReadOnly))
	FName MemberName;

	/** Canvas position. Zero when bHasLocation is false. */
	UPROPERTY(meta = (PythonReadOnly))
	FVector2D Location = FVector2D::ZeroVector;

	/**
	 * True when the node has a canvas position. The editor draws only nodes that have one. A graph output's node can
	 * stay in the graph without one. PlaceUnplacedNodes gives one to a node without.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	bool bHasLocation = false;

	/** True when the canvas shows only the node's connected pins. UMetaSoundEditorSubsystem::SetNodeUnconnectedPinsHidden sets it. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bUnconnectedPinsHidden = false;

	/** Text of the node's comment bubble. UMetaSoundEditorSubsystem::SetNodeComment sets it. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Comment;

	/** True when the canvas shows the comment bubble. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bCommentVisible = false;
};

/** A pin on one node. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundNodeInstancePin
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FName Name;

	UPROPERTY(meta = (PythonReadOnly))
	FName DataType;

	/** True when the pin is read once at construction rather than every block. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsConstructor = false;

	/**
	 * Value the node stores for this input, in the text UMetaSoundEditorSubsystem::SetNodeInputDefault takes. Empty
	 * when bHasValue is false.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	FString Value;

	/** True when the node stores a value its type can hold. Otherwise the class default applies. False on an output. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bHasValue = false;

	/** True when an edge connects this pin. On an input, the edge overrides Value. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsConnected = false;
};

/** The pins the editor draws on a node, each list in drawing order. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundNodeInstancePins
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FMetaSoundNodeInstancePin> Inputs;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FMetaSoundNodeInstancePin> Outputs;
};

/** An edge on one page, from a node output to a node input. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundGraphEdge
{
	GENERATED_BODY()

	/** Node ref, or the node ID when the page has no such node. */
	UPROPERTY(meta = (PythonReadOnly))
	FString FromNode;

	/** None when the node has no output with the edge's vertex ID. */
	UPROPERTY(meta = (PythonReadOnly))
	FName FromPin;

	/** Node ref, or the node ID when the page has no such node. */
	UPROPERTY(meta = (PythonReadOnly))
	FString ToNode;

	/** None when the node has no input with the edge's vertex ID. */
	UPROPERTY(meta = (PythonReadOnly))
	FName ToPin;

	/** Why the edge doesn't resolve to a node and pin at both ends. Empty for a valid edge. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Problem;
};

/** Edges on one page of a MetaSound graph. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundPageEdges
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FName PageName;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FMetaSoundGraphEdge> Edges;
};

/** The result of a graph member's data type change: the member, and the edges the change dropped. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundDataTypeChange
{
	GENERATED_BODY()

	/** The member after the change. bIsConstructor is False when the new type can't be a constructor. */
	UPROPERTY(meta = (PythonReadOnly))
	FMetaSoundGraphMember Member;

	/** One entry per page that lost edges. Node refs and pin names are as they were before the change. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FMetaSoundPageEdges> DroppedEdges;
};

/** A comment box on one page of a MetaSound graph. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundGraphComment
{
	GENERATED_BODY()

	/** Pass as CommentID to the other comment box functions. */
	UPROPERTY(meta = (PythonReadOnly))
	FGuid CommentID;

	UPROPERTY(meta = (PythonReadOnly))
	FString Text;

	/** Canvas position of the top-left corner. */
	UPROPERTY(meta = (PythonReadOnly))
	FVector2D Position = FVector2D::ZeroVector;

	UPROPERTY(meta = (PythonReadOnly))
	FVector2D Size = FVector2D::ZeroVector;

	UPROPERTY(meta = (PythonReadOnly))
	FLinearColor Color = FLinearColor::White;

	UPROPERTY(meta = (PythonReadOnly))
	int32 FontSize = 0;

	/** True when moving the box moves the nodes inside it. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bGroupMovement = true;

	/** True when the bubble shown zoomed out takes Color. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bColorBubble = false;
};
