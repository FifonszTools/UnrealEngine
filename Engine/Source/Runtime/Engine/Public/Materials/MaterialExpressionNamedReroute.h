// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialExpressionRerouteBase.h"
#include "MaterialExpressionNamedReroute.generated.h"

#define UE_API ENGINE_API

class UMaterialExpressionNamedRerouteDeclaration;
class UMaterialExpressionNamedRerouteUsage;

#if WITH_EDITOR
UCLASS(abstract, MinimalAPI)
class UMaterialExpressionNamedRerouteBase : public UMaterialExpressionRerouteBase
{
	GENERATED_BODY()

protected:
	/**
	 * Find a variable declaration in an array of expressions
	 * @param	VariableGuid	The GUID of the variable to find
	 * @param	Expressions		The expressions to search in
	 * @return	null if not found
	 */
	template<typename ExpressionsArrayType>
	UMaterialExpressionNamedRerouteDeclaration* FindDeclarationInArray(const FGuid& VariableGuid, const ExpressionsArrayType& Expressions) const;

	/**
	 * Find a variable declaration in the entire graph
	 * @param	VariableGuid	The GUID of the variable to find
	 * @return	null if not found
	 */
	UE_API UMaterialExpressionNamedRerouteDeclaration* FindDeclarationInMaterial(const FGuid& VariableGuid) const;
};

UCLASS(collapsecategories, hidecategories=Object, DisplayName = "Named Reroute Declaration", MinimalAPI)
class UMaterialExpressionNamedRerouteDeclaration : public UMaterialExpressionNamedRerouteBase
{
	GENERATED_UCLASS_BODY()

public:
	// The input pin
	UPROPERTY()
	FExpressionInput Input;

	UPROPERTY(EditAnywhere, Category = MaterialExpressionNamedRerouteDeclaration)
	FName Name;

	/** The color of the graph node. The same color will apply to all linked usages of this Declaration node */
	UPROPERTY(EditAnywhere, Category = MaterialExpressionNamedRerouteDeclaration)
	FLinearColor NodeColor;

	// The variable GUID, to support copy across graphs
	UPROPERTY()
	FGuid VariableGuid;

	//~ Begin UObject Interface
	UE_API virtual void PostInitProperties() override;
	UE_API virtual void PostLoad() override;
	UE_API virtual void PostDuplicate(bool bDuplicateForPIE) override;
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	//~ End UObject Interface

	//~ Begin UMaterialExpression Interface
	UE_API virtual void Build(FMaterialEmitter& Emitter) override;
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest(); }
	UE_API virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;

	UE_API virtual FText GetCreationDescription() const override;
	UE_API virtual FText GetCreationName() const override;
	
	UE_API virtual bool MatchesSearchQuery(const TCHAR* SearchQuery) override;
	UE_API virtual bool CanRenameNode() const override;
	UE_API virtual FString GetEditableName() const override;
	UE_API virtual void SetEditableName(const FString& NewName) override;

	UE_API virtual void PostCopyNode(const TArray<UMaterialExpression*>& CopiedExpressions) override;
	//~ End UMaterialExpression Interface

protected:
	//~ Begin UMaterialExpressionRerouteBase Interface
	UE_API virtual bool GetRerouteInput(FExpressionInput& OutInput) const override;
	//~ End UMaterialExpressionRerouteBase Interface

private:
	/** 
	* Generates a GUID for the variable if one doesn't already exist
	* @param bForceGeneration	Whether we should generate a GUID even if it is already valid.
	*/
	void UpdateVariableGuid(bool bForceGeneration, bool bAllowMarkingPackageDirty);
	void MakeNameUnique();
};

UCLASS(collapsecategories, hidecategories=Object, DisplayName = "Named Reroute Usage", MinimalAPI)
class UMaterialExpressionNamedRerouteUsage : public UMaterialExpressionNamedRerouteBase
{
	GENERATED_BODY()

public:
	// The declaration this node is linked to
	UPROPERTY()
	TObjectPtr<UMaterialExpressionNamedRerouteDeclaration> Declaration;
	
	// The variable GUID, to support copy across graphs
	UPROPERTY()
	FGuid DeclarationGuid;

	/**
	 * Link this usage to a declaration, keeping Declaration and DeclarationGuid in sync.
	 * @param	InDeclaration	The declaration to link to. Must not be null.
	 * @note	Does not touch the graph node; callers that own one must refresh it themselves.
	 */
	UE_API void SetDeclaration(UMaterialExpressionNamedRerouteDeclaration* InDeclaration);

	// Check that the declaration isn't deleted
	bool IsDeclarationValid() const;

	//~ Begin UMaterialExpression Interface
	UE_API virtual void Build(FMaterialEmitter& Emitter) override;
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest(); }
	UE_API virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;

	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	UE_API virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override;
	
	UE_API virtual bool MatchesSearchQuery(const TCHAR* SearchQuery) override;
	
	UE_API virtual void PostCopyNode(const TArray<UMaterialExpression*>& CopiedExpressions) override;
	//~ End UMaterialExpression Interface

protected:
	//~ Begin UMaterialExpressionRerouteBase Interface
	UE_API virtual bool GetRerouteInput(FExpressionInput& OutInput) const override;
	//~ End UMaterialExpressionRerouteBase Interface
};

template<typename ExpressionsArrayType>
inline UMaterialExpressionNamedRerouteDeclaration* UMaterialExpressionNamedRerouteBase::FindDeclarationInArray(const FGuid& VariableGuid, const ExpressionsArrayType& Expressions) const
{
	for (UMaterialExpression* Expression : Expressions)
	{
		auto* Declaration = Cast<UMaterialExpressionNamedRerouteDeclaration>(Expression);
		if (Declaration && this != Declaration && Declaration->VariableGuid == VariableGuid)
		{
			return Declaration;
		}
	}
	return nullptr;
}
#endif // WITH_EDITOR

#undef UE_API
