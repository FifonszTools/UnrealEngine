// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/EntityElementTypes.h"
#include "Mass/EntityFragments.h"
#include "MassEntityTemplateRegistry.h"
#include "MassEntityTraitBase.h"
#include "MassEntityConfigToolsTest.generated.h"

// Minimal concrete traits used only by the MassEntityConfigTools tests to build deterministic
// config compositions. They add no fragments. BuildTemplate is overridden as an empty no-op
// because the base is PURE_VIRTUAL (fatal if called), and validating a config builds its template.
UCLASS(Hidden)
class UMassConfigToolsTestTraitA : public UMassEntityTraitBase
{
	GENERATED_BODY()

public:
	virtual void BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const override
	{
	}
};

UCLASS(Hidden)
class UMassConfigToolsTestTraitB : public UMassEntityTraitBase
{
	GENERATED_BODY()

public:
	virtual void BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const override
	{
	}
};

// Requires a fragment no test trait adds, so validating a config holding it reports a missing required element.
UCLASS(Hidden)
class UMassConfigToolsTestTraitRequiresTransform : public UMassEntityTraitBase
{
	GENERATED_BODY()

public:
	virtual void BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const override
	{
		BuildContext.RequireFragment<FTransformFragment>();
	}
};

// Logs an error to a LogMass* category other than LogMass and LogMassSpawner while building, as representation traits do.
UCLASS(Hidden)
class UMassConfigToolsTestTraitLogsError : public UMassEntityTraitBase
{
	GENERATED_BODY()

public:
	virtual void BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const override;
};

// Abstract trait class used only to verify that AddTrait/RemoveTrait reject non-concrete classes.
UCLASS(Abstract, Hidden)
class UMassConfigToolsTestTraitAbstract : public UMassEntityTraitBase
{
	GENERATED_BODY()

public:
	virtual void BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const override
	{
	}
};

/** The const shared fragment UMassConfigToolsTestParamTrait adds; two instances with different Values conflict in one build. */
USTRUCT()
struct FMassConfigToolsTestParams : public FMassConstSharedFragment
{
	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.f;
};

/** Adds a const shared FMassConfigToolsTestParams holding Value, so two instances with different values conflict in one build. */
UCLASS(Hidden)
class UMassConfigToolsTestParamTrait : public UMassEntityTraitBase
{
	GENERATED_BODY()

public:
	virtual void BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const override;

	UPROPERTY()
	float Value = 0.f;
};

/** Two trait classes that both add FTransformFragment, so a config holding one of each reports the duplicate on every target. */
UCLASS(Hidden)
class UMassConfigToolsTestTransformTraitA : public UMassEntityTraitBase
{
	GENERATED_BODY()

public:
	virtual void BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const override;
};

UCLASS(Hidden)
class UMassConfigToolsTestTransformTraitB : public UMassEntityTraitBase
{
	GENERATED_BODY()

public:
	virtual void BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const override;
};
