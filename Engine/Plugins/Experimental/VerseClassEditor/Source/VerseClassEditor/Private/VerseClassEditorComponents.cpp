// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassEditorComponents.h"

#include "A2UICatalog.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Documents/VerseSourceDocument.h"
#include "Documents/VerseSourceDocumentSubsystem.h"
#include "Logging/LogMacros.h"
#include "SVerseClassCodeView.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "Views/SVerseCodeEditor.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SWidget.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseClassEditorComponents, Log, All);

namespace UE::VerseClassEditor
{

static const FName VerseCodeEditorComponentType("VerseCodeEditor");

static TSharedRef<SWidget> MakeVerseCodeEditor(const UE::A2UI::FA2UIBuildContext& Context)
{
	const FString FilePath = Context.GetString(TEXT("filePath"));
	const FString ClassPath = Context.GetString(TEXT("classPath"));
	const bool bIsReadOnly = Context.GetBool(TEXT("readOnly"), false);
	// Read so that the component is built again once a class made in the model gets its file.
	const bool bHasFile = Context.GetBool(TEXT("hasFile"), true);

	UVerseSourceDocumentSubsystem* Documents = UVerseSourceDocumentSubsystem::Get();
	const TSharedPtr<FVerseSourceDocument> Document = !bIsReadOnly && bHasFile && !FilePath.IsEmpty() && Documents != nullptr
		? Documents->OpenDocument(FilePath)
		: nullptr;

	UE_LOGF(LogVerseClassEditorComponents, Log, "VerseCodeEditor '%ls': class '%ls', file '%ls', read-only %d, has file %d, document subsystem %d, document %d.",
		*Context.GetId(), *ClassPath, *FilePath, bIsReadOnly ? 1 : 0, bHasFile ? 1 : 0, Documents != nullptr ? 1 : 0, Document.IsValid() ? 1 : 0);

	if (!Document.IsValid())
	{
		return SNew(SVerseClassCodeView).PreviewText(Context.GetString(TEXT("text")));
	}

	const TSharedRef<SVerseClassCodeView> View = SNew(SVerseClassCodeView).Document(Document);

	UE::Core::FVersePath VersePath;
	FVerseCodeModelTextRange Range;
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem != nullptr
		&& UE::Core::FVersePath::TryMake(VersePath, ClassPath)
		&& CodeModelSubsystem->GetCodeModel().Source().FindClassDeclarationRange(VersePath, Range))
	{
		View->GetCodeEditor()->RevealLocation(Range.StartLine, 0);
	}

	return View;
}

void RegisterComponents(UE::A2UI::FA2UICatalog& Catalog)
{
	Catalog.Register(VerseCodeEditorComponentType, &MakeVerseCodeEditor);
}

} // namespace UE::VerseClassEditor
