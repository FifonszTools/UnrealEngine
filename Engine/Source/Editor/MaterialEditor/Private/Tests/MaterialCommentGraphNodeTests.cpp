// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EdGraph/EdGraph.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "MaterialGraph/MaterialGraph.h"
#include "MaterialGraph/MaterialGraphNode_Comment.h"
#include "MaterialGraph/MaterialGraphSchema.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionComment.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::MaterialEditor::Tests
{

/** Sets a property of Comment the way the details panel does: change it, then send the change event. */
static void EditCommentProperty(UMaterialExpressionComment& Comment, FName PropertyName, TFunctionRef<void(UMaterialExpressionComment&)> SetValue)
{
	FProperty* Property = FindFProperty<FProperty>(UMaterialExpressionComment::StaticClass(), PropertyName);
	check(Property);
	SetValue(Comment);
	FPropertyChangedEvent Event(Property);
	Comment.PostEditChangeProperty(Event);
}

} // namespace UE::MaterialEditor::Tests

/**
 * Editing the properties of a material comment shows them on its comment node in the material graph, and the edit doesn't
 * ask for a preview update.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCommentGraphNodeSyncTest, "Editor.Materials.CommentGraphNodeSync", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialCommentGraphNodeSyncTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialEditor::Tests;

	UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	UMaterialGraph* Graph = CastChecked<UMaterialGraph>(FBlueprintEditorUtils::CreateNewGraph(Material, NAME_None, UMaterialGraph::StaticClass(), UMaterialGraphSchema::StaticClass()));
	Graph->Material = Material;

	UMaterialExpressionComment* Comment = NewObject<UMaterialExpressionComment>(Material, NAME_None, RF_Transient);
	UMaterialGraphNode_Comment* Node = Graph->AddComment(Comment, false);
	if (!TestNotNull(TEXT("The graph has a node for the comment"), Node))
	{
		return false;
	}

	EditCommentProperty(*Comment, GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, Text), [](UMaterialExpressionComment& C) { C.Text = TEXT("Base color"); });
	TestEqual(TEXT("Text"), Node->NodeComment, FString(TEXT("Base color")));
	TestFalse(TEXT("No preview update after a comment edit"), Comment->bNeedToUpdatePreview);

	EditCommentProperty(*Comment, GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, CommentColor), [](UMaterialExpressionComment& C) { C.CommentColor = FLinearColor::Red; });
	TestEqual(TEXT("Color"), Node->CommentColor, FLinearColor::Red);

	EditCommentProperty(*Comment, GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, FontSize), [](UMaterialExpressionComment& C) { C.FontSize = 40; });
	TestEqual(TEXT("Font size"), Node->FontSize, 40);

	EditCommentProperty(*Comment, GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, bCommentBubbleVisible_InDetailsPanel), [](UMaterialExpressionComment& C) { C.bCommentBubbleVisible_InDetailsPanel = true; });
	TestTrue(TEXT("Bubble visible"), Node->bCommentBubbleVisible_InDetailsPanel && Node->bCommentBubbleVisible);

	EditCommentProperty(*Comment, GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, bColorCommentBubble), [](UMaterialExpressionComment& C) { C.bColorCommentBubble = true; });
	TestTrue(TEXT("Color bubble"), (bool)Node->bColorCommentBubble);

	EditCommentProperty(*Comment, GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, bGroupMode), [](UMaterialExpressionComment& C) { C.bGroupMode = false; });
	TestTrue(TEXT("Group mode"), Node->MoveMode == ECommentBoxMode::NoGroupMovement);

	EditCommentProperty(*Comment, GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, bLocked), [](UMaterialExpressionComment& C) { C.bLocked = true; });
	TestTrue(TEXT("Locked"), (bool)Node->bLocked);

	TestFalse(TEXT("Still no preview update"), Comment->bNeedToUpdatePreview);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
