// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TransformEntityComponent.h"
#include "Entity.h"
#include "EntityReplicationUtil.h"
#include "EntityVerseEngineSubsystem.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "MassEngineTypes.h"
#include "MassCommonFragments.h"
#include "EntityMassHelper.h"
#include "EntityMassTransformQueue.h"
#include "Mass/EntityView.h"
#include "Net/Core/Misc/NetContext.h"
#include "Net/Core/PushModel/PushModel.h"
#include "UObject/ObjectKey.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "Net/ReplicatedMovementHandler.h"
#include "Net/UnrealNetwork.h"
#include "ReplicationEntityComponent.h"
#include "SceneGraphNetAPI.h"
#include "SimulationEntity.h"
#include "SpatialMath/Rotation.h"
#include "SpatialMath/Transform.h"
#include "Templates/Function.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseFunctionReport.h"
#include "VerseInteropMacros.h"
#include "VersePredictsContext.h"
#include "VerseVM/VVMContentScope.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMRuntimeError.h"

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
#include "VerseInteropTypes.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/Signature.h"
#endif

#if WITH_EDITOR
#include "CoreGlobals.h"
#include "EditChangeInfoUtil.h"
#include "Misc/ITransaction.h"
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
#include "MetaData/Read/TransformComponentMetaData.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#endif // WITH_EDITORONLY_DATA

#include "Entity.gen.h"
#include "SceneGraph.transform_component.gen.ipp"
#include "SceneGraph.origin.gen.ipp"
#include UE_INLINE_GENERATED_CPP_BY_NAME(TransformEntityComponent)

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
namespace
{
	AUTORTFM_DISABLE void BindEntityTransformIntrinsics(const uLang::CSemanticProgram& Program, IVerseNativeModule::FExtraIntrinsicMap& OutBindings)
	{
		const uLang::CClass* EntityType = Program.FindDefinitionByVersePath<uLang::CClass>("/Verse.org/SceneGraph/entity");
		const uLang::CClass* TransformType = Program.FindDefinitionByVersePath<uLang::CClass>("/Verse.org/SpatialMath/transform");
		if (!EntityType || !TransformType)
		{
			return;
		}

		const uLang::CSymbolTable& SymbolTable = *Program.GetSymbols();
		const uLang::CIntrinsicSymbols& Symbols = Program._IntrinsicSymbols;
		auto&& FindMethodSymbol = [&SymbolTable, &Symbols](const char* MethodName) -> uLang::TOptional<uLang::CSymbol>
		{
			uLang::TOptional<uLang::CSymbol> Base = SymbolTable.Find(MethodName);
			return Base ? SymbolTable.Find(Symbols.MakeExtensionFieldOpName(*Base)) : uLang::TOptional<uLang::CSymbol>();
		};

		const uLang::TOptional<uLang::CSymbol> GetGlobalTransformSymbol = FindMethodSymbol("GetGlobalTransform");
		const uLang::TOptional<uLang::CSymbol> SetGlobalTransformSymbol = FindMethodSymbol("SetGlobalTransform");
		const uLang::CNormalType* EmptyTupleType = &Program._EmptyTupleType;
		const uLang::CNormalType* VoidType = &Program._voidType;
		const UClass* IntrinsicsClass = UEntityTransformIntrinsics::StaticClass();
		for (const uLang::CFunction* Function : EntityType->_EnclosingScope.GetLogicalScope().GetDefinitionsOfKind<uLang::CFunction>())
		{
			const uLang::CFunctionType* FunctionType = Function->_Signature.GetFunctionType();
			if (!FunctionType
				|| FunctionType->GetEffects()[uLang::EEffect::decides]
				|| FunctionType->GetEffects()[uLang::EEffect::suspends])
			{
				continue;
			}

			const uLang::CTupleType* ParameterTuple = uLang::SemanticTypeUtils::Canonicalize(FunctionType->GetParamsType()).GetNormalType().AsNullable<uLang::CTupleType>();
			if (!ParameterTuple || ParameterTuple->Num() != 2)
			{
				continue;
			}

			const uLang::CNormalType* FirstParameter = &uLang::SemanticTypeUtils::Canonicalize(*(*ParameterTuple)[0]).GetNormalType();
			const uLang::CNormalType* SecondParameter = &uLang::SemanticTypeUtils::Canonicalize(*(*ParameterTuple)[1]).GetNormalType();
			if (FirstParameter != EntityType)
			{
				continue;
			}

			const uLang::CNormalType* ReturnType = &uLang::SemanticTypeUtils::Canonicalize(FunctionType->GetReturnType()).GetNormalType();
			if (GetGlobalTransformSymbol.IsSet()
				&& Function->GetName() == *GetGlobalTransformSymbol
				&& SecondParameter == EmptyTupleType
				&& ReturnType == TransformType)
			{
				UFunction* NativeFunction = IntrinsicsClass->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UEntityTransformIntrinsics, GetGlobalTransform));
				check(NativeFunction);
				OutBindings.Add(Function, { NativeFunction });
			}
			else if (SetGlobalTransformSymbol.IsSet()
				&& Function->GetName() == *SetGlobalTransformSymbol
				&& SecondParameter == TransformType
				&& ReturnType == VoidType)
			{
				UFunction* NativeFunction = IntrinsicsClass->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UEntityTransformIntrinsics, SetGlobalTransform));
				check(NativeFunction);
				OutBindings.Add(Function, { NativeFunction });
			}
		}
	}

	_Verse_Private___::FExtraIntrinsicAutoRegistrar EntityTransformIntrinsicRegistration(BindEntityTransformIntrinsics);
}
#endif

ETransformElements GetChangedTransformElements(const FTransform& Transform1, const FTransform& Transform2)
{
	ETransformElements TransformDeltaComponents = ETransformElements::None;
	if (!Transform1.TranslationEquals(Transform2))
	{
		TransformDeltaComponents |= ETransformElements::Translation;
	}

	if (!Transform1.RotationEquals(Transform2))
	{
		TransformDeltaComponents |= ETransformElements::Rotation;
	}

	if (!Transform1.Scale3DEquals(Transform2))
	{
		TransformDeltaComponents |= ETransformElements::Scale;
	}

	return TransformDeltaComponents;
}

static int32 GReplicateTransformAlongPredictsPayload = 1;
static FAutoConsoleVariableRef CVarReplicateTransformAlongPredictsPayload(TEXT("SceneGraph.Predicts.ReplicateTransformAlongPayload"), GReplicateTransformAlongPredictsPayload,
	TEXT("Server: a transform written inside a <predicts> handler travels with that frame's <predicts> payload, so a client lands it in the same instant as the vars written beside it instead of waiting for Iris, which can trail under load (SOL-10427). 0 leaves the transform to Iris alone."),
	ECVF_Default);

namespace UE::TransformUtils
{
	static bool bIsRemovingTransform = false;

	static const FName LocalTransformPropertyName = TEXT("__verse_0x272F15E7_LocalTransformInternal");
	static uint16 LocalTransformRepIndex = UINT16_MAX;
	/**
	 * The local transform's name as a <predicts> payload field,
	 * the key IVersePredictsModule::RegisterNativeReplicatedField maps to LocalTransformPropertyName.
	 */
	static const FAnsiString LocalTransformFieldName("LocalTransformInternal");
	static FDelegateHandle PredictsFieldsReceivedHandle;

	// Null when unset or garbage; callers then follow the parent
	static UObject* GetValidOriginObject(const TOptional<TInterfaceInstance<verse::origin>>& Origin)
	{
		UObject* Object = Origin.IsSet() ? Origin.GetValue().GetObject().Get() : nullptr;
		return IsValid(Object) ? Object : nullptr;
	}

#if WITH_EDITOR
	static FName GetOriginPropertyName()
	{
		static const FName Name = ::Verse::Names::VersePropToUEFName(TEXT("OriginInternal"));
		return Name;
	}
#endif // WITH_EDITOR

	// The local transform changes often, so mark it by its cached RepIndex instead of EntityReplicationUtil::MarkPropertyDirty's lookup.
	static void MarkLocalTransformDirty(const verse::transform_component* Component)
	{
		if (LocalTransformRepIndex != UINT16_MAX)
		{
			MARK_PROPERTY_DIRTY_UNSAFE(Component, LocalTransformRepIndex);
		}
	}

	// Client: the <predicts> payload's fields for a transform component,
	// the local transform a server write inside a <predicts> handler put there.
	// Claimed, so the stock write never touches the property:
	// the component hands it to the movement handler under the payload's frame,
	// the stamp Iris gives a write made in the last step before the replication pass, the default.
	// An earlier catch-up step or a delayed pass lands in its own slot.
	static void OnPredictsFieldsReceived(const UObject* WorldContext, UObject& Object, TArrayView<FPredictsReceivedField> Fields, uint64 ServerFrame)
	{
		verse::transform_component* Component = Cast<verse::transform_component>(&Object);
		if (Component == nullptr)
		{
			return;
		}
		for (FPredictsReceivedField& Field : Fields)
		{
			if (Field.Property == nullptr || Field.Value == nullptr || Field.Property->GetFName() != LocalTransformPropertyName)
			{
				continue;
			}
			Field.bClaimed = true;
			Component->ReceiveReplicatedLocalTransform(static_cast<int32>(ServerFrame), *static_cast<const FVTransform*>(Field.Value));
		}
	}

	// Client: lets Handler claim Received,
	// the local transform the server sent Component stamped ServerFrame, for its history.
	// Channel is how it arrived, Iris or the <predicts> payload,
	// which the handler needs to order the two at an equal frame.
	// True when it did.
	static bool TryConsumeReplicatedTransform(IReplicatedMovementHandler& Handler, IReplicatedMovementHandler::EChannel Channel,
		TNotNull<verse::transform_component*> Component, int32 ServerFrame, const FTransform& Received)
	{
		const FVector ReceivedScale = Received.GetScale3D();
		return Handler.TryConsumeReplicatedMovement(Channel, Component, ServerFrame, Received.GetLocation(), Received.GetRotation(), &ReceivedScale, nullptr, nullptr, nullptr, nullptr);
	}

	// Only authoring data realigns authored Euler on rotation changes, since that search would otherwise run on every simulated move in PIE
	static FVTransform CreateLocalTransformInternal(TNotNull<const verse::transform_component*> Component, const FTransform& NewLocalTransform, const FVTransform& PreviousLocalTransform)
	{
#if WITH_EDITOR
		if (UE::SceneGraphUtil::IsAuthoringEntityData(Component))
		{
			return VerseSpatialMath::CreateFromFTransformAligningAuthoredEuler(NewLocalTransform, PreviousLocalTransform);
		}
#endif // WITH_EDITOR
		return VerseSpatialMath::CreateFromFTransformKeepingAuthoredEuler(NewLocalTransform, PreviousLocalTransform);
	}
}

// The 0 to 4 scale every <predicts> transform policy cvar uses, UE::FTransformPredictUtils::EPredictsTransformPolicy.
static int32 GPredictsTransformAddPolicy = 0;
static FAutoConsoleVariableRef CVarPredictsTransformAddPolicy(TEXT("SceneGraph.Predicts.TransformAdd"), GPredictsTransformAddPolicy,
	TEXT("What a client <predicts> write to an entity without a transform component does, where it would add one: 0 adds it, 1 adds it with a warning, 2 skips with a warning, 3 skips and aborts the client prediction, 4 skips with a Verse runtime error. The server's write adds the component and replicates it either way."),
	ECVF_Default);

static int32 GPredictsOriginTransformReadPolicy = 0;
static FAutoConsoleVariableRef CVarPredictsOriginTransformReadPolicy(TEXT("SceneGraph.Predicts.OriginTransformRead"), GPredictsOriginTransformReadPolicy,
	TEXT("What a client <predicts> read of a transform under an entity origin does, itself or through an ancestor: 0 proceeds, 1 proceeds with a warning, 2 reads as the identity transform with a warning, 3 aborts the client prediction, 4 raises a Verse runtime error. A resimulation plays the followed entity back while it is there and reads the origin where each frame recorded it otherwise. From 2 up nothing of the origin is recorded or put back, and a change of origin is neither stamped nor handed to the prediction system: a resimulation reads every frame under the origin in place."),
	ECVF_Default);

static int32 GPredictsActorOriginTransformReadPolicy = 4;
static FAutoConsoleVariableRef CVarPredictsActorOriginTransformReadPolicy(TEXT("SceneGraph.Predicts.ActorOriginTransformRead"), GPredictsActorOriginTransformReadPolicy,
	TEXT("What a client <predicts> read of a transform under an origin that is not an entity does, an actor or a socket, itself or through what it follows, since a resimulation never rewinds what such an origin follows: 0 proceeds, 1 proceeds with a warning, 2 reads as the identity transform with a warning, 3 aborts the client prediction, 4 raises a Verse runtime error."),
	ECVF_Default);

static int32 GPredictsOriginTransformWritePolicy = 4;
static FAutoConsoleVariableRef CVarPredictsOriginTransformWritePolicy(TEXT("SceneGraph.Predicts.OriginTransformWrite"), GPredictsOriginTransformWritePolicy,
	TEXT("What a client <predicts> write to a transform under an origin does, itself or through an ancestor, since a resimulation never rewinds what the origin follows: 0 proceeds, 1 proceeds with a warning, 2 skips with a warning, 3 skips and aborts the client prediction, 4 skips with a Verse runtime error."),
	ECVF_Default);

static int32 GPredictsTransformReadPolicy = 0;
static FAutoConsoleVariableRef CVarPredictsTransformReadPolicy(TEXT("SceneGraph.Predicts.TransformRead"), GPredictsTransformReadPolicy,
	TEXT("What a client <predicts> read of a native Scene Graph transform does: 0 proceeds, 1 proceeds with a warning, 2 reads as the identity transform with a warning, 3 aborts the client prediction, 4 raises a Verse runtime error."),
	ECVF_Default);

static int32 GPredictsTransformWritePolicy = 0;
static FAutoConsoleVariableRef CVarPredictsTransformWritePolicy(TEXT("SceneGraph.Predicts.TransformWrite"), GPredictsTransformWritePolicy,
	TEXT("What a client <predicts> write to a native Scene Graph transform does: 0 proceeds, 1 proceeds with a warning, 2 skips with a warning, 3 skips and aborts the client prediction, 4 skips with a Verse runtime error."),
	ECVF_Default);

static int32 GPredictsTransformBridgeReadPolicy = 4;
static FAutoConsoleVariableRef CVarPredictsTransformBridgeReadPolicy(TEXT("SceneGraph.Predicts.TransformBridgeRead"), GPredictsTransformBridgeReadPolicy,
	TEXT("What a client <predicts> read of a directly actor-bridged transform does: 0 proceeds, 1 proceeds with a warning, 2 reads as the identity transform with a warning, 3 aborts the client prediction, 4 raises a Verse runtime error. Each binding uses this policy or its actor-rule override; a shared transform uses the strongest binding policy."),
	ECVF_Default);

static int32 GPredictsTransformBridgeWritePolicy = 4;
static FAutoConsoleVariableRef CVarPredictsTransformBridgeWritePolicy(TEXT("SceneGraph.Predicts.TransformBridgeWrite"), GPredictsTransformBridgeWritePolicy,
	TEXT("What a client <predicts> write to a directly actor-bridged transform does: 0 proceeds, 1 proceeds with a warning, 2 skips with a warning, 3 skips and aborts the client prediction, 4 skips with a Verse runtime error. Each binding uses this policy or its actor-rule override; a shared transform uses the strongest binding policy."),
	ECVF_Default);

static bool GKeepLocalWhenDependencyIsUnchanged = true;
static FAutoConsoleVariableRef CVarKeepLocalWhenDependencyIsUnchanged(TEXT("SceneGraph.Transform.KeepLocalWhenDependencyIsUnchanged"), GKeepLocalWhenDependencyIsUnchanged,
	TEXT("When a reparent or a rename changes only the outer names of the dependency of a transform_component, it keeps its local transform instead of its cached global transform. False restores the previous behavior."),
	ECVF_Default);

/**
 * The client <predicts> policies on entity transforms, and the tracking of the accesses they let through.
 * A friend of transform_component: it heals a transform and reads the bits the policies judge by, which no caller sees.
 */
struct UE::FTransformPredictUtils
{
	// What a client <predicts> transform operation does under a policy cvar, in the cvar's 0 to 4 order.
	enum class EPredictsTransformPolicy : int32
	{
		Proceed = 0,
		Warn,
		Skip,
		Abort,
		RuntimeError
	};

	static EPredictsTransformPolicy PredictsTransformPolicy(int32 CVarValue)
	{
		return static_cast<EPredictsTransformPolicy>(FMath::Clamp(CVarValue, static_cast<int32>(EPredictsTransformPolicy::Proceed), static_cast<int32>(EPredictsTransformPolicy::RuntimeError)));
	}

	// Whether the operation goes ahead under Policy, with or without a warning.
	static bool LetsThrough(EPredictsTransformPolicy Policy)
	{
		return Policy == EPredictsTransformPolicy::Proceed || Policy == EPredictsTransformPolicy::Warn;
	}

	// Applies a policy to the <predicts> transform operation MakeMessage describes, built only when the policy reports it.
	// Returns true when the operation proceeds.
	// The callers have established the client predicts context the abort needs.
	static bool ProceedsUnderPolicy(EPredictsTransformPolicy Policy, TFunctionRef<FString()> MakeMessage)
	{
		switch (Policy)
		{
		case EPredictsTransformPolicy::Proceed:
			break;
		case EPredictsTransformPolicy::Warn:
		case EPredictsTransformPolicy::Skip:
			UE_LOGF(LogEntity, Warning, "%ls", *MakeMessage());
			break;
		case EPredictsTransformPolicy::Abort:
			UE_LOGF(LogEntity, Warning, "%ls The client prediction is aborted.", *MakeMessage());
			VersePredicts().ClientAbortCurrentPredictsContext();
			break;
		case EPredictsTransformPolicy::RuntimeError:
			RAISE_VERSE_RUNTIME_ERROR(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, MakeMessage());
			break;
		}
		return LetsThrough(Policy);
	}

	// What the running top-level client <predicts> call has found out, kept until the call ends:
	// none of it changes while one call runs.
	// Game thread only, as client <predicts> code is.
	struct FClientPredictsCall
	{
		// The world of the last transform tracked, and its movement handler: null when the world is not a client's or has none.
		const UWorld* World = nullptr;
		IReplicatedMovementHandler* MovementHandler = nullptr;
		// What MovementHandler returned for the accesses it tracked in this call, 0 before the first.
		uint32 AccessFrameId = 0;
	};
	// Defined after the struct: FClientPredictsCall's default member initializers are usable only once the enclosing struct is complete.
	static FClientPredictsCall ClientPredictsCall;
	static inline FDelegateHandle ClientPredictsCallEndedHandle;

	static void ForgetClientPredictsCall()
	{
		ClientPredictsCall = FClientPredictsCall();
	}

	// A client's predicted code read or wrote Transform, from Verse or from a native on its behalf.
	// The world's movement handler, installed only while a prediction system such as Cadence runs,
	// starts tracking it so a rewind restores it.
	// Called inside a client predicts context, which the caller has established.
	// The handler keys on the object's identity and touches it only at a rewind through its own pointer,
	// so the const read path's component is passed on as is.
	static void TrackPredictedTransform(TNotNull<const verse::transform_component*> Transform, IReplicatedMovementHandler::EPredictedAccess Access)
	{
		FClientPredictsCall& Call = ClientPredictsCall;

		// The handler already tracked Transform in this call, and a repeated read tells it nothing new.
		if (Access == IReplicatedMovementHandler::EPredictedAccess::Read && Call.AccessFrameId != 0 && Transform->PredictedAccessFrameId == Call.AccessFrameId)
		{
			return;
		}

		UWorld* World = Transform->GetWorld();
		if (World == nullptr)
		{
			return;
		}

		if (World != Call.World)
		{
			Call.World = World;
			Call.MovementHandler = UE::Net::EntityReplicationUtil::IsClientWorld(World) ? World->GetReplicatedMovementHandler() : nullptr;
			Call.AccessFrameId = 0;
		}

		if (Call.MovementHandler != nullptr)
		{
			const uint32 AccessFrameId = Call.MovementHandler->TrackPredictedState(const_cast<verse::transform_component*>(NotNullGet(Transform)), Access);
			if (AccessFrameId != 0)
			{
				Call.AccessFrameId = AccessFrameId;
				Transform->PredictedAccessFrameId = AccessFrameId;
			}
		}
	}

	// Whether a client <predicts> write to Entity's transform proceeds as far as origins go:
	// always when OriginBased is No, under the SceneGraph.Predicts.OriginTransformWrite policy otherwise.
	// OriginBased is the transform's own, or what a component the write adds will derive from its parent.
	// Called inside a client predicts context.
	static bool IsAllowedToWriteOriginBasedTransform(const verse::entity* Entity, verse::transform_component::EOriginBasedTransform OriginBased)
	{
		return OriginBased == verse::transform_component::EOriginBasedTransform::No || ProceedsUnderPolicy(PredictsTransformPolicy(GPredictsOriginTransformWritePolicy),
			[Entity] { return FString::Printf(TEXT("<predicts> code can't write the transform of %s, which follows an origin, itself or through an ancestor: a resimulation never rewinds what the origin follows."), *GetNameSafe(Entity)); });
	}

	// The same for a write of Transform itself, healed by its caller's own read so what it follows is the current dependency's.
	static bool IsAllowedToWriteOriginBasedTransform(const verse::transform_component& Transform)
	{
		return IsAllowedToWriteOriginBasedTransform(Transform.GetEntity(), Transform.OriginBasedTransform);
	}

	// Whether a client <predicts> read of Transform proceeds as far as origins go, Transform healed by its caller's own read:
	// always when it is not origin-based, under the SceneGraph.Predicts.ActorOriginTransformRead policy once an origin that is not an entity
	// is among what it follows, under the SceneGraph.Predicts.OriginTransformRead policy under entity origins alone.
	static bool IsAllowedToReadOriginBasedTransform(const verse::transform_component& Transform)
	{
		switch (Transform.OriginBasedTransform)
		{
		case verse::transform_component::EOriginBasedTransform::No:
			return true;
		case verse::transform_component::EOriginBasedTransform::EntityOrigin:
			return ProceedsUnderPolicy(PredictsTransformPolicy(GPredictsOriginTransformReadPolicy),
				[&Transform] { return FString::Printf(TEXT("<predicts> code can't read the transform of %s, which follows an entity origin, itself or through an ancestor."), *GetNameSafe(Transform.GetEntity())); });
		case verse::transform_component::EOriginBasedTransform::ActorOrigin:
			return ProceedsUnderPolicy(PredictsTransformPolicy(GPredictsActorOriginTransformReadPolicy),
				[&Transform] { return FString::Printf(TEXT("<predicts> code can't read the transform of %s, which follows an origin that is not an entity, itself or through what it follows: a resimulation never rewinds what such an origin follows."), *GetNameSafe(Transform.GetEntity())); });
		}
		return true;
	}

	static EPredictsTransformPolicy ResolveTransformPolicy(EPredictsTransformAccessPolicy Selector, int32 NativePolicy, int32 BridgePolicy)
	{
		switch (Selector)
		{
		case EPredictsTransformAccessPolicy::Default:
			return PredictsTransformPolicy(NativePolicy);
		case EPredictsTransformAccessPolicy::BridgeDefault:
			return PredictsTransformPolicy(BridgePolicy);
		case EPredictsTransformAccessPolicy::Proceed:
			return EPredictsTransformPolicy::Proceed;
		case EPredictsTransformAccessPolicy::Warn:
			return EPredictsTransformPolicy::Warn;
		case EPredictsTransformAccessPolicy::Skip:
			return EPredictsTransformPolicy::Skip;
		case EPredictsTransformAccessPolicy::Abort:
			return EPredictsTransformPolicy::Abort;
		case EPredictsTransformAccessPolicy::RuntimeError:
			return EPredictsTransformPolicy::RuntimeError;
		case EPredictsTransformAccessPolicy::BridgeDefaultAtLeastWarn:
			return FMath::Max(PredictsTransformPolicy(BridgePolicy), EPredictsTransformPolicy::Warn);
		case EPredictsTransformAccessPolicy::BridgeDefaultAtLeastSkip:
			return FMath::Max(PredictsTransformPolicy(BridgePolicy), EPredictsTransformPolicy::Skip);
		case EPredictsTransformAccessPolicy::BridgeDefaultAtLeastAbort:
			return FMath::Max(PredictsTransformPolicy(BridgePolicy), EPredictsTransformPolicy::Abort);
		}
		checkf(false, TEXT("Reserved predicts transform access policy selector: %u"), static_cast<uint32>(Selector));
		return EPredictsTransformPolicy::RuntimeError;
	}

	static bool IsAllowedToReadTransform(const verse::transform_component& Transform)
	{
		return IsAllowedToReadOriginBasedTransform(Transform) && ProceedsUnderPolicy(
			ResolveTransformPolicy(Transform.PredictsTransformReadPolicy, GPredictsTransformReadPolicy, GPredictsTransformBridgeReadPolicy), [&Transform]
			{
				return Transform.PredictsTransformReadPolicy == EPredictsTransformAccessPolicy::Default
					? FString::Printf(TEXT("<predicts> code can't read the native Scene Graph transform of %s."), *GetNameSafe(Transform.GetEntity()))
					: FString::Printf(TEXT("<predicts> code can't read the transform of %s under its predicts access policy."), *GetNameSafe(Transform.GetEntity()));
			});
	}

	static bool IsAllowedToWriteTransform(const verse::transform_component& Transform)
	{
		return IsAllowedToWriteOriginBasedTransform(Transform) && ProceedsUnderPolicy(
			ResolveTransformPolicy(Transform.PredictsTransformWritePolicy, GPredictsTransformWritePolicy, GPredictsTransformBridgeWritePolicy), [&Transform]
			{
				return Transform.PredictsTransformWritePolicy == EPredictsTransformAccessPolicy::Default
					? FString::Printf(TEXT("<predicts> code can't write the native Scene Graph transform of %s."), *GetNameSafe(Transform.GetEntity()))
					: FString::Printf(TEXT("<predicts> code can't write the transform of %s under its predicts access policy."), *GetNameSafe(Transform.GetEntity()));
			});
	}

	// Whether a client <predicts> write may add a transform component to Entity.
	// A rewind takes an add back as an identity transform and leaves the component in its entity,
	// so code that asks whether the entity has one finds it in a replay from before the add.
	// Then the origin-write policy, judged by the parent the new component composes over, origin-based when that parent is:
	// what the component itself follows is derived only once it is in its entity, after the write that adds it.
	static bool IsAllowedToWriteMissingTransform(TNotNull<verse::entity*> Entity)
	{
		if (!verse::GetTLSPredictsClientContextNodeID().IsClient())
		{
			return true;
		}
		// A write let through with a warning is reported by the checked setter AddTransformComponent installs the pose with.
		const EPredictsTransformPolicy WritePolicy = PredictsTransformPolicy(GPredictsTransformWritePolicy);
		if (WritePolicy >= EPredictsTransformPolicy::Skip && !ProceedsUnderPolicy(WritePolicy,
			[Entity] { return FString::Printf(TEXT("<predicts> code can't write the native Scene Graph transform of %s."), *Entity->GetName()); }))
		{
			return false;
		}
		if (!ProceedsUnderPolicy(PredictsTransformPolicy(GPredictsTransformAddPolicy),
			[Entity] { return FString::Printf(TEXT("<predicts> code can't add a transform component to %s by writing its transform; give the entity one outside <predicts>."), *Entity->GetName()); }))
		{
			return false;
		}
		const verse::entity* Parent = Entity->GetParentNative();
		const verse::transform_component* ParentTransform = Parent != nullptr ? UE::SceneGraphAPI::GetRelevantTransformComponent(Parent) : nullptr;
		if (ParentTransform == nullptr)
		{
			return true;
		}
		// What the parent follows is its last reevaluation's: a pending dependency change is healed first, as the parent's own getters would
		const_cast<verse::transform_component*>(ParentTransform)->ConditionalReevaluateOriginAndUpdateTransform();
		return IsAllowedToWriteOriginBasedTransform(Entity, ParentTransform->OriginBasedTransform);
	}
};

#if WITH_EDITORONLY_DATA
namespace UE::EntityMetaData
{

/**
 * The record rules of every transform component class: what a transform component's override record describes.
 *
 * Results:
 *   - only its local transform (Read::IsLocalTransformField);
 *   - not its origin: the readers only check whether a level set one (FEntityMetaDataComposedComponent::IsUnrecordedValueSet).
 * The override system decides whether this level overrode it (the record writer saves deltas of the generated structs,
 * EntityMetaDataComponentLevelCodec.h).
 */
static Rules::FComponentRecordRules MakeTransformComponentRecordRules()
{
	Rules::FComponentRecordRules RecordRules;
	RecordRules.ShouldRecord = [](const UObject& Object, const FProperty& Property)
	{
		return Object.IsA<verse::transform_component>() && Read::IsLocalTransformField(Property.GetFName());
	};
	return RecordRules;
}

/**
 * What the entity's override record holds for a transform component: MakeTransformComponentRecordRules, only its local transform.
 *
 * Why: it is the value an instance's metadata most needs. A prefab instance's root entity always records it, since placing the prefab
 * overrides it; a child entity never moved records none and leaves its transform to the parent level. A transform component is never
 * replaced, only moved.
 */
static const bool bRecordRulesRegistered = []()
{
	Rules::RegisterComponentRecordRules([]() -> const UClass* { return verse::transform_component::StaticClass(); }, [](const UObject&) { return MakeTransformComponentRecordRules(); });
	return true;
}();

} // namespace UE::EntityMetaData

#endif // WITH_EDITORONLY_DATA

UE::FTransformPredictUtils::FClientPredictsCall UE::FTransformPredictUtils::ClientPredictsCall;

bool UE::FTransformResimulationUtils::ResimulatesEntityOrigins()
{
	return UE::FTransformPredictUtils::LetsThrough(UE::FTransformPredictUtils::PredictsTransformPolicy(GPredictsOriginTransformReadPolicy));
}

UObject* UE::FTransformResimulationUtils::GetOriginProxy(const verse::transform_component& TransformComponent)
{
	return UE::TransformUtils::GetValidOriginObject(TransformComponent.OriginProxyInternal.Get());
}

void UE::FTransformResimulationUtils::SetOriginProxy(verse::transform_component& TransformComponent, UObject* OriginProxy)
{
	using FOrigin = TInterfaceInstance<verse::origin>;
	TransformComponent.OriginProxyInternal.Set(OriginProxy != nullptr ? TOptional<FOrigin>(FOrigin(OriginProxy)) : TOptional<FOrigin>(), &TransformComponent);
	// Read at once rather than at a signal: the execution graph applies a change of dependency late,
	// so a transform whose proxy has just been replaced would not hear what it follows now
	TransformComponent.ReevaluateOriginAndUpdateTransform(verse::transform_component::ETransformChangedSignal::Signal,
		verse::transform_component::EOriginChangedTransformBehavior::PreserveLocalTransform);
}

namespace verse
{

// ----------------------------------------------------------------
// transform_component
// ----------------------------------------------------------------
TRANSFORM_COMPONENT_IMPL()

void transform_component::GetLifetimeReplicatedProps( TArray<FLifetimeProperty>& OutLifetimeProps ) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	// Set the local transform as a custom condition property so it can be disabled on-demand
	{
		UClass* MyClass = StaticClass();
		FProperty* LocalTransformProperty = GetReplicatedProperty(MyClass, StaticClass(), UE::TransformUtils::LocalTransformPropertyName);
		if (ensure(LocalTransformProperty))
		{
			/** Always: a client whose prediction matched the received value still has to hand the stamped state to the movement handler. */
			RegisterReplicatedLifetimeProperty(LocalTransformProperty, OutLifetimeProps, FDoRepLifetimeParams { .Condition = COND_Custom, .RepNotifyCondition = REPNOTIFY_Always });

			UE::TransformUtils::LocalTransformRepIndex = LocalTransformProperty->RepIndex;
		}
	}

	UE::Net::EntityReplicationUtil::MakeLifetimePropertiesPushBased(*this, *StaticClass(), OutLifetimeProps);
}

void transform_component::BeginDestroy()
{
	Super::BeginDestroy();

	if (!IsEngineExitRequested())
	{
		// Deregister as it is lazy created
		UnregisterTransformChangedConnector();
	}
}

void transform_component::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(LastDependentTransformUpdateConnectors.GetAllocatedSize());
}

void transform_component::OnInitializedInternal()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::OnInitializedInternal);
	Super::OnInitializedInternal();

	InitializeTransformDependency();

	const FTransformFragment TransformFragment(GetGlobalFTransformDirect());
	UE::SceneGraphAPI::Mass::AddInitializationFragment(GetEntityChecked(), FConstStructView::Make(TransformFragment));
	UE::SceneGraphAPI::Mass::AddInitializationSignal(GetEntityChecked(), UE::Mass::Signals::TransformChanged);
}

#if WITH_EDITORONLY_DATA
FName transform_component::GetLocalTransformVerseName()
{
	return GET_MEMBER_NAME_CHECKED(transform_component, LocalTransformInternal);
}

FName transform_component::GetOriginVerseName()
{
	return GET_MEMBER_NAME_CHECKED(transform_component, OriginInternal);
}

#endif // WITH_EDITORONLY_DATA

void transform_component::OnUninitializingInternal()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::OnUninitializingInternal);
	// Pending composition only: a component removed and re-added before the entity is built
	// stages its current transform instead of colliding with the stale one.
	// A live entity keeps the fragment: the contributors that read it release their own fragments through deferred commands,
	// and the client removes replicated components one by one from a live entity.
	UE::SceneGraphAPI::Mass::RemoveInitializationFragment(GetEntityChecked(), FTransformFragment::StaticStruct());

	UninitializeTransformDependency();

	UnregisterTransformChangedConnector();

	Super::OnUninitializingInternal();
}

FTransform transform_component::GetGlobalFTransform() const
{
	return VerseSpatialMath::GetFTransform(GetGlobalTransform());
}

FVTransform transform_component::GetGlobalTransform() const
{
	const FVTransform GlobalTransform = GetGlobalTransformUntracked();
	// Healed first, so what it follows is the current dependency's.
	// A read the policy lets through is tracked so a rewind restores what it read.
	if (verse::GetTLSPredictsClientContextNodeID().IsClient())
	{
		if (!UE::FTransformPredictUtils::IsAllowedToReadTransform(*this))
		{
			return VerseSpatialMath::CreateFromFTransform(FTransform::Identity);
		}
		UE::FTransformPredictUtils::TrackPredictedTransform(this, IReplicatedMovementHandler::EPredictedAccess::Read);
	}
	return GlobalTransform;
}

FVTransform transform_component::GetGlobalTransformUntracked() const
{
	// Heal our dependent transform before returning ours if a dependency changed since our last
	// reevaluation - a new signal, or the dependency itself went away
	if (ensureMsgf(IsInGameThread(), TEXT("Consider using GetGlobalFTransformDirect on other threads")))
	{
		const_cast<transform_component*>(this)->ConditionalReevaluateOriginAndUpdateTransform();
	}

	return GlobalTransformInternal.Get();
}

FTransform transform_component::GetGlobalFTransformUntracked() const
{
	return VerseSpatialMath::GetFTransform(GetGlobalTransformUntracked());
}

void transform_component::GetGlobalTransform(Eaccessor, FVTransform& OutGlobalTransform) const
{
	OutGlobalTransform = GetGlobalTransform();
}

FVTransform transform_component::GetLocalTransform() const
{
	const FVTransform LocalTransform = GetLocalTransformUntracked();
	// As in GetGlobalTransform
	if (verse::GetTLSPredictsClientContextNodeID().IsClient())
	{
		if (!UE::FTransformPredictUtils::IsAllowedToReadTransform(*this))
		{
			return VerseSpatialMath::CreateFromFTransform(FTransform::Identity);
		}
		UE::FTransformPredictUtils::TrackPredictedTransform(this, IReplicatedMovementHandler::EPredictedAccess::Read);
	}
	return LocalTransform;
}

FTransform transform_component::GetLocalFTransformUntracked() const
{
	return VerseSpatialMath::GetFTransform(GetLocalTransformUntracked());
}

FVTransform transform_component::GetLocalTransformUntracked() const
{
	// Heal our dependent transform before returning ours if a dependency changed since our last
	// reevaluation - a new signal, or the dependency itself went away
	if (ensureMsgf(IsInGameThread(), TEXT("Consider using GetLocalFTransformDirect on other threads")))
	{
		const_cast<transform_component*>(this)->ConditionalReevaluateOriginAndUpdateTransform();
	}

	return LocalTransformInternal.Get();
}

void transform_component::GetLocalTransform(Eaccessor, FVTransform& OutLocalTransform) const
{
	OutLocalTransform = GetLocalTransform();
}

FTransform transform_component::GetLocalFTransform() const
{
	return VerseSpatialMath::GetFTransform(GetLocalTransform());
}

FTransform transform_component::GetLocalFTransformDirect() const
{
	return VerseSpatialMath::GetFTransform(LocalTransformInternal.Get());
}

void transform_component::SetOrigin(Eaccessor, TOptional<TInterfaceInstance<origin>> const& NewOrigin)
{
	if (NewOrigin.IsSet())
	{
		SetOriginInternal(NewOrigin.GetValue());
	}
	else
	{
		ResetOrigin();
	}
}

void transform_component::SetOrigin(TInterfaceInstance<origin> NewOrigin)
{
	// We are not preventing circular dependencies anymore, we just let the user do it and
	// let execution manager output an error about the circular dependency
	SetOriginInternal(NewOrigin);
}

static UObject* GetOrCreateOriginProxy(TInterfaceInstance<origin> NewOrigin, TVal<TNonNullPtr<entity>> Entity, UObject* Outer)
{
	// To add replicated data, we need to own the object.
	UObject* Out = NewOrigin.GetObject();
	checkf(IsValid(Out), TEXT("Expecting to always have a valid object"));

	// Try to create an OriginProxy if NewOrigin implements origin_proxy_provider or is an entity
	// Otherwise duplicate the origin
	if (Out)
	{
		// Entity
		if (entity* OriginEntity = Cast<entity>(Out))
		{
			UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), ASimulationEntity::GetEntityOwner(Entity));

			entity_origin_proxy* Proxy = NewObject<entity_origin_proxy>(Entity.Get().Get(), NAME_None, GetInstantiationFlags());
			Proxy->SetEntity(TNonNullPtr<entity>(OriginEntity));
			Out = Proxy;
		}
		// Has proxy provider
		else if (Out->GetClass()->ImplementsInterface(origin_proxy_provider::StaticClass()))
		{
			UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), ASimulationEntity::GetEntityOwner(Entity));

			origin_proxy_provider Provider{ TNonNullPtr<UObject>(Out) };
			const TIfNoRuntimeError<TNonNullPtr<origin_proxy>> Proxy = Provider->GetOrCreateOriginProxy(FExecutionContext::GetActiveContext(), Entity.Get());
			if (Proxy.IsSet())
			{
				Out = Proxy.GetValue().Get();
			}
		}

		// @todo: Need a new API method from network to know if this object is already network referable.
		// Right now, let's just assume it is not.
		if (!Out->IsIn(Entity))
		{
			Out = StaticDuplicateObject(Out, Outer);
		}
	}

	return Out;
}

void transform_component::SetOriginInternal(TInterfaceInstance<origin> NewOrigin)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::SetOriginInternal);

	Modify(/*bAlwaysMarkDirty*/false);

	const bool bIsEntitySet = Entity.Get().IsInitialized();
	if (!ensureMsgf(bIsEntitySet, TEXT("Expecting the entity to be set at this point")))
	{
		return;
	}

	OriginInternal.Set(TInterfaceInstance<origin>(NewOrigin), this);
	UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &OriginInternal);
	OnOriginChanged();
}

void transform_component::OnOriginChanged()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::OnOriginChanged);

	const bool bIsReplicating = IsInitialized().IsSet();

	// Stop replicating the previous origin when initialized
	if (bIsReplicating)
	{
		RemoveOriginFromReplication();
	}

	if (OriginInternal.Get().IsSet() && !UE::TransformUtils::GetValidOriginObject(OriginInternal.Get()))
	{
		UE_LOGF(LogEntity, Warning, "Ignoring an invalid origin, following the parent instead. %ls(0x%p)", *GetName(), this);
		OriginInternal.Set(TOptional<TInterfaceInstance<origin>>(), this);
		UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &OriginInternal);
	}

	if (OriginInternal.Get().IsSet())
	{
		OriginProxyInternal.Set(TInterfaceInstance<origin>(GetOrCreateOriginProxy(OriginInternal.Get().GetValue(), Entity, this)), this);
	}
	else
	{
		OriginProxyInternal.Set(TOptional<TInterfaceInstance<origin>>(), this);
	}
	UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &OriginProxyInternal);

	if (bIsReplicating)
	{
		AddOriginToReplication();
	}

	ReevaluateOriginAndUpdateTransform(ETransformChangedSignal::Signal);
	// A change of origin that leaves the local transform as it was writes nothing that stamps the batch.
	// Stamped here, it reaches a client with the frame it was made at (IReplicatedMovementHandler::ConsumeReplicatedDependentChange).
	// Only while a resimulation puts entity origins back: no client has a use for that frame otherwise.
	if (UE::FTransformResimulationUtils::ResimulatesEntityOrigins())
	{
		StampReplicatedServerFrame();
	}
}

void transform_component::AddOriginToReplication()
{
	if (UObject* ProxyObject = UE::TransformUtils::GetValidOriginObject(OriginProxyInternal.Get()))
	{
		UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(this, ProxyObject);
	}
}

void transform_component::RemoveOriginFromReplication()
{
	// Also removes a proxy that became garbage after it was added
	if (const TOptional<TInterfaceInstance<origin>>& CurrentOrigin = OriginProxyInternal.Get(); CurrentOrigin.IsSet())
	{
		UE::Net::FSceneGraphNetAPI::RemoveReplicatedSubObject(this, CurrentOrigin.GetValue().GetObject());
	}
}

TOptional<TInterfaceInstance<origin>> transform_component::GetOrigin() const
{
	return OriginInternal.Get();
}

const entity* transform_component::GetOriginParentEntity(const entity* Child)
{
	if (const transform_component* ChildTransform = Child->GetComponentByType<transform_component>())
	{
		if (const UObject* ChildOriginObject = UE::TransformUtils::GetValidOriginObject(ChildTransform->OriginProxyInternal.Get()))
		{
			const origin_proxy* ChildOriginProxy = Cast<const origin_proxy>(ChildOriginObject);
			return ChildOriginProxy ? ChildOriginProxy->GetEntity() : nullptr;
		}
	}
	return Child->GetParentNative();
}

const transform_component* transform_component::GetNearestTransformComponent(const entity* Target)
{
	while (Target)
	{
		if (const transform_component* Transform = Target->GetComponentByType<transform_component>())
		{
			return Transform;
		}
		Target = Target->GetParentNative();
	}
	return nullptr;
}

void transform_component::ResetOrigin()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::ResetOrigin);

	if (OriginInternal.Get().IsSet() || OriginProxyInternal.Get().IsSet())
	{
		OriginInternal.Set(TOptional<TInterfaceInstance<origin>>(), this);
		UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &OriginInternal);
		OnOriginChanged();
	}
}

bool transform_component::IsOriginForEntity(const entity* Target, EIncludeParents IncludeParents) const
{
	const entity* OwningEntity = GetEntity();
	
	if (OwningEntity == Target)
	{
		return true;
	}
	if (const transform_component* TargetTransform = Target->GetComponentByType<transform_component>())
	{
		if (const UObject* TargetOriginObject = UE::TransformUtils::GetValidOriginObject(TargetTransform->OriginProxyInternal.Get()))
		{
			const verse::origin_proxy* TargetOriginProxy = Cast<const origin_proxy>(TargetOriginObject);
			if (TargetOriginProxy && TargetOriginProxy->GetEntity() == OwningEntity)
			{
				return true;
			}
		}
	}

	if (IncludeParents == EIncludeParents::Yes)
	{
		const verse::entity* Parent = GetOriginParentEntity(Target);
		while (Parent)
		{
			if (Parent == OwningEntity)
			{
				return true;
			}
			Parent = GetOriginParentEntity(Parent);
		}
	}

	return false;
}

const FUpdateConnector& transform_component::GetTransformChangedConnector() const
{
	RegisterTransformChangedConnector();
	return TransformChangedConnector;
}

void transform_component::SignalRenderTransformChanged()
{
	// Ahead of the connector test: a transform with no dependent still has a render offset to publish.
	if (IsInScene())
	{
		UE::SceneGraphAPI::Mass::MarkRenderOffsetDirty(GetEntityChecked());
	}

	// Not connected: nothing listens to this transform and nothing follows it
	if (TransformChangedConnector.IsConnected())
	{
		FExecutionManager::Get().Signal(TransformChangedConnector);
	}
}

void transform_component::OnTransformUpdated(ETransformChangedSignal TransformChangedSignal)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::OnTransformUpdated);

	// SkipSignal: a heal consuming a signal event - propagation already marked the dependent chain
	if (TransformChangedSignal == ETransformChangedSignal::Signal && TransformChangedConnector.IsConnected())
	{
		FExecutionManager::Get().Signal(TransformChangedConnector);
	}

	if (IsInScene())
	{
		// Direct read: the cached global value is the value this update decided to publish;
		// the non-direct accessor re-scans dependent connectors and can re-evaluate a value just written.
		UE::SceneGraphAPI::Mass::MarkTransformDirty(GetEntityChecked(), GetGlobalFTransformDirect());
		UE::Net::EntityReplicationUtil::SetObjectNeedsWorldLocationUpdate(GetEntity(), true);
	}
}

void transform_component::SetPredictsTransformAccessPolicies(UE::EPredictsTransformAccessPolicy ReadPolicy, UE::EPredictsTransformAccessPolicy WritePolicy)
{
	checkf(ReadPolicy <= UE::EPredictsTransformAccessPolicy::BridgeDefaultAtLeastAbort && WritePolicy <= UE::EPredictsTransformAccessPolicy::BridgeDefaultAtLeastAbort, TEXT("Reserved predicts transform access policy selector"));
	PredictsTransformReadPolicy = ReadPolicy <= UE::EPredictsTransformAccessPolicy::BridgeDefaultAtLeastAbort ? ReadPolicy : UE::EPredictsTransformAccessPolicy::RuntimeError;
	PredictsTransformWritePolicy = WritePolicy <= UE::EPredictsTransformAccessPolicy::BridgeDefaultAtLeastAbort ? WritePolicy : UE::EPredictsTransformAccessPolicy::RuntimeError;
}

void transform_component::SetGlobalFTransform(const FTransform& NewGlobalTransform)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::SetGlobalFTransform);

	// The component's own healed read, ahead of the gates: the origin gate reads what the transform follows, which the heal derived
	const FTransform CurrentGlobalTransform = GetGlobalFTransformUntracked();
	// A write the policies let through is tracked so a rewind restores it
	if (verse::GetTLSPredictsClientContextNodeID().IsClient())
	{
		if (!UE::FTransformPredictUtils::IsAllowedToWriteTransform(*this))
		{
			return;
		}
		UE::FTransformPredictUtils::TrackPredictedTransform(this, IReplicatedMovementHandler::EPredictedAccess::Write);
	}
	SetGlobalFTransformUntracked(NewGlobalTransform, CurrentGlobalTransform);
}

void transform_component::SetGlobalFTransformUntracked(const FTransform& NewGlobalTransform, const FTransform& CurrentGlobalTransform)
{
	// Bypass predicts access checks and tracking, not normal transform updates.
	// The caller supplies an already healed current transform.
	if (!CurrentGlobalTransform.Equals(NewGlobalTransform))
	{
		GlobalTransformInternal.Set(VerseSpatialMath::CreateFromFTransform(NewGlobalTransform), this);

		LocalTransformInternal.Set(UE::TransformUtils::CreateLocalTransformInternal(this, NewGlobalTransform.GetRelativeTransform(LastDependentTransform), LocalTransformInternal.Get()), this);
		UE::TransformUtils::MarkLocalTransformDirty(this);
		StampReplicatedServerFrame();
		ReplicateAlongPredictsPayload();

		OnTransformUpdated();
	}
}

void transform_component::SetGlobalFTransformDirect(const FTransform& NewGlobalTransform)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::SetGlobalFTransformDirect);

	if (!GetGlobalFTransform().Equals(NewGlobalTransform))
	{
		GlobalTransformInternal.Set(VerseSpatialMath::CreateFromFTransform(NewGlobalTransform), this);
	
		OnTransformUpdated();
	}
}

FTransform transform_component::GetGlobalFTransformDirect() const
{
	return VerseSpatialMath::GetFTransform(GlobalTransformInternal.Get());
}

void transform_component::SetGlobalTransform(FVTransform const& NewGlobalTransform)
{
	SetGlobalFTransform(VerseSpatialMath::GetFTransform(NewGlobalTransform));
}

void transform_component::SetLocalFTransform(const FTransform& NewLocalTransform)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::SetLocalFTransform);

	// The component's own healed read, ahead of the gates: the origin gate reads what the transform follows, which the heal derived
	const FTransform CurrentLocalTransform = GetLocalFTransformUntracked();
	// A write the policies let through is tracked so a rewind restores it
	if (verse::GetTLSPredictsClientContextNodeID().IsClient())
	{
		if (!UE::FTransformPredictUtils::IsAllowedToWriteTransform(*this))
		{
			return;
		}
		UE::FTransformPredictUtils::TrackPredictedTransform(this, IReplicatedMovementHandler::EPredictedAccess::Write);
	}
	SetLocalFTransformUntracked(NewLocalTransform, CurrentLocalTransform);
}

void transform_component::SetLocalFTransformUntracked(const FTransform& NewLocalTransform, const FTransform& CurrentLocalTransform)
{
	if (!CurrentLocalTransform.Equals(NewLocalTransform))
	{
		Modify(/*bAlwaysMarkDirty*/false);
		
		LocalTransformInternal.Set(UE::TransformUtils::CreateLocalTransformInternal(this, NewLocalTransform, LocalTransformInternal.Get()), this);
		UE::TransformUtils::MarkLocalTransformDirty(this);
		StampReplicatedServerFrame();
		ReplicateAlongPredictsPayload();

		GlobalTransformInternal.Set(VerseSpatialMath::CreateFromFTransform(NewLocalTransform * LastDependentTransform), this);

		OnTransformUpdated();
	}
}

void transform_component::SetLocalTransform(FVTransform const& NewLocalTransform)
{
	SetLocalFTransform(VerseSpatialMath::GetFTransform(NewLocalTransform));
}

void transform_component::StampReplicatedServerFrame()
{
	const bool bStampEnabled = UE::Net::EntityReplicationUtil::IsReplicatedServerFrameStampEnabled();
	if (!bStampEnabled && !bHasReplicatedServerFrameStamp)
	{
		return;
	}

	UWorld* World = GetWorld();
	const entity* OwningEntity = GetEntity();
	if (OwningEntity == nullptr || !UE::Net::EntityReplicationUtil::IsInReplicatedWorld(World) || UE::Net::EntityReplicationUtil::IsClientWorld(World))
	{
		return;
	}

	/** An unstamped write clears the frame: leaving the previous one would pair this transform with a frame it does not belong to. */
	const IReplicatedMovementHandler* Handler = bStampEnabled ? World->GetReplicatedMovementHandler() : nullptr;
	const int32 ServerFrame = Handler ? Handler->GetCurrentReplicatedServerFrame() : INDEX_NONE;
	bHasReplicatedServerFrameStamp = UE::Net::EntityReplicationUtil::SetReplicatedServerFrameStamp(OwningEntity, ServerFrame);
}

void transform_component::ReplicateAlongPredictsPayload()
{
	if (GReplicateTransformAlongPredictsPayload == 0)
	{
		return;
	}
	/**
	 * Unstamped, no client could order the copy against Iris.
	 * Replication off, no client gets the transform either way.
	 */
	if (!bHasReplicatedServerFrameStamp || bDisableTransformReplication)
	{
		return;
	}
	/** Read before the calls below: most writes are made outside a handler. */
	IVersePredictsModule& Predicts = VersePredicts();
	if (!Predicts.IsRunningInServerPredictsContext())
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!IsSupportedForNetworking() || World == nullptr ||
		!UE::Net::EntityReplicationUtil::IsInReplicatedWorld(World) || UE::Net::EntityReplicationUtil::IsClientWorld(World))
	{
		return;
	}
	/**
	 * Registered before the mark: a mark on an unregistered object is dropped,
	 * and a new object's first replication carries its <predicts> vars only.
	 */
	Predicts.ServerRegisterObject(World, this);
	Predicts.ServerMarkObjectFieldDirty(World, this, UE::TransformUtils::LocalTransformFieldName);
}

IReplicatedMovementHandler* transform_component::ReplicatedMovementHandlerFor(int32 ServerFrame) const
{
	if (!UE::Net::EntityReplicationUtil::IsReplicatedServerFrameStampEnabled() || ServerFrame <= 0 || !IsInitialized())
	{
		return nullptr;
	}
	UWorld* World = GetWorld();
	/** Replay playback carries another session's frames, so it never reaches the handler. */
	return (World != nullptr && !World->IsPlayingReplay()) ? World->GetReplicatedMovementHandler() : nullptr;
}

void transform_component::OnRep_LocalTransformInternal(const FVTransform& PreviousLocalTransform)
{
	/**
	 * Iris wrote the value into LocalTransformInternal before this notify.
	 * The frame it belongs to comes with the batch when the entity stamps them, unstamped at or below 0.
	 */
	const int32 ServerFrame = UE::Net::EntityReplicationUtil::IsReplicatedServerFrameStampEnabled() ? UE::Net::FNetContext::GetReceivedServerFrameStamp() : INDEX_NONE;
	/** A tracked entity keeps its prediction: its handler compares the received state against the matching frame and corrects through a resim. */
	IReplicatedMovementHandler* Handler = ReplicatedMovementHandlerFor(ServerFrame);
	if (Handler != nullptr && UE::TransformUtils::TryConsumeReplicatedTransform(*Handler, IReplicatedMovementHandler::EChannel::Replication, this, ServerFrame,
		VerseSpatialMath::GetFTransform(LocalTransformInternal.Get())))
	{
		/**
		 * Iris wrote the received value over LocalTransformInternal.
		 * The handler owning the correction, the local transform it replaced goes back.
		 * That is what Iris hands the RepNotify while net.Iris.UsePrevReceivedStateForOnReps is off.
		 */
		LocalTransformInternal.Set(PreviousLocalTransform, this);
		return;
	}
	ApplyReplicatedLocalTransform();
}

void transform_component::ReceiveReplicatedLocalTransform(int32 ServerFrame, const FVTransform& NewLocalTransform)
{
	/**
	 * No handler to judge the copy, unstamped or without Cadence:
	 * refused, since nothing could order it against the Iris update of a later write.
	 */
	IReplicatedMovementHandler* Handler = ReplicatedMovementHandlerFor(ServerFrame);
	if (Handler == nullptr)
	{
		return;
	}
	/**
	 * Claimed: landed in its slot, or dropped as a copy of a frame Iris already delivered
	 * or as older than a frame the object holds, the handler's records deciding.
	 * Nothing wrote LocalTransformInternal on this path, so a claim leaves it as it is.
	 * Declined: the newest the object received, so it applies as an Iris value does.
	 */
	if (UE::TransformUtils::TryConsumeReplicatedTransform(*Handler, IReplicatedMovementHandler::EChannel::Payload, this, ServerFrame,
		VerseSpatialMath::GetFTransform(NewLocalTransform)))
	{
		return;
	}
	LocalTransformInternal.Set(NewLocalTransform, this);
	ApplyReplicatedLocalTransform();
}

void transform_component::ApplyReplicatedLocalTransform()
{
	EOriginChangedTransformBehavior ChangedTransformBehavior = EOriginChangedTransformBehavior::Default;
	if (OriginProxyInternal.Get().IsSet())
	{
		// Make sure we keep the replicated LocalTransform by updating the global transform before calling ReevaluateOriginAndUpdateTransform().
		FTransform NewDependentTransform = GetDependentTransform();
		const FTransform NewGlobalTransform = VerseSpatialMath::GetFTransform(LocalTransformInternal.Get()) * NewDependentTransform;

		// if the global transform has changed, then we'll need to pass that information to ReevaluateOriginAndUpdateTransform() so
		// that UpdateTransform is actually invoked.
		if (!VerseSpatialMath::GetFTransform(GlobalTransformInternal.Get()).Equals(NewGlobalTransform))
		{
			ChangedTransformBehavior = EOriginChangedTransformBehavior::ForceOnTransformUpdate;
		}

		GlobalTransformInternal.Set(VerseSpatialMath::CreateFromFTransform(NewGlobalTransform), this);
	}

	if (IsInitialized())
	{
		// If the dependent transform component didn't change, call UpdateTransforms here
		// otherwise wait for what changed it, an OnRep_Origin most of the time
		FTransform NewDependentTransform;
		FUpdateConnectorList NewDependentTransformUpdateConnector;
		GetDependentInformation(NewDependentTransform, NewDependentTransformUpdateConnector);
		if (NewDependentTransformUpdateConnector == LastDependentTransformUpdateConnectors)
		{
			ReevaluateOriginAndUpdateTransform(ETransformChangedSignal::Signal, ChangedTransformBehavior);
		}
		else if (ChangedTransformBehavior == EOriginChangedTransformBehavior::ForceOnTransformUpdate)
		{
			// The reevaluation is left to what changed the dependent transform component, which is not always an OnRep_Origin:
			// an origin whose entity became relevant on this client only signals.
			// That reevaluation finds the global transform written above already in place and notifies nothing, so the move is notified here.
			OnTransformUpdated(ETransformChangedSignal::Signal);
		}
	}
}

void transform_component::ApplyWrittenLocalTransform()
{
	// On a server this is a local transform write like the setters', so Iris has to send it with this frame's stamp
	StampReplicatedServerFrame();
	ApplyReplicatedLocalTransform();
}

void transform_component::OnRep_OriginProxyInternal()
{
	// Make sure we keep the replicated LocalTransform by updating the global transform before calling ReevaluateOriginAndUpdateTransform().
	FTransform NewDependentTransform = GetDependentTransform();
	GlobalTransformInternal.Set(VerseSpatialMath::CreateFromFTransform(VerseSpatialMath::GetFTransform(LocalTransformInternal.Get()) * NewDependentTransform), this);

	if (IsInitialized())
	{
		ReevaluateOriginAndUpdateTransform(ETransformChangedSignal::Signal, EOriginChangedTransformBehavior::ForceOnTransformUpdate);
	}

	/**
	 * The frame the server changed the origin at comes with the batch when the entity stamps them.
	 * The handler files the change at that frame.
	 * A rewind behind the frame this client heard of it at then reads each frame under the origin the server had.
	 * Only while a resimulation puts entity origins back.
	 */
	if (UE::FTransformResimulationUtils::ResimulatesEntityOrigins())
	{
		const int32 ServerFrame = UE::Net::EntityReplicationUtil::IsReplicatedServerFrameStampEnabled() ? UE::Net::FNetContext::GetReceivedServerFrameStamp() : INDEX_NONE;
		if (IReplicatedMovementHandler* Handler = ReplicatedMovementHandlerFor(ServerFrame))
		{
			Handler->ConsumeReplicatedDependentChange(this, ServerFrame);
		}
	}
}

void transform_component::GetReplicatedCustomConditionState(FCustomPropertyConditionState& OutActiveState) const
{
	if (UE::TransformUtils::LocalTransformRepIndex != UINT16_MAX)
	{
		OutActiveState.SetActiveState(UE::TransformUtils::LocalTransformRepIndex, !bDisableTransformReplication);
	}
}

void transform_component::RegisterPredictsTransformReplication()
{
	VersePredicts().RegisterNativeReplicatedField(StaticClass(), UE::TransformUtils::LocalTransformFieldName, UE::TransformUtils::LocalTransformPropertyName);
	UE::TransformUtils::PredictsFieldsReceivedHandle = IVersePredictsModule::ClientOnFieldsReceived.AddStatic(&UE::TransformUtils::OnPredictsFieldsReceived);
	UE::FTransformPredictUtils::ClientPredictsCallEndedHandle = verse::FPredictsContextDelegates::OnTopLevelPredictsContextExited.AddStatic(&UE::FTransformPredictUtils::ForgetClientPredictsCall);
}

void transform_component::UnregisterPredictsTransformReplication()
{
	IVersePredictsModule::ClientOnFieldsReceived.Remove(UE::TransformUtils::PredictsFieldsReceivedHandle);
	UE::TransformUtils::PredictsFieldsReceivedHandle.Reset();
	verse::FPredictsContextDelegates::OnTopLevelPredictsContextExited.Remove(UE::FTransformPredictUtils::ClientPredictsCallEndedHandle);
	UE::FTransformPredictUtils::ClientPredictsCallEndedHandle.Reset();
}

void transform_component::DisableTransformReplication()
{
	if (!bDisableTransformReplication)
	{
		bDisableTransformReplication = true;

		SetLocalTransformRepCondition(false);
		/** A copy marked for the frame's <predicts> payload goes nowhere either. */
		if (UWorld* World = GetWorld())
		{
			VersePredicts().ServerClearObjectFieldDirty(World, this, UE::TransformUtils::LocalTransformFieldName);
		}
	}
}

void transform_component::EnableTransformReplication()
{
	if (bDisableTransformReplication)
	{
		bDisableTransformReplication = false;

		SetLocalTransformRepCondition(true);
	}
}

void transform_component::SetLocalTransformRepCondition(bool bAllowReplication)
{
	if (IsSimulating().IsSet() && UE::TransformUtils::LocalTransformRepIndex != UINT16_MAX)
	{
		if (replication_component* RepComp = Entity->GetComponentByType<replication_component>())
		{
			if (RepComp->IsReplicationEnabled())
			{
				UE::Net::Private::FNetPropertyConditionManager::Get().SetPropertyActive(this, UE::TransformUtils::LocalTransformRepIndex, bAllowReplication);
			}
		}
	}
}

void transform_component::InitializeTransformDependency()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::InitializeTransformDepdency);

	if (const TOptional<TInterfaceInstance<origin>>& CurrentOrigin = OriginInternal.Get())
	{
		if (IsInitialized())
		{
			// If the origin was authored in editor and serialized directly into OriginInternal, it bypasses SetOriginInternal()
			// This ensures OriginProxyInternal is properly initialized
			// A garbage proxy (bad data) is rebuilt as well
			if (CurrentOrigin.IsSet() && !UE::TransformUtils::GetValidOriginObject(OriginProxyInternal.Get()))
			{
				if (!UE::TransformUtils::GetValidOriginObject(CurrentOrigin))
				{
					UE_LOGF(LogEntity, Warning, "Ignoring an invalid origin, following the parent instead. %ls(0x%p)", *GetName(), this);
				}
				else
				{
					OriginProxyInternal.Set(TInterfaceInstance<origin>(GetOrCreateOriginProxy(CurrentOrigin.GetValue(), Entity, this)), this);
					UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &OriginProxyInternal);
				}
			}

			AddOriginToReplication();
		}
	}

	ReevaluateOriginAndUpdateTransform(ETransformChangedSignal::Signal);

	// If this transform component was added while the entity was already in the scene graph,
	// We need to make sure any descendant transform component knows about this new transform component
	if (Entity->IsAddingComponent())
	{
		FForEachEntityHelper::VisitDescendants(Entity, [](TNotNull<entity*> Descendant)
		{
			if (transform_component* ChildTransformComponent = Descendant->GetComponentByType<transform_component>())
			{
				ChildTransformComponent->ReevaluateOriginAndUpdateTransform(ETransformChangedSignal::Signal);
				return FForEachEntityHelper::EControlFlow::StepOver;
			}
			return FForEachEntityHelper::EControlFlow::StepInto;
		});
	}

#if WITH_EDITOR
	// This event was removed because of performance issues in shipping, but it was necessary in editor.
	// We only need it in the case this entity is an origin, this is the way the dependents will receive
	// the newest updated transform once the component is initialized correctly
	if (UE::SceneGraphUtil::IsAuthoringEntityData(this))
	{
		OnTransformUpdated();
	}
#endif // WITH_EDITOR

}

void transform_component::UninitializeTransformDependency()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::UninitializeTransformDependency);

	if (UpdateTransformsConnector.IsConnected())
	{
		FExecutionManager::Get().Unregister(UpdateTransformsConnector);
	}

	if (OriginInternal.Get().IsSet() || OriginProxyInternal.Get().IsSet())
	{
		if (IsInitialized())
		{
			RemoveOriginFromReplication();
		}
	}

	// If this transform component was removed while the entity stays in the scene graph,
	// We need to make sure any descendant transform component knows about the fact it is now gone
	if (Entity->IsRemovingComponent())
	{
#if DO_ENSURE
		ensureMsgf(!UE::TransformUtils::bIsRemovingTransform, TEXT("This logic is not reentrant."));
		TGuardValue Guard(UE::TransformUtils::bIsRemovingTransform, true);
#endif // DO_ENSURE

		FForEachEntityHelper::VisitDescendants(Entity, [](TNotNull<entity*> Descendant)
		{
			if (transform_component* ChildTransformComponent = Descendant->GetComponentByType<transform_component>())
			{
				ChildTransformComponent->ReevaluateOriginAndUpdateTransform(ETransformChangedSignal::Signal);
				return FForEachEntityHelper::EControlFlow::StepOver;
			}
			return FForEachEntityHelper::EControlFlow::StepInto;
		});
	}
}

void transform_component::UpdateTransforms(float)
{
	// The graph delivers the dependent-transform signal here, but a getter poll may already have
	// consumed it: ConditionalReevaluateOriginAndUpdateTransform heals only when something is pending
	ConditionalReevaluateOriginAndUpdateTransform();
}

void transform_component::ReevaluateOriginAndUpdateTransform(ETransformChangedSignal TransformChangedSignal, EOriginChangedTransformBehavior OriginChangedTransformBehavior)
{
	// An originating reevaluation consumes whatever signal is pending on the node at this point
	const uint64 ConsumedSerial = IsInitialized() ? FExecutionManager::Get().GetSignalSerial(UpdateTransformsConnector) : 0;
	ReevaluateOriginAndUpdateTransformInternal(TransformChangedSignal, OriginChangedTransformBehavior, ConsumedSerial);
}

void transform_component::ReevaluateOriginAndUpdateTransformInternal(ETransformChangedSignal TransformChangedSignal, EOriginChangedTransformBehavior OriginChangedTransformBehavior, uint64 ConsumedSerial)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(transform_component::ReevaluateOriginAndUpdateTransform);

	if (!IsInitialized())
	{
		UE_LOGF(LogEntity, Verbose, "Component is not initialized. Skipping Reevaluate Origin and Update Transform, as it sets some important properties that should only be on initialized entities. .  %ls(0x%p)", *GetName(), this);
		return;
	}

	if (bReevaluatingTransform)
	{
		UE_LOGF(LogEntity, Verbose, "Circular dependency detected. %ls(0x%p)", *GetName(), this);
		return;
	}

	const bool bOldReevaluatingTransform = bReevaluatingTransform;
	bReevaluatingTransform = true;
	ON_SCOPE_EXIT
	{
		bReevaluatingTransform = bOldReevaluatingTransform;
	};

	FDependentTag NewDependentTag;
	FTransform NewDependentTransform;
	FUpdateConnectorList NewDependentTransformUpdateConnectors;
	const EOriginBasedTransform OldOriginBased = OriginBasedTransform;
	EOriginBasedTransform OriginBased = EOriginBasedTransform::No;
	const transform_component* DependentTransformComponent = nullptr;
	GetDependentInformation(NewDependentTransform, NewDependentTransformUpdateConnectors, &NewDependentTag, &OriginBased, &DependentTransformComponent);
	OriginBasedTransform = OriginBased;

	bool bConnectorsMatch = NewDependentTransformUpdateConnectors == LastDependentTransformUpdateConnectors;
	bool bPreserveGlobal = false;

	if (!UpdateTransformsConnector.IsConnected() || !bConnectorsMatch)
	{
		if (UpdateTransformsConnector.IsConnected())
		{
			FExecutionManager::Get().Unregister(UpdateTransformsConnector);
		}

		if (NewDependentTransformUpdateConnectors.Num())
		{
			FUpdateDependencies GlobalTransformDeps;
			for (const FUpdateConnectorWeak& DependentConnector : NewDependentTransformUpdateConnectors)
			{
				GlobalTransformDeps.SignaledBy.Add(DependentConnector);
			}
			if (TransformChangedConnector.IsConnected())
			{
				GlobalTransformDeps.Signaling.Add(TransformChangedConnector);
			}

			// Gather the propagation into the world's stand-alone TransformComputation graph so it runs at explicit points
			// (between the Gameplay and TransformUpdated windows, and at EndFrame); without a world it stays floating and runs with the signaled graphs.
			UpdateTransformsConnector = UWorldExecutionSubsystem::GetTransformComputationOrGlobal(GetExecutionSubsystem()).RegisterObject(this, &transform_component::UpdateTransforms, GlobalTransformDeps);
		}

		// A fresh connector has consumed nothing yet
		ConsumedSerial = 0;

		UWorld* World = GetWorld();
		if (World && UE::Net::EntityReplicationUtil::IsClientWorld(World))
		{
			// Preserving the global transform causes the LocalTransform to be overridden on the client 
			// which can cause a desync in server and client values for the LocalTransform
			bPreserveGlobal = false;
		}
		else
		{
			// Adding a new entity to a world results in PreserveGlobal=false. Removing and re-adding that entity would result in PreserveGlobal=true
			// because the LastDependentTags are set at this point. This is to keep entities in-place during reparenting. If the intention is to
			// actually remove the entity from the scene and add to another scene, this becomes an inconsistency:
			// 1. Add Entity A to Scene 1 -> Preserve local
			// 2. Remove Entity A from Scene 1
			// 3. Add Entity A to Scene 2 -> Preserve global
			// So far this only happens to CDOs (EntityPrefab editor), so as a band-aid we never allow PreserveGlobal=true for them. The user should never
			// reparent them anyway. See UE-282495 for reference.
			const bool IsEntityClassDefaultObject = Entity.Get().IsInitialized() && Entity->HasAnyFlags(RF_ClassDefaultObject);
			
			bPreserveGlobal = !IsEntityClassDefaultObject &&
							OriginChangedTransformBehavior != EOriginChangedTransformBehavior::PreserveLocalTransform && 
							bLastDependentTagSet &&
							LastDependentTag != NewDependentTag;
		}
	}

	const bool bForceOnTransformUpdate = OriginChangedTransformBehavior == EOriginChangedTransformBehavior::ForceOnTransformUpdate;
	bool bChangedNotified = false;

	if (bPreserveGlobal)
	{
		FTransform NewLocalTransform = VerseSpatialMath::GetFTransform(GlobalTransformInternal.Get()).GetRelativeTransform(NewDependentTransform);
		if (bForceOnTransformUpdate || !VerseSpatialMath::GetFTransform(LocalTransformInternal.Get()).Equals(NewLocalTransform))
		{
			LocalTransformInternal.Set(UE::TransformUtils::CreateLocalTransformInternal(this, NewLocalTransform, LocalTransformInternal.Get()), this);
			UE::TransformUtils::MarkLocalTransformDirty(this);
			StampReplicatedServerFrame();
			// Not marked for the <predicts> payload: this local is the same global under a new origin,
			// which a client only learns through Iris.
			OnTransformUpdated(TransformChangedSignal);
			bChangedNotified = true;
		}
	}
	else
	{
		// TODO the conversions between FTransform and FVTransform here are slow
		FTransform NewGlobalTransform = VerseSpatialMath::GetFTransform(LocalTransformInternal.Get()) * NewDependentTransform;
		if (bForceOnTransformUpdate || !VerseSpatialMath::GetFTransform(GlobalTransformInternal.Get()).Equals(NewGlobalTransform))
		{
			GlobalTransformInternal.Set(VerseSpatialMath::CreateFromFTransform(NewGlobalTransform), this);
			OnTransformUpdated(TransformChangedSignal);
			bChangedNotified = true;
		}
	}

	// The dependents derive what they follow through origins from this at their next reevaluation,
	// so a change of it with nothing moved is still broadcast, as a move would be
	const bool bOriginChanged = OldOriginBased != OriginBasedTransform;
	if (bOriginChanged && !bChangedNotified)
	{
		OnTransformUpdated(TransformChangedSignal);
	}

	if (IsInScene())
	{
		// Where the entity is presented may have changed, and its render offset has to be evaluated again when it has.
		// A change of its own is marked by SignalRenderTransformChanged, so only what comes from its parent or origin is handled here.
		const bool bConsumedSignal = ConsumedSerial != LastUpdateTransformsSignalSerial;
		if (!bChangedNotified && (bConsumedSignal || bOriginChanged))
		{
			// Nothing moved, yet its parent or origin signaled, or the entity went from one kind of origin to another.
			// A signal that moves nothing is how the render signal of its parent or origin arrives: this entity is presented elsewhere with it.
			// Rare, so always evaluated.
			UE::SceneGraphAPI::Mass::MarkRenderOffsetDirty(GetEntityChecked());
		}
		else if (UE::SceneGraphAPI::Mass::HasAnyRenderOffsetWork())
		{
			// No world has a render offset queued or carried the rest of the time, and a move then looks nothing up.
			// The entity moved, or was reevaluated with no signal behind it.
			// Neither changes an offset of its own.
			// Frequent, so evaluated only while its parent or origin has a render offset queued or carried.
			// That is the one case where a move changes how far from where it is simulated the entity is presented.
			UE::SceneGraphAPI::Mass::MarkRenderOffsetDirtyIfOriginParentHasOffset(GetEntityChecked(), DependentTransformComponent);
		}
	}

	LastDependentTransform = NewDependentTransform;
	if (!bConnectorsMatch)
	{
		LastDependentTransformUpdateConnectors = NewDependentTransformUpdateConnectors;
	}
	LastDependentTag = NewDependentTag;
	bLastDependentTagSet = true;

	LastUpdateTransformsSignalSerial = ConsumedSerial;
}

void transform_component::ConditionalReevaluateOriginAndUpdateTransform()
{
	// One walk answers both: whether a heal is needed at all, and the serial it consumes
	uint64 ConsumedSerial = 0;
	if (!FExecutionManager::Get().NeedsUpdate(UpdateTransformsConnector, LastUpdateTransformsSignalSerial, &ConsumedSerial))
	{
		return;
	}

	// A new event was already carried to our TransformChangedConnector, and beyond, by propagation. No
	// new event means the node lost its signal gating (the signaled-by dependency unregistered) - a
	// structural change the graph never announced to our dependents, so this reevaluation must broadcast
	const ETransformChangedSignal TransformChangedSignal = ConsumedSerial != LastUpdateTransformsSignalSerial
		? ETransformChangedSignal::SkipSignal : ETransformChangedSignal::Signal;
	ReevaluateOriginAndUpdateTransformInternal(TransformChangedSignal, EOriginChangedTransformBehavior::Default, ConsumedSerial);
}

void transform_component::GetDependentInformation(
	FTransform& OutDependentTransform,
	FUpdateConnectorList& OutDependentList,
	FDependentTag* OutDependentTag,
	EOriginBasedTransform* OutOriginBased,
	const transform_component** OutDependentTransformComponent) const
{
	OutDependentList.Reset();
	if (OutDependentTransformComponent)
	{
		*OutDependentTransformComponent = nullptr;
	}
	if (OutDependentTag)
	{
		*OutDependentTag = FDependentTag();
	}
	if (OutOriginBased)
	{
		*OutOriginBased = EOriginBasedTransform::No;
	}

	// A client can run rep notifies before the component is bound to its entity
	if (!Entity.Get().IsInitialized())
	{
		OutDependentTransform = FTransform::Identity;
		return;
	}

	auto GetDependantHash = [](const UObject* Object, const uint32 Hash) -> FDependentTag
	{
		const uint32 IdentityTag = GKeepLocalWhenDependencyIsUnchanged ? HashCombineFast(Hash, GetTypeHash(FObjectKey(Object))) : 0;
		uint32 Result = Hash;
		while (Object)
		{
			Result = HashCombineFast(Result, GetTypeHash(Object->GetFName()));
			Object = Object->GetOuter();
		}
		return FDependentTag(Result, IdentityTag);
	};

	if (UObject* OriginProxyObject = UE::TransformUtils::GetValidOriginObject(OriginProxyInternal.Get()))
	{
		// Origin-based under an origin of any kind, what the client <predicts> origin policies judge a read or a write by:
		// one that is not an entity, which a resimulation has no record of, unless an entity origin answers below
		if (OutOriginBased)
		{
			*OutOriginBased = EOriginBasedTransform::ActorOrigin;
		}

		if (origin_proxy* OriginProxy = Cast<origin_proxy>(OriginProxyObject))
		{
			if (OutOriginBased)
			{
				*OutOriginBased = EOriginBasedTransform::EntityOrigin;
			}

			uint32 DependentSourceHash = OriginProxy->GetDependentTagSeed();
			entity* DependentEntity = OriginProxy->GetEntity();
			const transform_component* DependentTransComp = DependentEntity ? UE::SceneGraphAPI::GetRelevantTransformComponent(DependentEntity) : nullptr;
			if (OutDependentTransformComponent)
			{
				*OutDependentTransformComponent = DependentTransComp;
			}

			ON_SCOPE_EXIT
			{
				if (OutDependentTag)
				{
					*OutDependentTag = GetDependantHash(OriginProxy, DependentSourceHash);
				}
			};

			const bool bHasValidDependant = DependentEntity && DependentTransComp;
			if (bHasValidDependant)
			{
				OutDependentList.Add(DependentTransComp->GetTransformChangedConnector());
				if (DependentEntity->IsInitialized())
				{
					// The graph's own read of what this transform follows, not a <predicts> read of it
					OutDependentTransform = OriginProxy->GetDependentTransform(DependentTransComp->GetGlobalFTransformUntracked());
					OriginProxy->SetFallbackFTransform(OutDependentTransform);
					// What the followed entity follows is among what this transform follows, read after the heal above
					if (OutOriginBased && DependentTransComp->OriginBasedTransform == EOriginBasedTransform::ActorOrigin)
					{
						*OutOriginBased = EOriginBasedTransform::ActorOrigin;
					}
					return;
				}
			}

			OutDependentList.Add(OriginProxy->GetOriginChangedConnector());

#if WITH_EDITOR
			if (UE::SceneGraphUtil::IsAuthoringEntityData(this))
			{
				// We need in editor to have a different tag when the origin is not setup correctly (does not have valid dependant) so that 
				// when it gets setup, this entity will keep its global transform.
				// This is not a concern in the non editor case, because the only time we would not have that dependent information is 
				// because the dependent is not replicated and this is handled by replicating the fallback transform separately.
				if (!bHasValidDependant)
				{
					DependentSourceHash++;
				}
				OutDependentTransform = DependentEntity ? OriginProxy->GetDependentTransform(UE::SceneGraphAPI::GetGlobalFTransform(DependentEntity)) : FTransform::Identity;
			}
			else
#endif // WITH_EDITOR
			{
				// If we get here the followed object is not replicated on the client, so use the fallback transform the server published.
				OutDependentTransform = OriginProxy->GetFallbackFTransform();
			}

			return;
		}

		if (actor_origin* OriginActor = Cast<actor_origin>(OriginProxyObject))
		{
			if (const AActor* DependentActor = OriginActor->GetActorNative())
			{
				if (OutDependentTag)
				{
					uint32 DependentSourceHash = 0x831b430e;
					if (socket_origin* OriginSocket = Cast<socket_origin>(OriginActor))
					{
						DependentSourceHash = GetTypeHash(OriginSocket->GetFName());
					}
					*OutDependentTag = GetDependantHash(DependentActor, DependentSourceHash);
				}
				OutDependentTransform = OriginActor->GetTransformNative();
			}
			else
			{
				OutDependentTransform = FTransform::Identity;
				UE_LOGF(LogEntity, Warning, "Actor origin not set yet. %ls(0x%p)", *GetName(), this);
			}
			
			OutDependentList.Add(OriginActor->GetTransformChangedConnector());
			return;
		}

		// Handle derived origin type which can't be resolved within the Entity module
		if (const FUpdateConnector* RegisteredConnector = FOriginConnectorRegistry::TryGetConnector(OriginProxyObject))
		{
			if (OutDependentTag)
			{
				// Seed is supplied per-type at FOriginConnectorRegistry::Register() time so that
				// swapping between two registered origin types produces a distinct dependent tag.
				UObject* RegisteredOriginObject = OriginProxyObject;
				const uint32 DependentSourceHash = FOriginConnectorRegistry::GetDependentTagSeed(RegisteredOriginObject);
				*OutDependentTag = GetDependantHash(RegisteredOriginObject, DependentSourceHash);
			}

			OutDependentList.Add(*RegisteredConnector);

			FVTransform Transform;
			UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), ASimulationEntity::GetEntityOwner(Entity));
			OriginProxyInternal.Get().GetValue()->GetTransform(FExecutionContext::GetActiveContext(), Transform);
			OutDependentTransform = VerseSpatialMath::GetFTransform(Transform);
			return;
		}

		UE_LOGF(LogEntity, Warning, "Not fully implemented, only origins that are entities are supporting live dependency update! %ls(0x%p)", *GetName(), this);

		// @todo output a warning that we only support entity/actor dependencies for now
		FVTransform Transform;
		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), ASimulationEntity::GetEntityOwner(Entity));
		OriginProxyInternal.Get().GetValue()->GetTransform(FExecutionContext::GetActiveContext(), Transform);
		OutDependentTransform = VerseSpatialMath::GetFTransform(Transform);
		return;
	}

	if (entity* Parent = Entity->GetParentNative())
	{
		if (const transform_component* OutDependentTransComp = UE::SceneGraphAPI::GetRelevantTransformComponent(Parent))
		{
			if (OutDependentTransformComponent)
			{
				*OutDependentTransformComponent = OutDependentTransComp;
			}
			// The graph's own read of the parent, not a <predicts> read of it.
			// It heals the parent, and what the parent follows through origins is read after it.
			OutDependentTransform = OutDependentTransComp->GetGlobalFTransformUntracked();
			if (OutOriginBased)
			{
				*OutOriginBased = OutDependentTransComp->OriginBasedTransform;
			}
			if (OutDependentTag)
			{
				*OutDependentTag = GetDependantHash(OutDependentTransComp, 0);
			}
			OutDependentList.Add(OutDependentTransComp->GetTransformChangedConnector());
			return;
		}
	}

	// No dependencies, OutDependentList will be empty
	OutDependentTransform = FTransform::Identity;
}

FTransform transform_component::GetDependentTransform() const
{
	FTransform DependentTransform;
	FUpdateConnectorList DependentList;
	GetDependentInformation(DependentTransform, DependentList);
	return DependentTransform;
}

void transform_component::RegisterTransformChangedConnector() const
{
	if (!TransformChangedConnector.IsConnected())
	{
		if (ensureMsgf(!HasAnyFlags(RF_BeginDestroyed), TEXT("Creating a connector on the transform component after it was destroyed is not allowed")))
		{
			UE_LOGF(LogEntity, VeryVerbose, "Register the transform changed connector for component %ls(0x%p) ", *GetName(), this);
			FUpdateDependencies TransformChangedConnectorDeps;
			if (UpdateTransformsConnector.IsConnected())
			{
				TransformChangedConnectorDeps.RunAfter.Add(UpdateTransformsConnector);
			}
			TransformChangedConnector = FExecutionManager::Get().RegisterSyncNode(TEXT("TransformChanged"), /*bSignalable*/true, TransformChangedConnectorDeps);
		}
		else
		{
			UE_LOGF(LogEntity, VeryVerbose, "Trying to register the transform changed connector for component %ls(0x%p) when destroyed", *GetName(), this);
		}
	}
}

void transform_component::UnregisterTransformChangedConnector()
{
	if (TransformChangedConnector.IsConnected())
	{
		if (FExecutionManager* ExecutionManager = FExecutionManager::TryGet())
		{
			UE_LOGF(LogEntity, VeryVerbose, "Unregister the transform changed connector for component %ls(0x%p)", *GetName(), this);
			ExecutionManager->Unregister(TransformChangedConnector);
		}
		else
		{
			UE_LOGF(LogEntity, VeryVerbose, "Unable to unregister the transform changed connector for component %ls(0x%p)", *GetName(), this);
		}
	}
}

#if WITH_EDITOR
void transform_component::OnTearDownForReInstantiation(TNotNull<UWorld*> InWorld)
{
	UninitializeTransformDependency();
	
	UnregisterTransformChangedConnector();

	Super::OnTearDownForReInstantiation(InWorld);
}

void transform_component::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	// Handle Details panel edits (reset/paste), which bypass SetOrigin(). Rebuilds the origin proxy from the new origin
	// before Super::PostEditChangeChainProperty() re-adds the entity, so the transaction records a consistent pair for undo/redo
	const bool bIsOriginEdit = PropertyChangedEvent.GetMemberPropertyName() == UE::TransformUtils::GetOriginPropertyName();
	if (bIsOriginEdit && IsValid(this) && Entity.Get().IsInitialized())
	{
		verse::FScopeSuspendAutomaticPropertyEvents Scope;
		OnOriginChanged();
	}

	Super::PostEditChangeChainProperty(PropertyChangedEvent);

	// For non-interactive changes, descendant transforms are updated during entity reinitialization. However if this
	//  was an interactive change, we need to trigger the update ourselves, since we won't be reinitializing.
	bool bIsInteractive = (PropertyChangedEvent.ChangeType & EPropertyChangeType::Interactive) != 0;
	if (UE::SceneGraphUtil::IsAuthoringEntityData(this) && bIsInteractive)
	{
		ReevaluateOriginAndUpdateTransform(ETransformChangedSignal::Signal, EOriginChangedTransformBehavior::ForceOnTransformUpdate);
	}
}
#endif // WITH_EDITOR


void SceneGraph::operator_U_2eGetGlobalTransform_U(TNonNullPtr<entity> Entity, FVTransform& OutGlobalTransform)
{
	const verse::transform_component* Transform = UE::SceneGraphAPI::GetRelevantTransformComponent(Entity);
	OutGlobalTransform = VerseSpatialMath::CreateFromFTransform(Transform != nullptr ? Transform->GetGlobalFTransform() : FTransform::Identity);
}

void SceneGraph::operator_U_2eGetLocalTransform_U(TNonNullPtr<entity> Entity, FVTransform& OutLocalTransform)
{
	OutLocalTransform = VerseSpatialMath::CreateFromFTransform(UE::SceneGraphAPI::GetLocalFTransform(Entity));
}

TOptional<TInterfaceInstance<origin> > SceneGraph::operator_U_2eGetOrigin_U(TNonNullPtr<entity> Entity)
{
	return UE::SceneGraphAPI::GetTransformOrigin(Entity);
}

void SceneGraph::operator_U_2eSetGlobalTransform_U(TNonNullPtr<entity> Entity, FVTransform const &NewGlobalTransform)
{
	/** Inside a client prediction, an entity the client cannot resolve aborts the prediction instead of moving a stale copy. */
	if (VersePredicts().ClientShouldAbortOnAccessOf(Entity.Get()))
	{
		VersePredicts().ClientAbortCurrentPredictsContext();
		return;
	}
	UE::SceneGraphAPI::SetGlobalFTransform(Entity, VerseSpatialMath::GetFTransform(NewGlobalTransform));
}

void SceneGraph::operator_U_2eSetLocalTransform_U(TNonNullPtr<entity> Entity, FVTransform const & NewLocalTransform)
{
	UE::SceneGraphAPI::SetLocalFTransform(Entity, VerseSpatialMath::GetFTransform(NewLocalTransform));
}

void SceneGraph::operator_U_2eSetOrigin_U(TNonNullPtr<entity> Entity, TInterfaceInstance<origin> NewOrigin)
{
	UE::SceneGraphAPI::SetTransformOrigin(Entity, NewOrigin);
}

void SceneGraph::operator_U_2eResetOrigin_U(TNonNullPtr<entity> Entity)
{
	UE::SceneGraphAPI::ResetTransformOrigin(Entity);
}

} // verse

namespace
{
	verse::entity* ValidateEntityTransformTarget(UObject* Entity, const TCHAR* MethodName)
	{
		if (VersePredicts().ClientShouldAbortOnAccessOf(Entity))
		{
			VersePredicts().ClientAbortCurrentPredictsContext();
			return nullptr;
		}
		verse::entity* VerseEntity = Cast<verse::entity>(Entity);
		if (!VerseEntity)
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Attempt to read a NULL entity in `%s`."), MethodName);
			return nullptr;
		}
		return VerseEntity;
	}
}

FVTransform UEntityTransformIntrinsics::GetGlobalTransform(UObject* Entity)
{
	verse::entity* VerseEntity = ValidateEntityTransformTarget(Entity, TEXT("GetGlobalTransform"));
	if (!VerseEntity)
	{
		return FVTransform{};
	}

	const FTransform GlobalTransform = UE::SceneGraphAPI::GetGlobalFTransform(VerseEntity);
	V_REPORT_FUNCTION_CALL("operator'.GetGlobalTransform'(:entity,:tuple())", "/Verse.org/SceneGraph");
	return VerseSpatialMath::CreateFromFTransform(GlobalTransform);
}

void UEntityTransformIntrinsics::SetGlobalTransform(UObject* Entity, FVTransform NewGlobalTransform)
{
	verse::entity* VerseEntity = ValidateEntityTransformTarget(Entity, TEXT("SetGlobalTransform"));
	if (!VerseEntity)
	{
		return;
	}

	UE::SceneGraphAPI::SetGlobalFTransform(VerseEntity, VerseSpatialMath::GetFTransform(NewGlobalTransform));
	V_REPORT_FUNCTION_CALL("operator'.SetGlobalTransform'(:entity,:transform)", "/Verse.org/SceneGraph");
}


// SceneGraphAPI

FTransform UE::SceneGraphAPI::GetGlobalFTransform(TNotNull<const verse::entity*> Entity)
{
	if (const verse::transform_component* TransComp = GetRelevantTransformComponent(Entity))
	{
		return TransComp->GetGlobalFTransform();
	}
	return FTransform::Identity;
}

FTransform UE::SceneGraphAPI::GetRenderGlobalFTransform(TNotNull<const verse::entity*> Entity)
{
	const verse::transform_component* TransComp = GetRelevantTransformComponent(Entity);
	if (TransComp == nullptr)
	{
		return FTransform::Identity;
	}

	const UWorld* World = TransComp->GetWorld();
	const IReplicatedMovementHandler* MovementHandler = World != nullptr ? World->GetReplicatedMovementHandler() : nullptr;
	FTransform RenderTransform;
	if (MovementHandler != nullptr && MovementHandler->GetRenderTransform(TransComp, RenderTransform))
	{
		return RenderTransform;
	}
	return TransComp->GetGlobalFTransformUntracked();
}

void UE::SceneGraphAPI::SetGlobalFTransform(TNotNull<verse::entity*> Entity, const FTransform& NewGlobalTransform,
	const ETransformElements TransformedElements /*= ETransformElements::All*/,
	bool bInteractive /*= false*/)
{
	if (verse::transform_component* TransComp = Entity->GetComponentByType<verse::transform_component>())
	{
		SetGlobalTransformOnComponent(TransComp, NewGlobalTransform, TransformedElements, bInteractive);
	}
	else if (UE::FTransformPredictUtils::IsAllowedToWriteMissingTransform(Entity))
	{
		if (verse::entity* Parent = Entity->GetParentNative())
		{
			// The write's own read of the parent it composes over, not a <predicts> read of the parent
			const verse::transform_component* ParentTransform = GetRelevantTransformComponent(Parent);
			FTransform LocalTransform = NewGlobalTransform.GetRelativeTransform(ParentTransform != nullptr ? ParentTransform->GetGlobalFTransformUntracked() : FTransform::Identity);
			AddTransformComponent(Entity, &LocalTransform);
		}
		else
		{
			AddTransformComponent(Entity, &NewGlobalTransform);
		}
	}
}

FTransform UE::SceneGraphAPI::GetLocalFTransform(TNotNull<const verse::entity*> Entity)
{
	if (verse::transform_component* TransComp = Entity->GetComponentByType<verse::transform_component>())
	{
		return TransComp->GetLocalFTransform();
	}
	return FTransform::Identity;
}

void UE::SceneGraphAPI::SetLocalFTransform(TNotNull<verse::entity*> Entity, const FTransform& NewLocalTransform,
	const ETransformElements TransformedElements /*= ETransformElements::All*/,
	bool bInteractive /*= false*/)
{
	if (verse::transform_component* TransComp = Entity->GetComponentByType<verse::transform_component>())
	{
		SetLocalTransformOnComponent(TransComp, NewLocalTransform, TransformedElements, bInteractive);
	}
	else if (UE::FTransformPredictUtils::IsAllowedToWriteMissingTransform(Entity))
	{
		AddTransformComponent(Entity, &NewLocalTransform);
	}
	
}

TOptional<TInterfaceInstance<verse::origin>> UE::SceneGraphAPI::GetTransformOrigin(TNotNull<const verse::entity*> Entity)
{
	if (verse::transform_component* TransComp = Entity->GetComponentByType<verse::transform_component>())
	{
		return TransComp->GetOrigin();
	}
	return TOptional<TInterfaceInstance<verse::origin>>();
}

void UE::SceneGraphAPI::SetTransformOrigin(TNotNull<verse::entity*> Entity, TInterfaceInstance<verse::origin> Origin)
{
	if (verse::transform_component* TransComp = Entity->GetComponentByType<verse::transform_component>())
	{
		SetOriginOnTransformComponent(TransComp, Origin);
		return;
	}

	AddTransformComponent(Entity, /*LocalTransform*/nullptr, Origin);
}

void UE::SceneGraphAPI::ResetTransformOrigin(TNotNull<verse::entity*> Entity)
{
	if (verse::transform_component* TransComp = Entity->GetComponentByType<verse::transform_component>())
	{
		return TransComp->ResetOrigin();
	}
}

verse::transform_component* UE::SceneGraphAPI::AddTransformComponent(TNotNull<verse::entity*> Entity, const FTransform* LocalTransform /* = nullptr*/, TOptional<TInterfaceInstance<verse::origin>> Origin /* = TOptional<TInterfaceInstance<verse::origin>>() */)
{
	if (verse::transform_component* TransformComponent = ConstructComponent<verse::transform_component>(Entity))
	{
		if (LocalTransform)
		{
			// While the component is not yet added, passing the transform here is equivalent to setting the
			// initial offset.
			SetLocalTransformOnComponent(TransformComponent, *LocalTransform);
		}

		if (Origin.IsSet())
		{
			SetOriginOnTransformComponent(TransformComponent, Origin.GetValue());
		}

		if (AddComponent(Entity, TransformComponent))
		{
			// A component added on behalf of client <predicts> code is that code's first write to it,
			// registered now that the component is in its entity, where the prediction's provider finds it.
			// Until this write the entity stood at an identity local, which the add tells the handler to rewind to.
			// An origin given with the component changes what that local composes over, so that add stays a plain write.
			if (verse::GetTLSPredictsClientContextNodeID().IsClient())
			{
				UE::FTransformPredictUtils::TrackPredictedTransform(TransformComponent,
					Origin.IsSet() ? IReplicatedMovementHandler::EPredictedAccess::Write : IReplicatedMovementHandler::EPredictedAccess::Add);
			}
			return TransformComponent;
		}
	}
	return nullptr;
}

void UE::SceneGraphAPI::SetGlobalTransformOnComponent(
	TNotNull<verse::transform_component*> TransformComp, 
	const FTransform& NewTransform, 
	const ETransformElements TransformedElements /*= ETransformElements::All*/,
	bool bInteractive /*= false*/)
{
#if WITH_EDITOR
	if (SceneGraphUtil::IsAuthoringEntityData(TransformComp))
	{
		FTransform DependentTransform = TransformComp->GetDependentTransform();
		DependentTransform.NormalizeRotation();
		FTransform NewLocalTransform = NewTransform.GetRelativeTransform(DependentTransform);
		NewLocalTransform.NormalizeRotation();
	
		SetLocalTransformOnComponent(TransformComp, NewLocalTransform, TransformedElements, bInteractive);
	}
	else
#endif // WITH_EDITOR
	{
		TransformComp->SetGlobalFTransform(NewTransform);
	}
}

void UE::SceneGraphAPI::SetGlobalTransformOnComponentDirect(
	TNotNull<verse::transform_component*> TransformComp,
	const FTransform& NewTransform)
{	
#if WITH_EDITOR
	if (SceneGraphUtil::IsAuthoringEntityData(TransformComp))
	{
		// Adjusting the transform in-editor will modify the transform of this entity along with any child entities with a transform component
		// This is only required for live edit to propagate the world transform, changing the parent does not need to save anything new in the child entities!
		TransformComp->Modify();
		
		FName UEVerseGlobalTransformName = ::Verse::Names::VersePropToUEFName(TEXT("GlobalTransformInternal"));
		FProperty* TransformProperty = verse::transform_component::StaticClass()->FindPropertyByName(UEVerseGlobalTransformName);
		checkf(TransformProperty, TEXT("Expecting to have a GlobalTransform property"));

		FEditPropertyChain Chain;
		Chain.AddTail(TransformProperty);
		TransformComp->PreEditChange(Chain);
		{
			verse::FScopeSuspendAutomaticPropertyEvents Scope;
			TransformComp->SetGlobalFTransformDirect(NewTransform);
		}
		FPropertyChangedEvent Event(TransformProperty);
		FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
		TransformComp->PostEditChangeChainProperty(ChangedChainEvent);
	}
	else
#endif // WITH_EDITOR
	{
		TransformComp->SetGlobalFTransformDirect(NewTransform);
	}
}

void UE::SceneGraphAPI::SetLocalTransformOnComponent(
	TNotNull<verse::transform_component*> TransformComp, 
	const FTransform& NewLocalTransform, 
	const ETransformElements TransformedElements /*= ETransformElements::All*/,
	bool bInteractive /*= false*/)
{
#if WITH_EDITOR
	if (SceneGraphUtil::IsAuthoringEntityData(TransformComp))
	{
		verse::entity* Entity = TransformComp->GetEntity();

		FTransform LocalTransform = TransformComp->GetLocalFTransform();
		if (NewLocalTransform.Equals(LocalTransform))
		{
			return;
		}

		const EPropertyChangeType::Type ChangeType = bInteractive ? EPropertyChangeType::Interactive : EPropertyChangeType::Unspecified;

		auto EmitPreEditChange = [bInteractive, ChangeType, TransformComp](FEditPropertyChain& Chain)
		{
			UE::Editor::EditChangeInfoUtil::FScopedChangeRow ChangeRow(bInteractive ? static_cast<UObject*>(TransformComp) : nullptr);
			if (bInteractive)
			{
				UE::Editor::EditChangeInfoUtil::SetChangeType(ChangeRow, ChangeType);
			}

			TransformComp->PreEditChange(Chain);
		};

		TransformComp->Modify();

		// Descendants' saved data doesn't change (their world transforms are rebuilt from the hierarchy), but OnObjectModified listeners
		// still need to know they moved. Once per transaction is enough.
		// Skip uninitialized entities: a prefab instanced with deleted entities can still hold null children until Initialize removes them.
		if (Entity && Entity->IsInitialized())
		{
			FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [](TNotNull<verse::entity*> ChildEntity)
			{
				verse::transform_component* ChildTransformComponent = ChildEntity->GetComponentByType<verse::transform_component>();
				if (ChildTransformComponent && !(GUndo && GUndo->ContainsObject(ChildTransformComponent)))
				{
					ChildTransformComponent->Modify();
				}
				return true;
			}, /*bIncludeStartingEntity*/false);
		}

		FName UEVerseLocalTransformName = ::Verse::Names::VersePropToUEFName(TEXT("LocalTransformInternal"));
		FProperty* TransformProperty = verse::transform_component::StaticClass()->FindPropertyByName(UEVerseLocalTransformName);
		checkf(TransformProperty, TEXT("Expecting to have a LocalTransform property"));

		// Note the below code updates LocalTransform, and Transform is updated during reinitialization as part of the PostEditChange callback
		if (TransformedElements == ETransformElements::All)
		{
			FEditPropertyChain Chain;
			Chain.AddTail(TransformProperty);
			EmitPreEditChange(Chain);
			{
				verse::FScopeSuspendAutomaticPropertyEvents Scope;
				TransformComp->SetLocalFTransform(NewLocalTransform);
			}
			FPropertyChangedEvent Event(TransformProperty, ChangeType);
			FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
			TransformComp->PostEditChangeChainProperty(ChangedChainEvent);
		}
		else
		{
			if (EnumHasAnyFlags(TransformedElements, ETransformElements::Translation))
			{
				FName UEVerseTranslationName = ::Verse::Names::VersePropToUEFName(TEXT("Translation"));
				FProperty* TranslationProperty = StaticStruct<FVTransform>()->FindPropertyByName(UEVerseTranslationName);
				checkf(TranslationProperty, TEXT("Expecting to have a Translation property"));
				FEditPropertyChain Chain;
				Chain.AddTail(TransformProperty);
				Chain.AddTail(TranslationProperty);
				EmitPreEditChange(Chain);

				LocalTransform.SetTranslation(NewLocalTransform.GetTranslation());
				{
					verse::FScopeSuspendAutomaticPropertyEvents Scope;
					TransformComp->SetLocalFTransform(LocalTransform);
				}
				FPropertyChangedEvent Event(TranslationProperty, ChangeType);
				FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
				TransformComp->PostEditChangeChainProperty(ChangedChainEvent);
			}

			if (EnumHasAnyFlags(TransformedElements, ETransformElements::Rotation))
			{
				FName UEVerseRotationName = ::Verse::Names::VersePropToUEFName(TEXT("Rotation"));
				FProperty* RotationProperty = StaticStruct<FVTransform>()->FindPropertyByName(UEVerseRotationName);
				checkf(RotationProperty, TEXT("Expecting to have a Rotation property"));
				FEditPropertyChain Chain;
				Chain.AddTail(TransformProperty);
				Chain.AddTail(RotationProperty);
				EmitPreEditChange(Chain);

				LocalTransform.SetRotation(NewLocalTransform.GetRotation());
				{
					verse::FScopeSuspendAutomaticPropertyEvents Scope;
					TransformComp->SetLocalFTransform(LocalTransform);
				}
				FPropertyChangedEvent Event(RotationProperty, ChangeType);
				FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
				TransformComp->PostEditChangeChainProperty(ChangedChainEvent);
			}

			if (EnumHasAnyFlags(TransformedElements, ETransformElements::Scale))
			{
				FName UEVerseScaleName = ::Verse::Names::VersePropToUEFName(TEXT("Scale"));
				FProperty* ScaleProperty = StaticStruct<FVTransform>()->FindPropertyByName(UEVerseScaleName);
				checkf(ScaleProperty, TEXT("Expecting to have a Scale property"));
				FEditPropertyChain Chain;
				Chain.AddTail(TransformProperty);
				Chain.AddTail(ScaleProperty);
				EmitPreEditChange(Chain);

				LocalTransform.SetScale3D(NewLocalTransform.GetScale3D());
				{
					verse::FScopeSuspendAutomaticPropertyEvents Scope;
					TransformComp->SetLocalFTransform(LocalTransform);
				}
				FPropertyChangedEvent Event(ScaleProperty, ChangeType);
				FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
				TransformComp->PostEditChangeChainProperty(ChangedChainEvent);
			}
		}
	}
	else
#endif // WITH_EDITOR
	{
		TransformComp->SetLocalFTransform(NewLocalTransform);
	}
}

#if WITH_EDITOR
void UE::SceneGraphAPI::NotifyTransformEditComplete(TNotNull<verse::transform_component*> TransformComp)
{
	if (SceneGraphUtil::IsAuthoringEntityData(TransformComp))
	{
		FName UEVerseLocalTransformName = ::Verse::Names::VersePropToUEFName(TEXT("LocalTransformInternal"));
		FProperty* TransformProperty = verse::transform_component::StaticClass()->FindPropertyByName(UEVerseLocalTransformName);
		if (!ensureMsgf(TransformProperty, TEXT("Expecting to have a LocalTransform property")))
		{
			return;
		}

		FEditPropertyChain Chain;
		Chain.AddTail(TransformProperty);
		TransformComp->PreEditChange(Chain);

		FPropertyChangedEvent Event(TransformProperty);
		FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
		TransformComp->PostEditChangeChainProperty(ChangedChainEvent);

		TransformComp->MarkPackageDirty();
	}
}
#endif // WITH_EDITOR

void UE::SceneGraphAPI::SetOriginOnTransformComponent(TNotNull<verse::transform_component*> TransformComp, TInterfaceInstance<verse::origin> NewOrigin)
{
#if WITH_EDITOR
	// We should not need to do this in PIE
	if (SceneGraphUtil::IsAuthoringEntityData(TransformComp))
	{
		FProperty* OriginProperty = verse::transform_component::StaticClass()->FindPropertyByName(UE::TransformUtils::GetOriginPropertyName());
		checkf(OriginProperty , TEXT("Expecting to have a Origin property"));

		FEditPropertyChain Chain;
		Chain.AddTail(OriginProperty);
		TransformComp->PreEditChange(Chain);
		{
			verse::FScopeSuspendAutomaticPropertyEvents Scope;
			TransformComp->SetOrigin(NewOrigin);
		}
		FPropertyChangedEvent Event(OriginProperty);
		FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
		TransformComp->PostEditChangeChainProperty(ChangedChainEvent);
		return;
	}
#endif // WITH_EDITOR

	TransformComp->SetOrigin(NewOrigin);
}

const verse::transform_component* UE::SceneGraphAPI::GetRelevantTransformComponent(TNotNull<const verse::entity*> Entity)
{
	// How far to travel up a hierarchy before deciding that we made a loop somehow
	constexpr int32 HIERARCHY_TRAVERSAL_SANITY_CHECK_LIMIT = 1000;
	int32 IterationCount = 0;

	const verse::entity* CurrentEntity = Entity;
	while (CurrentEntity != nullptr)
	{
		if (const verse::transform_component* OwnerTransformComponent = CurrentEntity->GetTransformComponent())
		{
			// Make sure this component is not being removed
			if (!CurrentEntity->IsRemovingComponent() || OwnerTransformComponent->IsInitialized())
			{
				return OwnerTransformComponent;
			}
			ensureMsgf(UE::TransformUtils::bIsRemovingTransform, TEXT("Should not happen this is only for when removing a transform component on the parent."));
		}

		// Advance to next entity up the hierarchy
		CurrentEntity = CurrentEntity->GetParentNative();

		if (++IterationCount > HIERARCHY_TRAVERSAL_SANITY_CHECK_LIMIT)
		{
			ensureMsgf(false, TEXT("Exceeded depth limit when traveling up entity hierarchy. Could there be a loop?"));
			break;
		}
	}

	return nullptr;
}
