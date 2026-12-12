// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "AutoRTFM/Defines.h"
#include <cstdint>

namespace VerseLegacy::VerseFN
{
    // A place to put Fortnite upload versions that we use to gate some compiler features
    namespace UploadedAtFNVersion
    {
        // This is expected to follow the Fortnite release convention. For example, `28.20` would be `2820`.

        // Leave a few "versions" that occur *after* Latest. The default version in test situations is always Latest. This will give us some room for testing.
        static constexpr uint32_t Latest = UINT32_MAX - 0xFF;
        static constexpr uint32_t Primordial = 0;
        static constexpr uint32_t FixSubtypingIgnoringInheritedFieldsVersion = 4210;
        static constexpr uint32_t CharConversionIntrinsicsVersion = 4500;
        inline bool CheckSuperQualifiers(const uint32_t CurrentVersion)                    { return CurrentVersion >= 2810; }
        inline bool EnforceDontMixCommaAndSemicolonInBlocks(const uint32_t CurrentVersion) { return CurrentVersion == 2820; }
        inline bool EnableGenerators(const uint32_t CurrentVersion)                        { return CurrentVersion >= 2930; }
        inline bool EnableFinalSpecifierFixes(const uint32_t CurrentVersion)               { return CurrentVersion >= 2930; }
        inline bool EnableNamedParametersForLocalize(const uint32_t CurrentVersion)        { return CurrentVersion >= 2930; }
        inline bool EnableProfileMacro(const uint32_t CurrentVersion)                      { return CurrentVersion >= 2930; }
        inline bool EnforceUnambiguousEnumerators(const uint32_t CurrentVersion)           { return CurrentVersion >= 3000; }
        inline bool StricterCheckForDefaultInConcreteClasses(const uint32_t CurrentVersion){ return CurrentVersion >= 3000; }
        inline bool SortSourceFilesLexicographically(const uint32_t CurrentVersion)        { return CurrentVersion >= 3010; }
        inline bool DeprecateVariesEffect(const uint32_t CurrentVersion)                   { return CurrentVersion >= 3100; }
        inline bool ConcurrencyAddScope(const uint32_t CurrentVersion)                     { return CurrentVersion >= 3100; }
        inline bool DecidesEffectNoLongerImpliesComputes(const uint32_t CurrentVersion)    { return CurrentVersion >= 3100; }
        inline bool StricterEditableOverrideCheck(const uint32_t CurrentVersion)           { return CurrentVersion >= 3200; }
        inline bool OptionTypeDoesntIgnoreValueHashability(const uint32_t CurrentVersion)  { return CurrentVersion >= 3100; }
        inline bool SortSourceSubmodulesLexicographically(const uint32_t CurrentVersion)   { return CurrentVersion >= 3200; }
        inline bool EnforceSnippetNameValidity(const uint32_t CurrentVersion)              { return CurrentVersion >= 3200; }
        inline bool EnforceCorrectQualifiedNames(const uint32_t CurrentVersion)            { return CurrentVersion >= 3300; }
        inline bool StrictConstructorFunctionInvocation(const uint32_t CurrentVersion)     { return CurrentVersion >= 3300; }
        inline bool EnforceUECaseInsensitiveNames(const uint32_t CurrentVersion)           { return CurrentVersion >= 3300; }
        inline bool AttributesRequireComputes(const uint32_t CurrentVersion)               { return CurrentVersion >= 3300; }
        inline bool DisallowNonClassEditableSubtypes(const uint32_t CurrentVersion)        { return CurrentVersion >= 3400; }
        inline bool DetectInaccessibleTypeDependenciesLate(const uint32_t CurrentVersion)  { return CurrentVersion >= 3400; }
        inline bool DisallowInstanceInAttributeExpression(const uint32_t CurrentVersion)   { return CurrentVersion >= 3410; }
        inline bool EnforceConcreteInterfaceData(const uint32_t CurrentVersion)            { return CurrentVersion >= 3420; }
        inline bool PersistableClassesMustNotImplementInterfaces(const uint32_t CurrentVersion) { return CurrentVersion >= 3430; }
        inline bool RelaxInstancedReferenceSemantics(const uint32_t CurrentVersion)          { return CurrentVersion >= 3600; }
        inline bool DisallowSetExprOutsideAssignment(const uint32_t CurrentVersion)          { return CurrentVersion >= 3500; }
        inline bool EnforceNoReservedWordsAsEnumerators(const uint32_t CurrentVersion)       { return CurrentVersion >= 3430; }
        inline bool AllowEnumeratorsToAliasBuiltinDefinitions(const uint32_t CurrentVersion) { return CurrentVersion <  3430; }
        inline bool DetectInaccessibleTypeArguments(const uint32_t CurrentVersion)           { return CurrentVersion >= 3600; }
        inline bool EnforceTupleElementExprFallibility(const uint32_t CurrentVersion)        { return CurrentVersion >= 3600; }
        inline bool LocalQualifiers(const uint32_t CurrentVersion)                           { return CurrentVersion >= 3600; }
        inline bool ImprovedCheckForIncorrectUseOfLocal(const uint32_t CurrentVersion)       { return CurrentVersion >= 3700; }
        inline bool ImprovedCheckForIncorrectUseOfLocalized(const uint32_t CurrentVersion)   { return CurrentVersion >= 3700; }
        inline bool EnableAwaitMacro(const uint32_t CurrentVersion)                          { return CurrentVersion >= 3700; }
        inline bool ForcePublicInternalTransformsOnTransformComponent(const uint32_t CurrentVersion) { return CurrentVersion < 3630; }
        inline bool EnforceConvergesInDefaultInitializers(const uint32_t CurrentVersion)     { return CurrentVersion >= 3730; }
        inline bool ScopeDefinitionsToDefaultInitializers(const uint32_t CurrentVersion)     { return CurrentVersion >= 3730; }
        inline bool AgentInheritsFromEntity(const uint32_t CurrentVersion)                   { return CurrentVersion >= 3800; }
        inline bool EnforceAllInitializersBeforeDelegatingConstructor(const uint32_t CurrentVersion) { return CurrentVersion >= 3750; }
        inline bool FixAllowReadsInComputesDefaultExpressions(const uint32_t CurrentVersion)         { return CurrentVersion >= 3910; }
        inline bool EnforceMarketplaceMessageMaxLength(const uint32_t CurrentVersion) { return CurrentVersion >= 3930; }
        inline bool DisallowGlobalInstancesOfInterfaceVars(const uint32_t CurrentVersion)            { return CurrentVersion >= 4000; }
        inline bool EnableBatchMacro(const uint32_t CurrentVersion)                        { return CurrentVersion >= 4000; }
        inline bool EnforceInterfaceConstructionEffects(const uint32_t CurrentVersion)     { return CurrentVersion >= 4000; }
        inline bool EnforceInterfaceDataMustBeInitializedOrAccessible(const uint32_t CurrentVersion) { return CurrentVersion >= 4000; }
        inline bool FixOverrideOfParametricFinalFields(const uint32_t CurrentVersion)      { return CurrentVersion >= 4000; }
        inline bool FixSubtypingIgnoringInheritedFields(const uint32_t CurrentVersion)     { return CurrentVersion >= FixSubtypingIgnoringInheritedFieldsVersion; }
        inline bool DisableParametricTypeEffectSpecifiers(const uint32_t CurrentVersion) { return CurrentVersion >= 4000; }
        AUTORTFM_ENABLE inline bool IfWithVerseInputUpgrade(const uint32_t CurrentVersion) { return CurrentVersion >= 4000; }
        inline bool EnforceVerseInputModuleGate(const uint32_t CurrentVersion) { return CurrentVersion >= 4000; }
        inline bool DisallowEditableInstancesOfTypeVariables(const uint32_t CurrentVersion) { return CurrentVersion >= 4100; }
        inline bool RejectCaseInsensitiveOverrides(const uint32_t CurrentVersion)          { return false; }
        inline bool EnforceEffects(const uint32_t CurrentVersion) { return CurrentVersion >= 4000; }
        inline bool EnableFirstMacro(const uint32_t CurrentVersion) { return CurrentVersion >= 4100; }
        inline bool DisallowMutableFieldsInParameterInterfaces(const uint32_t CurrentVersion) { return CurrentVersion >= 4100; }
        inline bool RespectExplicitAccessInScopedEnclosure(const uint32_t CurrentVersion) { return CurrentVersion >= 4200; }
        inline bool RejectNonConstructorDelegation(const uint32_t CurrentVersion) { return CurrentVersion >= 4200; }
        inline bool RejectAssignmentsInArchetypeExpressions(const uint32_t CurrentVersion) { return CurrentVersion >= 4200; }
        inline bool RejectReturnFromLoopInUnbreakable(const uint32_t CurrentVersion)       { return CurrentVersion >= 4200; }
        inline bool TypeAppliedToVoidIsTrue(const uint32_t CurrentVersion) { return CurrentVersion >= 4300; }
        inline bool TreatImplicitFileModulesAsLowOrdinal(const uint32_t CurrentVersion) { return CurrentVersion >= 4220; }
        inline bool RejectFinalOnClassName(const uint32_t CurrentVersion) { return CurrentVersion >= 4240; }
        inline bool AnalyzeSkipsFromForLoops(const uint32_t CurrentVersion)                { return CurrentVersion >= 4240; }
        AUTORTFM_ENABLE inline bool AssetModulesDefaultToProjectScope(const uint32_t CurrentVersion)       { return CurrentVersion >= 4300; }
        inline bool CapNonClassPersistentVars(const uint32_t CurrentVersion) { return CurrentVersion >= 4300; }
        AUTORTFM_ENABLE inline bool EnableMaterialRedirectorAliases(const uint32_t CurrentVersion) { return CurrentVersion >= 4300; }
        AUTORTFM_ENABLE inline bool EnableVerseRelativeAssetRemapping(const uint32_t CurrentVersion) { return CurrentVersion >= 4300; }
        inline bool FirstIsAlwaysFallible(const uint32_t CurrentVersion) { return CurrentVersion >= 4400; }
        AUTORTFM_ENABLE inline bool ReflectPublicSceneGraphUIWidget(const uint32_t CurrentVersion) { return CurrentVersion >= 4400; }
        inline bool EnforceSceneGraphUIModuleGate(const uint32_t CurrentVersion) { return CurrentVersion >= 4400; }
        AUTORTFM_ENABLE inline bool EnableAdditionalRedirectorAliases(const uint32_t CurrentVersion) { return CurrentVersion >= 4500; }
        AUTORTFM_ENABLE inline bool PreserveMaterialColorAlpha(const uint32_t CurrentVersion) { return CurrentVersion >= 4400; }
        inline bool EnableVerseExternalParentReflection(const uint32_t CurrentVersion) { return CurrentVersion >= 4400; }
        inline bool EnableRootModuleScopes(const uint32_t CurrentVersion) { return CurrentVersion >= 4410; }
        inline bool DecayControlFlowResultReferences(const uint32_t CurrentVersion) { return CurrentVersion >= 4410; }
        inline bool TypeExpressionsRequireConverges(const uint32_t CurrentVersion) { return CurrentVersion >= 4410; }
        inline bool EnforceBPVMUniqueFNames(const uint32_t CurrentVersion) { return CurrentVersion >= 4410; }
        inline bool RequireCastableTypeForDynamicCast(const uint32_t CurrentVersion) { return CurrentVersion >= 4500; }
        inline bool EnforceCastableAndConcreteSubtype(const uint32_t CurrentVersion) { return CurrentVersion >= 4500; }
        inline bool DetectInaccessibleParametricTypeDependencies(const uint32_t CurrentVersion) { return CurrentVersion >= 4430; }
        inline bool DisallowDefinitionAsTypeAliasValue(const uint32_t CurrentVersion) { return CurrentVersion >= 4500; }
    }
}
