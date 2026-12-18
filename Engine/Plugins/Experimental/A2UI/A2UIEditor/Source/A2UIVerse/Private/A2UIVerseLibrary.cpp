// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIVerseLibrary.h"

#include "A2UIVerseBindings.h"
#include "Dom/JsonObject.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelToolsTarget.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"

FString UA2UIVerseLibrary::BuildShapeBinding(const FString& ClassVersePath, const FString& ShapeName)
{
	TSharedPtr<FVerseCodeModelTransactionContext> Transactions;
	if (const FScopedVerseCodeModelToolsTarget* Target = FScopedVerseCodeModelToolsTarget::Get())
	{
		Transactions = Target->Transactions;
	}
	else if (const UVerseCodeModelTransactionSubsystem* Subsystem = UVerseCodeModelTransactionSubsystem::Get())
	{
		Transactions = Subsystem->GetEditorTransactions().Pin();
	}
	if (!Transactions.IsValid())
	{
		return TEXT("{}");
	}

	FString Text;
	FJsonSerializer::Serialize(UE::A2UI::FVerseLayoutBindings::BuildShapeBinding(Transactions->GetCodeModel(), MakeVersePath(ClassVersePath), FName(*ShapeName)),
		TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text));
	return Text;
}
