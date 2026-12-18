// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rules/EditorFeatureRuleAreas.h"

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "EditorFeatureRulesSettings.h"
#include "ToolsetRegistry/ToolsetRegistry.h"

namespace UE::EditorFeatureRules
{
	namespace Private
	{
		// A block list row without slashes hides every tool whose name contains it, so each name becomes an anchored regular expression.
		FString MakeExactToolPattern(const FString& ToolName)
		{
			return FString::Printf(TEXT("/^%s$/"), *ToolName.Replace(TEXT("."), TEXT("\\.")));
		}
	}

	class FToolsetRules final : public IEditorFeatureRuleArea
	{
	public:
		virtual const TCHAR* GetName() const override
		{
			return TEXT("ToolsetRules");
		}

		virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const override
		{
			return !Rules.BlockedToolNames.IsEmpty();
		}

		virtual void Apply(const UEditorFeatureRuleSet& Rules) override
		{
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!Registry)
			{
				return;
			}

			for (const FString& ToolName : Rules.BlockedToolNames)
			{
				if (ToolName.IsEmpty())
				{
					continue;
				}

				FString Pattern = Private::MakeExactToolPattern(ToolName);
				// The block list has no owners: a pattern that is already there is somebody else's to remove.
				if (!Registry->GetBlockedNames().Contains(Pattern))
				{
					Registry->AddBlockedName(Pattern);
					AppliedPatterns.Add(MoveTemp(Pattern));
				}
			}
		}

		virtual void Unapply() override
		{
			if (UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get())
			{
				for (const FString& Pattern : AppliedPatterns)
				{
					Registry->RemoveBlockedName(Pattern);
				}
			}
			AppliedPatterns.Reset();
		}

		virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const override
		{
			const UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!Registry)
			{
				return;
			}

			const TArray<FString>& BlockedNames = Registry->GetBlockedNames();
			if (AppliedPatterns.ContainsByPredicate([&BlockedNames](const FString& Pattern) { return BlockedNames.Contains(Pattern); }))
			{
				OutEntries.Add(TEXT("ToolsetRegistry BlockedNames"));
			}
		}

	private:
		// The block list patterns Apply added, removed on Unapply.
		TArray<FString> AppliedPatterns;
	};

	TUniquePtr<IEditorFeatureRuleArea> MakeToolsetRules()
	{
		return MakeUnique<FToolsetRules>();
	}
}
