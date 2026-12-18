// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundCookDependencies.h"

#if WITH_EDITOR
#include "Algo/Sort.h"
#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Cooker/CookDependency.h"
#include "Cooker/CookDependencyContext.h"
#include "Cooker/CookEvents.h"
#include "MetasoundAssetKey.h"
#include "MetasoundAssetManager.h"
#include "MetasoundDocumentInterface.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendLiteral.h"
#include "MetasoundFrontendNodeCookTransformRegistry.h"
#include "MetasoundFrontendSearchEngine.h"
#include "MetasoundLog.h"
#include "Misc/Guid.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinaryWriter.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/Package.h"
#include "UObject/TopLevelAssetPath.h"

namespace Metasound::Engine::CookDependenciesPrivate
{
	constexpr int32 ArgsVersion = 1;

	void HashString(UE::Cook::FCookDependencyContext& InOutContext, FStringView InValue)
	{
		const int32 Len = InValue.Len();
		InOutContext.Update(&Len, sizeof(Len));
		InOutContext.Update(InValue.GetData(), Len * sizeof(TCHAR));
	}

	void HashVertex(UE::Cook::FCookDependencyContext& InOutContext, const FMetasoundFrontendClassVertex& InVertex)
	{
		HashString(InOutContext, InVertex.Name.ToString());
		HashString(InOutContext, InVertex.TypeName.ToString());
		const uint8 AccessType = static_cast<uint8>(InVertex.AccessType);
		InOutContext.Update(&AccessType, sizeof(AccessType));
		const uint8 bIsAdvancedDisplay = InVertex.GetIsAdvancedDisplay() ? 1 : 0;
		InOutContext.Update(&bIsAdvancedDisplay, sizeof(bIsAdvancedDisplay));
	}

	void HashInputs(UE::Cook::FCookDependencyContext& InOutContext, const TArray<FMetasoundFrontendClassInput>& InInputs)
	{
		const int32 NumInputs = InInputs.Num();
		InOutContext.Update(&NumInputs, sizeof(NumInputs));
		for (const FMetasoundFrontendClassInput& Input : InInputs)
		{
			HashVertex(InOutContext, Input);

			const TArray<FMetasoundFrontendClassInputDefault>& Defaults = Input.GetDefaults();
			const int32 NumDefaults = Defaults.Num();
			InOutContext.Update(&NumDefaults, sizeof(NumDefaults));
			for (const FMetasoundFrontendClassInputDefault& Default : Defaults)
			{
				InOutContext.Update(&Default.PageID, sizeof(Default.PageID));

				// Exported text keeps the literal type and array element boundaries, which the display string does not.
				FString LiteralText;
				FMetasoundFrontendLiteral::StaticStruct()->ExportText(LiteralText, &Default.Literal, nullptr, nullptr, PPF_None, nullptr);
				HashString(InOutContext, LiteralText);
			}
		}
	}

	void HashOutputs(UE::Cook::FCookDependencyContext& InOutContext, const TArray<FMetasoundFrontendClassOutput>& InOutputs)
	{
		const int32 NumOutputs = InOutputs.Num();
		InOutContext.Update(&NumOutputs, sizeof(NumOutputs));
		for (const FMetasoundFrontendClassOutput& Output : InOutputs)
		{
			HashVertex(InOutContext, Output);
		}
	}

	void HashNodeClassesForCook(FCbFieldViewIterator InArgs, UE::Cook::FCookDependencyContext& InOutContext)
	{
		FCbFieldViewIterator ArgField(InArgs);
		const int32 Version = (ArgField++).AsInt32();
		if (Version != ArgsVersion)
		{
			InOutContext.LogError(FString::Printf(TEXT("Unsupported arguments version %d."), Version));
			return;
		}

		FCbFieldViewIterator ClassNamesField = ArgField++;
		for (FCbFieldView NameField : ClassNamesField.AsArrayView())
		{
			const FString ClassNameString(NameField.AsString());
			HashString(InOutContext, ClassNameString);

			FMetasoundFrontendClassName ClassName;
			if (!FMetasoundFrontendClassName::Parse(ClassNameString, ClassName))
			{
				InOutContext.LogError(FString::Printf(TEXT("Unparsable MetaSound class name '%s'."), *ClassNameString));
				return;
			}

			// The auto-update follows the newest minor version within a major and interface differences at an equal version, so every registered version counts.
			TArray<FMetasoundFrontendClass> Classes = Frontend::ISearchEngine::Get().FindClassesWithName(ClassName, false);
			Algo::Sort(Classes, [](const FMetasoundFrontendClass& InLHS, const FMetasoundFrontendClass& InRHS)
			{
				const FMetasoundFrontendVersionNumber& LHSVersion = InLHS.Metadata.GetVersion();
				const FMetasoundFrontendVersionNumber& RHSVersion = InRHS.Metadata.GetVersion();
				return LHSVersion.Major != RHSVersion.Major ? LHSVersion.Major < RHSVersion.Major : LHSVersion.Minor < RHSVersion.Minor;
			});

			const int32 NumClasses = Classes.Num();
			InOutContext.Update(&NumClasses, sizeof(NumClasses));
			for (const FMetasoundFrontendClass& Class : Classes)
			{
				const FMetasoundFrontendVersionNumber& ClassVersion = Class.Metadata.GetVersion();
				InOutContext.Update(&ClassVersion.Major, sizeof(ClassVersion.Major));
				InOutContext.Update(&ClassVersion.Minor, sizeof(ClassVersion.Minor));
				HashInputs(InOutContext, Class.GetDefaultInterface().Inputs);
				HashOutputs(InOutContext, Class.GetDefaultInterface().Outputs);

				// If this class and major version have a cook transform, then hash a marker, since registering one changes
				// the cooked graph without changing the class's version or interface. Versions without one add nothing, so
				// packages that only use those keep the hashes they were cooked with.
				if (Frontend::INodeCookTransformRegistry::Get().FindCookTransform(ClassName, ClassVersion.Major).IsValid())
				{
					constexpr uint8 HasCookTransform = 1;
					InOutContext.Update(&HasCookTransform, sizeof(HasCookTransform));
				}
			}
		}
	}

	UE_COOK_DEPENDENCY_FUNCTION(MetaSoundNodeClasses, HashNodeClassesForCook);
} // namespace Metasound::Engine::CookDependenciesPrivate

namespace Metasound::Engine
{
	void RecordNodeClassCookDependencies(UE::Cook::FCookEventContext& InOutCookContext, const FMetasoundFrontendDocument& InDocument)
	{
		using namespace CookDependenciesPrivate;

		Frontend::IMetaSoundAssetManager& AssetManager = Frontend::IMetaSoundAssetManager::GetChecked();
		TArray<FString> NativeClassNames;
		TArray<FName> AssetPackageNames;
		for (const FMetasoundFrontendClass& Dependency : InDocument.Dependencies)
		{
			const FMetasoundFrontendClassMetadata& Metadata = Dependency.Metadata;
			const EMetasoundFrontendClassType Type = Metadata.GetType();
			if (Type != EMetasoundFrontendClassType::External && Type != EMetasoundFrontendClassType::Template)
			{
				continue;
			}

			FGuid AssetID;
			if (AssetManager.TryGetAssetIDFromClassName(Metadata.GetClassName(), AssetID))
			{
				const FMetaSoundAssetKey AssetKey(Metadata);
				FName PackageName = AssetManager.FindAssetPath(AssetKey).GetPackageName();
				if (PackageName.IsNone())
				{
					if (const UObject* AssetObject = AssetManager.FindAssetAsDocumentInterface(AssetKey).GetObject())
					{
						PackageName = AssetObject->GetPackage()->GetFName();
					}
				}

				if (PackageName.IsNone())
				{
					UE_LOGF(LogMetaSound, Verbose, "No package found for referenced MetaSound class %ls; its cook dependency is not declared.", *Metadata.GetClassName().ToString());
					continue;
				}

				AssetPackageNames.AddUnique(PackageName);
			}
			else
			{
				NativeClassNames.AddUnique(Metadata.GetClassName().ToString());
			}
		}

		Algo::Sort(AssetPackageNames, FNameLexicalLess());
		for (FName PackageName : AssetPackageNames)
		{
			InOutCookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::Package(PackageName));
		}

		if (!NativeClassNames.IsEmpty())
		{
			NativeClassNames.Sort();
			FCbWriter Writer;
			Writer << ArgsVersion;
			Writer.BeginArray();
			for (const FString& ClassName : NativeClassNames)
			{
				Writer.AddString(ClassName);
			}
			Writer.EndArray();
			InOutCookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::Function(UE_COOK_DEPENDENCY_FUNCTION_CALL(MetaSoundNodeClasses), Writer.Save()));
		}
	}
} // namespace Metasound::Engine
#endif // WITH_EDITOR
