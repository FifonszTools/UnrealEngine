// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "UObject/CoreRedirects.h"
#include "UObject/UObjectGlobals.h"

#include "AIAssistantTestFlags.h"
#include "AIAssistantToolset.h"

#if WITH_DEV_AUTOMATION_TESTS

BEGIN_DEFINE_SPEC(
	FAIAssistantModuleRedirectSpec,
	"AIAssistant.Assistant.ModuleRedirects",
	AIAssistantTest::Flags)
END_DEFINE_SPEC(FAIAssistantModuleRedirectSpec)

void FAIAssistantModuleRedirectSpec::Define()
{
	It(TEXT("keeps the old config sections and redirects moved types to AIAssistantEditor"), [this]
	{
		FString UserConfigSection;
		GetMutableDefault<UAIAssistantContextUser>()->OverrideConfigSection(UserConfigSection);
		TestEqual(TEXT("user config section"),
			UserConfigSection, TEXT("/Script/AIAssistant.AIAssistantContextUser"));

		FString ProjectConfigSection;
		GetMutableDefault<UAIAssistantContextProject>()->OverrideConfigSection(
			ProjectConfigSection);
		TestEqual(TEXT("project config section"),
			ProjectConfigSection, TEXT("/Script/AIAssistant.AIAssistantContextProject"));

		struct FExpectedRedirect
		{
			ECoreRedirectFlags Type;
			const TCHAR* OldName;
			const TCHAR* NewName;
		};

		const FExpectedRedirect ExpectedRedirects[] = {
			{ ECoreRedirectFlags::Type_Class,
				TEXT("/Script/AIAssistant.AIAssistantContextProject"),
				TEXT("/Script/AIAssistantEditor.AIAssistantContextProject") },
			{ ECoreRedirectFlags::Type_Class,
				TEXT("/Script/AIAssistant.AIAssistantContextUser"),
				TEXT("/Script/AIAssistantEditor.AIAssistantContextUser") },
			{ ECoreRedirectFlags::Type_Class,
				TEXT("/Script/AIAssistant.AIAssistantInstance"),
				TEXT("/Script/AIAssistantEditor.AIAssistantInstance") },
			{ ECoreRedirectFlags::Type_Class,
				TEXT("/Script/AIAssistant.AIAssistantSubsystem"),
				TEXT("/Script/AIAssistantEditor.AIAssistantSubsystem") },
			{ ECoreRedirectFlags::Type_Class,
				TEXT("/Script/AIAssistant.AIAssistantToolset"),
				TEXT("/Script/AIAssistantEditor.AIAssistantToolset") },
			{ ECoreRedirectFlags::Type_Struct,
				TEXT("/Script/AIAssistant.AIAssistantAgentWorkflowMetaData"),
				TEXT("/Script/AIAssistantEditor.AIAssistantAgentWorkflowMetaData") },
			{ ECoreRedirectFlags::Type_Struct,
				TEXT("/Script/AIAssistant.AIAssistantContext"),
				TEXT("/Script/AIAssistantEditor.AIAssistantContext") },
			{ ECoreRedirectFlags::Type_Struct,
				TEXT("/Script/AIAssistant.AIAssistantConversationFiles"),
				TEXT("/Script/AIAssistantEditor.AIAssistantConversationFiles") },
			{ ECoreRedirectFlags::Type_Struct,
				TEXT("/Script/AIAssistant.AIAssistantDockContext"),
				TEXT("/Script/AIAssistantEditor.AIAssistantDockContext") },
		};

		for (const FExpectedRedirect& ExpectedRedirect : ExpectedRedirects)
		{
			const FString ActualName =
				FCoreRedirects::GetRedirectedName(
					ExpectedRedirect.Type, FCoreRedirectObjectName(FString(ExpectedRedirect.OldName))).ToString();
			TestEqual(ExpectedRedirect.OldName, ActualName, FString(ExpectedRedirect.NewName));
		}
	});
}

#endif
