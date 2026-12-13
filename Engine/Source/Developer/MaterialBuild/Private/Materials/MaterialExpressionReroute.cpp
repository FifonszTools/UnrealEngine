// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The reroute and named reroute expression classes. Their legacy translation is in Engine, in overrides of
// FMaterialExpressionTranslation.

#include "Materials/MaterialExpressionReroute.h"

#include "Materials/MaterialExpressionNamedReroute.h"

#if WITH_EDITOR
#include "Materials/IMaterialBuildEngineHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialCookDeterminism.h"
#include "Materials/MaterialEditorBuildData.h"
#include "Materials/MaterialFunction.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "UObject/Package.h"
#endif // WITH_EDITOR

#define LOCTEXT_NAMESPACE "MaterialExpression"

#if WITH_EDITOR

// The expressions of the graph Expression is in: its material's, or else its function's.
static TConstArrayView<TObjectPtr<UMaterialExpression>> GetGraphExpressions(const UMaterialExpression& Expression)
{
	if (Expression.Material)
	{
		return Expression.Material->GetPartial<FMaterialBuildData>().GetExpressions();
	}
	if (Expression.Function)
	{
		return Expression.Function->GetExpressions();
	}
	return {};
}

void UMaterialExpressionReroute::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Reroute Node (reroutes wires)"));
}


FText UMaterialExpressionReroute::GetCreationDescription() const
{
	return LOCTEXT("RerouteNodeCreationDesc", "This node looks like a single pin and can be used to tidy up your graph by adding a movable control point to the connection spline.");
}

FText UMaterialExpressionReroute::GetCreationName() const
{
	return LOCTEXT("RerouteNodeCreationName", "Add Reroute Node...");
}

void UMaterialExpressionReroute::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.TryInput(&Input));
}

bool UMaterialExpressionReroute::GetRerouteInput(FExpressionInput& OutInput) const
{
	OutInput = Input;
	return true;
}

UMaterialExpressionNamedRerouteDeclaration* UMaterialExpressionNamedRerouteBase::FindDeclarationInMaterial(const FGuid& VariableGuid) const
{
	return FindDeclarationInArray(VariableGuid, GetGraphExpressions(*this));
}

UMaterialExpressionNamedRerouteDeclaration::UMaterialExpressionNamedRerouteDeclaration(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	NodeColor = CookDeterminism::MakeRandomColor(GetPathName(), CookDeterminism::ESeed::RerouteColor);
	Name = TEXT("Name");
}

void UMaterialExpressionNamedRerouteDeclaration::PostInitProperties()
{
	Super::PostInitProperties();
	// Init the GUID
	UpdateVariableGuid(false, false);
}

void UMaterialExpressionNamedRerouteDeclaration::PostLoad()
{
	Super::PostLoad();
	// Init the GUID
	UpdateVariableGuid(false, false);
}

void UMaterialExpressionNamedRerouteDeclaration::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);

	// We do not force a guid regen here because this function is used when the Material Editor makes a copy of a material to edit.
	// If we forced a GUID regen, it would cause all of the guids for a material to change every time a material was edited.
	UpdateVariableGuid(false, true);
}

void UMaterialExpressionNamedRerouteDeclaration::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(ThisClass, Name))
	{
		MakeNameUnique();
	}
}

void UMaterialExpressionNamedRerouteDeclaration::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(Name.ToString());
}


FText UMaterialExpressionNamedRerouteDeclaration::GetCreationDescription() const
{
	return LOCTEXT("NamedRerouteDeclCreationDesc", "Captures the value of an input, may be used at multiple other points in the graph without requiring connecting wires, allows tiding up of complex graphs");
}

FText UMaterialExpressionNamedRerouteDeclaration::GetCreationName() const
{
	return LOCTEXT("NamedRerouteDeclCreationName", "Add Named Reroute Declaration Node...");
}

void UMaterialExpressionNamedRerouteDeclaration::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.TryInput(&Input));
}

bool UMaterialExpressionNamedRerouteDeclaration::MatchesSearchQuery(const TCHAR* SearchQuery)
{
	if (Name.ToString().Contains(SearchQuery))
	{
		return true;
	}

	return Super::MatchesSearchQuery(SearchQuery);
}

bool UMaterialExpressionNamedRerouteDeclaration::CanRenameNode() const
{
	return true;
}

FString UMaterialExpressionNamedRerouteDeclaration::GetEditableName() const
{
	return Name.ToString();
}

void UMaterialExpressionNamedRerouteDeclaration::SetEditableName(const FString& NewName)
{
	Name = *NewName;
	MakeNameUnique();

	// Refresh usage names
	for (UMaterialExpression* Expression : GetGraphExpressions(*this))
	{
		auto* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(Expression);
		if (Usage && Usage->Declaration == this)
		{
			UE::MaterialBuild::GetEngineHost().ReconstructExpressionGraphNode(*Usage);
		}
	}
}

void UMaterialExpressionNamedRerouteDeclaration::PostCopyNode(const TArray<UMaterialExpression*>& CopiedExpressions)
{
	Super::PostCopyNode(CopiedExpressions);

	// Only force regeneration of Guid if there's already a variable with the same one
	if (FindDeclarationInMaterial(VariableGuid))
	{
		// Update Guid, and update the copied usages accordingly
		FGuid OldGuid = VariableGuid;
		UpdateVariableGuid(true, true);
		for (UMaterialExpression* Expression : CopiedExpressions)
		{
			auto* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(Expression);
			if (Usage && Usage->DeclarationGuid == OldGuid)
			{
				Usage->SetDeclaration(this);
			}
		}

		// Find a new name
		MakeNameUnique();
	}
	else
	{
		// If there's no existing variable with this GUID, only create it if needed
		UpdateVariableGuid(false, true);
	}
}

bool UMaterialExpressionNamedRerouteDeclaration::GetRerouteInput(FExpressionInput& OutInput) const
{
	OutInput = Input;
	return true;
}

void UMaterialExpressionNamedRerouteDeclaration::UpdateVariableGuid(bool bForceGeneration, bool bAllowMarkingPackageDirty)
{
	// If we are in the editor, and we don't have a valid GUID yet, generate one.
	if (GIsEditor && !IsRunningGame() && !GetPackage()->HasAnyPackageFlags(PKG_PlayInEditor) && !IsTemplate())
	{
		if (bForceGeneration || !VariableGuid.IsValid())
		{
			VariableGuid = CookDeterminism::NewGuid(GetPathName(), CookDeterminism::ESeed::RerouteVariable);

			if (bAllowMarkingPackageDirty)
			{
				MarkPackageDirty();
			}
		}
	}
}

void UMaterialExpressionNamedRerouteDeclaration::MakeNameUnique()
{
	if (Material || Function)
	{
		TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions = GetGraphExpressions(*this);

		int32 NameIndex = 1;
		bool bResultNameIndexValid = true;
		FName PotentialName;

		// Find an available unique name
		do
		{
			PotentialName = Name;
			if (NameIndex != 1)
			{
				PotentialName.SetNumber(NameIndex);
			}

			bResultNameIndexValid = true;
			for (UMaterialExpression* Expression : Expressions)
			{
				auto* OtherDeclaration = Cast<UMaterialExpressionNamedRerouteDeclaration>(Expression);
				if (OtherDeclaration && OtherDeclaration != this && OtherDeclaration->Name == PotentialName)
				{
					bResultNameIndexValid = false;
					break;
				}
			}

			NameIndex++;
		} while (!bResultNameIndexValid);

		Name = PotentialName;
	}
}

bool UMaterialExpressionNamedRerouteUsage::IsDeclarationValid() const
{
	// Deleted expressions are marked as pending kill (see FMaterialEditor::DeleteNodes)
	return IsValid(Declaration);
}

void UMaterialExpressionNamedRerouteUsage::SetDeclaration(UMaterialExpressionNamedRerouteDeclaration* InDeclaration)
{
	Declaration = InDeclaration;
	DeclarationGuid = InDeclaration->VariableGuid;
}

void UMaterialExpressionNamedRerouteUsage::Build(FMaterialEmitter& Em)
{
	if (!IsDeclarationValid())
	{
		// Legacy silently treats a broken named reroute usage as a disconnected input.
		// Mirror that here and emit nothing so that downstream Inputs fall back to their pin defaults.
		if (Em.IsCompatibilityMode())
		{
			return;
		}
		UE_MIR_ERROR(Em, TEXT("Named reroute expression does not have a valid declaration."));
	}

	MIR::FValueRef Value = Em.TryInput(&Declaration->Input);

	// Named reroute can have precision defined on either the Declaration or the Usage.  If set on both,
	// the Usage takes precedence.  The "Output" call below will handle precision on the Usage if present,
	// so we only need to consider precision on the Declaration (when Usage precision isn't set).
	if (Value.IsValid() && !Value->HasFlags(MIR::EValueFlags::Uniform) && (Precision == EMaterialExpressionPrecision::Default) && (Declaration->Precision != EMaterialExpressionPrecision::Default))
	{
		const MIR::EPrecisionFlags PrecisionMarkup =
			Declaration->Precision == EMaterialExpressionPrecision::Full ? MIR::EPrecisionFlags::FullRequested : MIR::EPrecisionFlags::HalfRequested;

		Value = Em.PrecisionCast(Value, PrecisionMarkup);
	}

	Em.Output(0, Value);
}

void UMaterialExpressionNamedRerouteUsage::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(IsDeclarationValid() ? Declaration->Name.ToString() : TEXT("Invalid named reroute"));
}

EMaterialValueType UMaterialExpressionNamedRerouteUsage::GetOutputValueType(int32 OutputIndex)
{
	if (IsDeclarationValid())
	{
		return Declaration->GetInputValueType(OutputIndex);
	}
	else
	{
		return Super::GetOutputValueType(OutputIndex);
	}
}

bool UMaterialExpressionNamedRerouteUsage::MatchesSearchQuery(const TCHAR* SearchQuery)
{
	if (IsDeclarationValid())
	{
		return Declaration->MatchesSearchQuery(SearchQuery);
	}
	return Super::MatchesSearchQuery(SearchQuery);
}

void UMaterialExpressionNamedRerouteUsage::PostCopyNode(const TArray<UMaterialExpression*>& CopiedExpressions)
{
	Super::PostCopyNode(CopiedExpressions);

	// First try to find the declaration in the copied expressions
	Declaration = FindDeclarationInArray(DeclarationGuid, CopiedExpressions);
	if (!Declaration)
	{
		// If unsuccessful, try to find it in the whole material
		Declaration = FindDeclarationInMaterial(DeclarationGuid);
	}

	// Keep GUID in sync. In case this is pasted by itself into another graph, we don't want this node to connect up to a previously connected declaration.
	if (Declaration)
	{
		DeclarationGuid = Declaration->VariableGuid;
	}

	// Save that Declaration change
	MarkPackageDirty();
}

bool UMaterialExpressionNamedRerouteUsage::GetRerouteInput(FExpressionInput& OutInput) const
{
	if (IsDeclarationValid())
	{
		// Forward to the declaration input
		OutInput = Declaration->Input;
		return true;
	}
	else
	{
		return false;
	}
}

#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE
