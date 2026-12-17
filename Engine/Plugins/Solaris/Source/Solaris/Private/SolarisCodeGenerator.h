// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

#include "AutoRTFM/Defines.h"

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM

#include "ULangUEUtils.h" // so STextPosition can be used in a TMap
#include "SolarisIntrinsicMappings.h"
#include "VerseStmLibrary.h"

#include "Misc/TVariant.h"
#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/CompilerPasses/CompilerTypes.h" // for SBuildContext
#include "uLang/Semantics/Signature.h"
#include "AutoRTFM.h"

#if WITH_SOL_DISASSEMBLY
#include "Misc/OutputDeviceNull.h"
#endif

class UFunction;
class FProperty;
class FSolClassGenerator;
struct FSolarisScopeBindingData;
struct FSolarisScopeBindingDataSimple;
struct FSolarisFunctionBindingData;
struct FSolarisLatentSpawnWrapper;
namespace Verse::BPVerseInterop { enum class EDelegateOperation : uint8; struct FReflectedCallPlan; struct FReflectedOverridePlan; struct FReflectedPropertyPlan; struct FTypeConversion; }
namespace uLang { class CSemanticProgram; }
namespace uLang { struct SSignature; }
namespace uLang { struct SBuildContext; }
namespace uLang { class CFunction; }
enum class ECoroutineResult : uint64;
namespace Verse
{
	struct FUObjectGenerator;
}

/**
 * A source location mapped to the byte code offset of the code that follows it
 */
struct FTracepoint
{
	CodeSkipSizeType ByteCodeOffset;
	uLang::STextPosition TextPosition;
};

/**
 * Remember the byte code offset of each expression's source location
 */
struct FDebugMap
{
	TArray<FTracepoint> Tracepoints;
};

/// This is a light wrapper around `UStruct` that caches the last field in the 
/// the linked list repeatedly when adding new fields to said `Struct`.
struct FStructHelper
{
	FStructHelper(UStruct* InStruct);
	UStruct* Struct;
	FField::FLinkedListBuilder ListBuilder;
};

struct FFunctionHelper
{
	FFunctionHelper(UFunction* InFunction, TSet<UObject*>* InIndirectDependencies);
	UFunction* Function;
	FField::FLinkedListBuilder ListBuilder;
	// If this function is used to calculate the default value of a data field in an interface,
	// then the code must keep track of any indirect dependencies on other classes.
	TSet<UObject*>* IndirectDependencies;

	bool AreAllCachedChildLocalPropertyNamesUnique() const
	{
		return CachedUniqueChildLocalPropertyNames.Num() == NumCachedChildLocalPropertyNames;
	}

	bool IsUniqueChildLocalPropertyName(FName Name) const
	{
		return !CachedUniqueChildLocalPropertyNames.Contains(Name);
	}

	void AddCachedChildLocalPropertyName(FName Name)
	{
		// TODO: reenable this assert once ULANG_ASSERT compiles to a no-op
		//       in shipping builds. (as of this CL, this would crash the editor
		//       instead of signalling a verse ICE further down)
		//		ULANG_ASSERT(IsUniqueChildLocalPropertyName(Name));
		CachedUniqueChildLocalPropertyNames.Add(Name);
		++NumCachedChildLocalPropertyNames;
	}

private:
	TSet<FName> CachedUniqueChildLocalPropertyNames;
	int NumCachedChildLocalPropertyNames{};
};

class FOutputDeviceStdout final : public FOutputDevice
{
public:
	virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const class FName& Category) override;
};

/**
 * Generate code for given expression tree
 */
class AUTORTFM_DISABLE FCodeGenerator
{
public:
	FCodeGenerator(
		const uLang::CAstPackage&                    InPackage,
		UFunction*                                   InTargetFunction,
		UStruct*                                     InTargetContext,
		FProperty*                                   InTargetParmProperty,
		FProperty*                                   InInstancingGraphParmProperty,
		FProperty*                                   InCurrentlyInstantiatedObjectParmProperty,
		const uLang::CTypeBase*                      InSemReturnType,
		const uLang::SEffectSet                      InEffects,
		const uLang::CDefinition*                    Definition,
		const uLang::TSRef<uLang::CSemanticProgram>& InProgram,
		const SolarisIntrinsicMappings::FSemanticFunctionMap& InIntrinsicSemanticToUnrealFunctionMap, // must outlive the generator
		FSolClassGenerator&                          ClassDatabase,  // not const since code may update link dependency information
		const uLang::SBuildContext&                  InBuildContext,
		FDebugMap*                                   OutDebugMap = nullptr,
		FSolarisScopeBindingDataSimple*              InLinkTimeEvaluationBindingData = nullptr);
	~FCodeGenerator();

	// the code generator emits the VerseSTM-enabled variant and the AutoRTFM-enabled variant.
	void CodegenBeginVerseSTM();
	bool CodegenEndVerseSTM();
	void CodegenBeginAutoRTFM();
	bool CodegenEndAutoRTFM();

	bool EmitExpression(const uLang::CExpressionBase* Expression, FProperty* ResultDestination = nullptr);

	// Wrap a native data member initializer to check consistency with the C++ initializer.
	void EmitBeginNativeInitializer(FProperty* DataMemberProperty);
	void EmitEndNativeInitializer();

	// Emit assignment of the given value expression to a data member on the current EX_Self
	bool EmitDataMemberAssignment(FProperty* DataMemberProperty, const uLang::CExpressionBase* ValueExpression);

	// Emit initialization-assignment of the given value expression to a data member on a given local struct
	bool EmitStructDataMemberInitAssignment(FProperty* DataMemberProperty, FProperty* LocalStructProperty, const uLang::CExpressionBase* ValueExpression, FProperty* InitOverrideMapProperty);

	// Emit assignment of the given value expression to a data member on a given local struct
	bool EmitStructDataMemberAssignment(FProperty* DataMemberProperty, FProperty* LocalStructProperty, const uLang::CExpressionBase* ValueExpression);

	// Emits the byte code for async function (coroutine) that allocates and initializes the task class (including its update function)
	void EmitTaskInitFunction(UClass* TaskClass, bool bIsInstanceMethod);

	// Emits the body of the override UFunction the engine dispatches to for a Verse override of a reflected UFunction, which
	// has the parent's name and parameter layout and forwards to the Verse function, as its override plan describes
	// (Verse::BPVerseInterop::FReflectedOverridePlan): the parameters converted into its argument
	// (EmitReflectedOverrideArgument), then the call with the results converted back (EmitReflectedOverrideCall); for a
	// `<suspends>` override, `VerseFunction` is the task-init function and the body is `spawn{ Body(Argument) }`
	// (EmitSpawnTrampoline).
	void EmitReflectedOverride(UFunction* VerseFunction);
	// The plan's arguments among the engine's parameters of the function being generated (the parent's layout) converted
	// into a local of the Verse function's parameter type: nothing, the one input's value, or the tuple of the inputs.
	// Null on error (reported).
	FProperty* EmitReflectedOverrideArgument(const Verse::BPVerseInterop::FReflectedOverridePlan& Plan);
	void EmitReflectedOverrideCall(const Verse::BPVerseInterop::FReflectedOverridePlan& Plan, UFunction* VerseFunction);
	// Emits the body of the entry stub of a `<suspends>` RPC (FSolarisFunctionBindingData::EEntryStubKind::RpcCoroutine):
	// `spawn{ Body(Argument) }` with the stub's own `Argument` parameter (EmitSpawnTrampoline).
	void EmitRpcEntryStub(UFunction* TaskInitFunction);
	// The `bInsideSpawn` shape of EmitInvocationCoroutine with no result wanted, emitted without an invocation expression:
	// `TaskInitFunction` is called on Self with no caller task and `ArgumentProperty` as its argument, the task is run to
	// its first suspension and, if it completed, released; then a return. Shared by the two entry stubs.
	void EmitSpawnTrampoline(UFunction* TaskInitFunction, FProperty* ArgumentProperty);

	// Emits the body of a latent spawn wrapper's `Update` (FSolarisLatentSpawnWrapper): the latent call with the task's
	// inputs, awaited, with its results converted into the task's `_RetVal`.
	void EmitLatentSpawnWrapperUpdate(const FSolarisLatentSpawnWrapper& Wrapper);

	// Emits the byte code to for all blocks local to a class.
	void EmitBlockFunction(const FSolarisScopeBindingData* ClassBindingData, const uLang::CClass* SemanticClass);

	// Emits the byte code to initialize for the function that is called to initialized an instance of a class.
	void EmitInitInstanceFunction(const FSolarisScopeBindingData* ClassBindingData, const uLang::CClass* SemanticClass);

	// Emits the byte code for a function.
	void EmitFunctionBody(const uLang::CFunction* Function);

	// Finds a yet unlinked FProperty matching the specified name. Asserts if the name is to long.
	// Can not be used to find data members of interfaces.
	static FProperty* FindUnlinkedPropertyByNameCheck(UStruct* Struct, const char* VerseName);

	/// Specifies if an expression is guaranteed to terminate with a return statement
	enum class EEmitResult
	{
		HasError,
		HasReturn,
		HasNoReturn
	};

private:

	// helper functions with common prefix/suffix code for generating autortfm/versestm variants
	void CodegenPrefix();
	bool CodegenSuffix();

	/// Specifies if there must be an initialized destination property (e.g. for an array)
	enum class EDestinationRequirement
	{
		Uninitialized,    // Uninitialized is ok
		InitializedLocal, // Must be an initialized local
	};

	EDestinationRequirement DestinationRequirementForType(const uLang::CTypeBase* Type) const;
	struct FScratchBufferLayout
	{
		int32 Size = 0;
		int32 Alignment = 1;
	};
	bool TryGetScratchBufferLayout(const uLang::CTypeBase* Type, FScratchBufferLayout& OutLayout) const;

	enum class EResultDestination : PTRINT
	{
		None = 0, // Used to indicate that no result is expected
		Stack = 1, // Used to indicate that result is expected on the VM stack frame
	};

	/// Keep track of Software Transactional Memory nesting depth.
	int _StmDepth{ 0 };

	/**
	 * Helper class for emitting byte code
	 */
	class FScriptWriter
	{
	public:

		enum class LabelId : int32 { Unspecified = -1 };
		enum class ELabelAssociation : uint8 { Preceding, Succeeding }; // Specifies if a label "sticks" to the preceding or the succeeding instruction 
		using FailureLabelArrayType			= TArray<LabelId, TInlineAllocator<16>>;
		using BreakContextLabelArrayType	= TArray<LabelId, TInlineAllocator<16>>;

		FScriptWriter(const FSolClassGenerator& InClassDatabase, FDebugMap* OutDebugMap)
			: MarkedInsertOffset(0)
			, ClassDatabase(InClassDatabase)
			, DebugMap(OutDebugMap)
		{
			LayerStack.Reserve(64);
			Labels.Reserve(512);
			Jumps.Reserve(384);
			FailureSkipLabelsStack.Reserve(32);
			BreakContextEndingLabelsStack.Reserve(32);

			PushLayer();
		}

		FDebugMap* GetDebugMap() const { return DebugMap; }

		void Finalize(TArray<uint8>& OutScriptBuffer);

		FScriptWriter& operator<<(const EExprToken& Value) { return Serialize(&Value, 1); }
		FScriptWriter& operator<<(const uint8& Value) { return Serialize(&Value, sizeof(Value)); }
		FScriptWriter& operator<<(const uint16& Value) { return Serialize(&Value, sizeof(Value)); }
		FScriptWriter& operator<<(const uint32& Value) { return Serialize(&Value, sizeof(Value)); }
		FScriptWriter& operator<<(const int32& Value) { return Serialize(&Value, sizeof(Value)); }
		FScriptWriter& operator<<(const int64& Value) { return Serialize(&Value, sizeof(Value)); }
		FScriptWriter& operator<<(const float& Value) { return Serialize(&Value, sizeof(Value)); }
		FScriptWriter& operator<<(const double& Value) { return Serialize(&Value, sizeof(Value)); }
		FScriptWriter& operator<<(UObject* Value) { return Serialize(&Value, sizeof(Value)); }
		FScriptWriter& operator<<(FField* Value) { return Serialize(&Value, sizeof(Value)); }
		FScriptWriter& operator<<(const FName& Name)
		{
			FScriptName ScriptName = NameToScriptName(Name);
			return Serialize(&ScriptName, sizeof(FScriptName));
		}

		/** Create a new label relative to the current script location */
		LabelId CreateLabel(ELabelAssociation Association = ELabelAssociation::Preceding)
		{
			LabelId Label = LabelId(Labels.Num());
			Labels.Add({ CodeSkipSizeType(ScriptBuffer->Num()), Association });
			return Label;
		}

		/** Emit a placeholder jump target label relative to the current script location, and return it */
		LabelId EmitJumpTarget()
		{
			LabelId Label = CreateLabel();

			CodeSkipSizeType CodeSkipValue = CodeSkipPlaceholder;
			(*this) << CodeSkipValue;

			return Label;
		}

		/**
		 * Emit a placeholder jump target label relative to the current script location, and return it.
		 * Emits the jump target as a 64-bit integer, but assumes that the actual jump target will fit
		 * in the lower 32-bits.
		 */
		LabelId EmitJumpTarget64()
		{
			LabelId Label = CreateLabel();

			int64 CodeSkipValue = CodeSkipPlaceholder64;
			(*this) << CodeSkipValue;

			return Label;
		}

		/** 
		 * Link the target belonging to the given label relative to a different script location to the current script location 
		 * @param RelativeSkip 0 = absolute jump, otherwise this is a relative jump, and RelativeSkip is subtracted from the distance
		 */
		void CommitJump(LabelId From, int32 RelativeSkip = 0)
		{
			CommitJump(From, CreateLabel(), RelativeSkip);
		}

		/**
		 * Link the target belonging to the given label relative to a particular script location to the given script location at yet another location
		 * @param RelativeSkip 0 = absolute jump, otherwise this is a relative jump, and RelativeSkip is subtracted from the distance
		 */
		void CommitJump(LabelId From, LabelId To, int32 RelativeSkip = 0)
		{
			Jumps.Emplace(From, To, RelativeSkip);
		}

		/**
		 * Calls CommitJump for each label relative to a different script location in the specified array.
		 */
		template<typename Allocator>
		void CommitJumps(const TArray<LabelId, Allocator>& FromLabels)
		{
			for (LabelId From : FromLabels)
			{
				CommitJump(From);
			}
		}

		/** Emit jump offset to an earlier location */
		void EmitBackwardsJumpTarget(LabelId To)
		{
			LabelId From = EmitJumpTarget();
			Jumps.Emplace(From, To, 0);
		}

		/**
		 * Emit jump offset to an earlier location.
		 * Emits the jump target as a 64-bit integer, but assumes that the actual jump target will
		 * fit in the lower 32-bits.
		 */
		void EmitBackwardsJumpTarget64(LabelId To)
		{
			LabelId From = EmitJumpTarget64();
			Jumps.Emplace(From, To, 0);
		}

		/** Emits a UOBject class stand-in pointer into the byte code, and returns/generates a runtime link task to patch in a new class ref. */
		void EmitUStructImportPatchPoint(
			UFunction* Target,
			int DelayedImportAsIndex,
			UStruct* Placeholder)
		{
			ObjPatchPoints.Emplace(CreateLabel(), Target, DelayedImportAsIndex);
			(*this) << Placeholder;
		}

		/** Mark the current script location as the point where we want to later insert code
		 *  Expr represents the code immediately following this location 
		 */
		void MarkInsertLocation(const uLang::CAstNode* Expr = nullptr)
		{
			MarkedInsertOffset = ScriptBuffer->Num();
			if (DebugMap && Expr && Expr->GetMappedVstNode())
			{
				// A tracepoint emits no instruction, so the previous one may sit at this same offset. Code that Expr
				// hoists to this insert location belongs to that previous tracepoint, which therefore stays in front of
				// the hoisted code while the new one moves behind it. Only labels of the current layer share its
				// coordinates; a previous tracepoint in an enclosing layer is placed relative to this layer by PopLayer.
				if (DebugMap->Tracepoints.Num() > 0)
				{
					const int32 PreviousLabelIndex = int32(DebugMap->Tracepoints.Last().ByteCodeOffset);
					if (PreviousLabelIndex >= int32(LayerStack.Top().FirstLabel) && Labels[PreviousLabelIndex].Offset == ScriptBuffer->Num())
					{
						Labels[PreviousLabelIndex].Association = ELabelAssociation::Preceding;
					}
				}
				DebugMap->Tracepoints.Add({ CodeSkipSizeType(CreateLabel(ELabelAssociation::Succeeding)), Expr->GetMappedVstNode()->Whence().GetBegin() });
			}
		}


		// Failure context routines
		/** Push a new failure skip array onto the context stack */
		void BeginFailureContext()
		{
			FailureSkipLabelsStack.AddDefaulted();
		}

		bool IsInFailureContext() const { return FailureSkipLabelsStack.Num() > 0; }

		int32 GetFailureContextDepth() const { return FailureSkipLabelsStack.Num(); }

		/** Emit a placeholder jump target to jump to upon failure */
		bool EmitFailureContextJumpTarget()
		{
			const bool bSuccess = ULANG_ENSUREF(IsInFailureContext(), "Trying to emit a failure jump outside of a failure context!");
			if (bSuccess)
			{
				FailureSkipLabelsStack.Last().Add(EmitJumpTarget());
			}
			return bSuccess;
		}

		/** Pop latest failure skip array from the stack and return it */
		void EndFailureContext(FailureLabelArrayType& OutArray)
		{
			OutArray = MoveTemp(FailureSkipLabelsStack.Last());
			FailureSkipLabelsStack.Pop();
		}

		// Break context routines

		/** Start a new break context - push jump array onto the stack */
		void BeginBreakContext()
		{
			BreakContextEndingLabelsStack.AddDefaulted();
		}

		bool IsInBreakContext() const { return BreakContextEndingLabelsStack.Num() > 0; }

		int32 GetBreakContextDepth() const { return BreakContextEndingLabelsStack.Num(); }

		/** Emit a placeholder jump target to jump out of a break context block */
		bool EmitBreakContextJumpTarget()
		{
			const bool bSuccess = ULANG_ENSUREF(
				IsInBreakContext(), "Trying to emit a break context jump outside of a break context block!");
			if (bSuccess)
			{
				BreakContextEndingLabelsStack.Last().Add(EmitJumpTarget());
			}
			return bSuccess;
		}

		/** End latest break context - pop jump array from the stack and return it */
		void EndBreakContext(BreakContextLabelArrayType& OutArray)
		{
			OutArray = MoveTemp(BreakContextEndingLabelsStack.Last());
			BreakContextEndingLabelsStack.Pop();
		}


		/** Start a new layer */
		void PushLayer(FScriptWriter::LabelId InsertLocation = FScriptWriter::LabelId::Unspecified)
		{
			CodeSkipSizeType Offset = (InsertLocation == FScriptWriter::LabelId::Unspecified ? MarkedInsertOffset : Labels[int32(InsertLocation)].Offset);
			LayerStack.Emplace(Offset, LabelId(Labels.Num()));
			ScriptBuffer = &LayerStack.Top().Buffer;
			MarkedInsertOffset = 0;
		}

		/** Remove the top layer and merge its byte code into its parent layer */
		void PopLayer()
		{
			FLayer& TopLayer = LayerStack.Top();
			FLayer& ParentLayer = LayerStack[LayerStack.Num() - 2];

			// Remap the parent layer's labels
			for (int32 LabelIndex = int32(ParentLayer.FirstLabel); LabelIndex < int32(TopLayer.FirstLabel); ++LabelIndex)
			{
				FLabel& Label = Labels[LabelIndex];
				// NOTE: Labels located exactly at the insert location are treated according to their association
				// i.e. they remain the same if associated with the preceding code,
				// and they are shifted up if associated with the succeeding code
				if (Label.Offset > TopLayer.ParentOffset
					|| (Label.Offset == TopLayer.ParentOffset && Label.Association == ELabelAssociation::Succeeding))
				{
					Label.Offset += TopLayer.Buffer.Num();
				}
			}

			// Remap the top layer's labels
			for (int32 LabelIndex = int32(TopLayer.FirstLabel); LabelIndex < Labels.Num(); ++LabelIndex)
			{
				Labels[LabelIndex].Offset += TopLayer.ParentOffset;
			}
			
			// Move the parent layer's insert point to the end of this insertion, before we discard
			// this layer's insertion buffer.
			MarkedInsertOffset = TopLayer.ParentOffset + TopLayer.Buffer.Num();

			// Insert the byte code
			ParentLayer.Buffer.Insert(MoveTemp(TopLayer.Buffer), TopLayer.ParentOffset);

			// Restore working state back to the parent layer
			LayerStack.Pop();
			ScriptBuffer = &LayerStack.Top().Buffer;
		}

	private:

		using BufferType = TArray<uint8>;
		constexpr static const CodeSkipSizeType CodeSkipPlaceholder = -1;
		constexpr static const int64 CodeSkipPlaceholder64 = 0xffffffff;

		FScriptWriter& Serialize(const void* Data, int32 NumBytes)
		{
			int32 Offset = ScriptBuffer->AddUninitialized(NumBytes);
			FMemory::Memcpy(ScriptBuffer->GetData() + Offset, Data, NumBytes);
			return *this;
		}

		/** A layer of byte code that will be inserted into its parent layer when done */
		struct FLayer
		{
			CodeSkipSizeType  ParentOffset; // Where in its parent layer this layer goes 
			LabelId           FirstLabel;   // Index into the label array where labels for this layer begin
			TArray<uint8>     Buffer;       // The byte code buffer of this layer

			FLayer(CodeSkipSizeType InParentOffset, LabelId InFirstLabel)
				: ParentOffset(InParentOffset)
				, FirstLabel(InFirstLabel)
			{
				Buffer.Reserve(4096);
			}
		};

		/** Represents a jump in byte code */
		struct FJump
		{
			LabelId Origin; // Where the offset to the target is stored
			LabelId Target; // Where in the byte code the target is located
			int32 RelativeSkip; // 0 = absolute jump, otherwise this is a relative jump, and this value is subtracted from the distance

			FJump(LabelId InOrigin, LabelId InTarget, int32 InRelativeSkip) : Origin(InOrigin), Target(InTarget), RelativeSkip(InRelativeSkip) {}
		};

		/** Flags a point in byte code for deferred UObject patching */
		struct FObjPatchPoint
		{
			LabelId PatchPoint;				// Where the offset to patch is stored
			UFunction* PatchFunction;		// Function being patched
			int DelayedImportAsIndex;		// Index of the task used to fetch the UObject

			// Needed for some compilers
			FObjPatchPoint(LabelId InPatchPoint, UFunction* InPatchFunction, int InDelayedImportAsIndex) 
				: PatchPoint(InPatchPoint)
				, PatchFunction(InPatchFunction)
				, DelayedImportAsIndex(InDelayedImportAsIndex)
			{}
		};

		struct FLabel
		{
			CodeSkipSizeType Offset;
			ELabelAssociation Association;
		};

		/** Stack of byte code layers */
		TArray<FLayer> LayerStack;

		/** Shorthand to the current script buffer in the layer stack */
		BufferType* ScriptBuffer;

		/** Location where we will insert the next child layer */
		CodeSkipSizeType MarkedInsertOffset;

		/** Byte code offsets of labels into the buffer - their values can change as layers get pushed and popped */
		TArray<FLabel> Labels;

		/** Temporary storage for jumps, will get resolved/linked at the very end */
		TArray<FJump> Jumps;

		/** Temporary storage for UObject patch points -- will get resolved/linked at the very end */
		TArray<FObjPatchPoint> ObjPatchPoints;

		/** Keeps track of which of the code skips above are failure skips */
		TArray<FailureLabelArrayType> FailureSkipLabelsStack;

		/** Keeps track of jump location following control flow blocks for early exiting with `break` */
		TArray<BreakContextLabelArrayType> BreakContextEndingLabelsStack;

		/** Class database used to access the object generator */
		const FSolClassGenerator& ClassDatabase;

		/** If non-null, remember the byte code offsets of source locations here */
		FDebugMap* DebugMap;
	};

	/**
	 * Helper that temporarily pushes a script layer
	 * Upon destruction, the script layer will be popped and inserted into the previous layer
	 */
	class FScopedScriptLayer
	{
	public:
		FScopedScriptLayer()
			: Writer(nullptr)
		{
		}

		explicit FScopedScriptLayer(FScriptWriter& InWriter, FScriptWriter::LabelId InsertLocation = FScriptWriter::LabelId::Unspecified)
			: Writer(&InWriter)
		{
			Writer->PushLayer(InsertLocation);
		}

		FScopedScriptLayer(const FScopedScriptLayer&) = delete;

		FScopedScriptLayer(FScopedScriptLayer&& Right)
			: Writer(Right.Writer)
		{
			Right.Writer = nullptr;
		}

		FScopedScriptLayer& operator=(FScopedScriptLayer Right)
		{
			Swap(Right);
			return *this;
		}

		~FScopedScriptLayer()
		{
			if (Writer)
			{
				Writer->PopLayer();
			}
		}

		void Swap(FScopedScriptLayer& Right)
		{
			using ::Swap;
			Swap(Writer, Right.Writer);
		}

	private:
		FScriptWriter* Writer;
	};

	/**
	 * Helper to emit the context of a function call, or a variable access.
	 */
	struct FContextEmitter
	{
	public:
		FContextEmitter(FCodeGenerator& InCodeGenerator)
			: CodeGenerator(InCodeGenerator)
			, ScriptWriter(InCodeGenerator.GetScriptWriter())
			, SkipLabel(FScriptWriter::LabelId::Unspecified)
			, bInContext(false)
		{
		}

		~FContextEmitter()
		{
			CloseContext();
		}

		// Start a context referring to the object resulting from evaluating the given expression
		EEmitResult StartContext(const uLang::CExpressionBase* ContextTerm, const uLang::CSemanticProgram& InProgram)
		{
			ULANG_ASSERT(ContextTerm);

			ScriptWriter << EX_Context;

			EEmitResult Result = CodeGenerator.EmitExpression_Internal(ContextTerm, (FProperty*)EResultDestination::Stack);
			if (Result == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}

			StartContextInternal();

			return Result;
		}

		// Start a context referring to the CDO of a class
		void StartContext(UClass* Class)
		{
			ScriptWriter << EX_ClassContext;
			ScriptWriter << EX_ObjectConst;
			ScriptWriter << Class;

			StartContextInternal();
		}

		// Start an instance context using an arbitrary functor to emit the context value
		// The functor is assumed to never fail, and to have the signature: void FunctorType()
		template <typename FunctorType>
		void StartContext(FunctorType&& EmitContextFunctor)
		{
			ScriptWriter << EX_Context;
			EmitContextFunctor();

			StartContextInternal();
		}

		// End the context
		void CloseContext()
		{
			if (bInContext)
			{
				ScriptWriter.CommitJump(SkipLabel, sizeof(CodeSkipSizeType) + sizeof(FProperty*));
				bInContext = false;
			}
		}

	private:

		void StartContextInternal()
		{
			bInContext = true;

			// Set up the skip offset, which if the function call fails (access none), is the point in code that we should jump to.
			SkipLabel = ScriptWriter.EmitJumpTarget();

			//@todo:  Fix me up to support RValues
			FProperty* RValueProp = nullptr;
			ScriptWriter << RValueProp;
		}

		FCodeGenerator& CodeGenerator;
		FScriptWriter& ScriptWriter;
		FScriptWriter::LabelId SkipLabel;
		bool bInContext;
	};

	// Represents a point in code (represented within a FTaskBlock) where suspending and subsequent resuming can happen, e.g. when invoking a coroutine subtask
	struct FSuspendPoint
	{
		FScriptWriter::LabelId SuspendJumpPatchLabel; // Refers to the jump offset to patch for when the initial update call returns "suspend"

		FSuspendPoint(FScriptWriter::LabelId InSuspendJumpPatchLabel) : SuspendJumpPatchLabel(InSuspendJumpPatchLabel) {}
	};

	// `defer` expression and jump labels pair
	//
	// Used with FScope below
	struct FDeferNote : public uLang::CSharedMix
	{
		// Origin points to store address just prior to `defer` block
		TArray<FScriptWriter::LabelId, TInlineAllocator<16>> JumpLabels;


		virtual EEmitResult Process(FCodeGenerator* CodeGen) { return EEmitResult::HasNoReturn; }
	};

	struct FDeferBlockExpression : public FDeferNote
	{
		const uLang::CExprDefer* Defer;

		FDeferBlockExpression(const uLang::CExprDefer* InDefer) : Defer(InDefer) {}

		EEmitResult Process(FCodeGenerator* CodeGen) override
		{
			return CodeGen->EmitExpression_Internal(Defer->Expr(), (FProperty*)EResultDestination::None);
		}
	};

	struct FDeferEndProfileBlock : public FDeferNote
	{
		FProperty* UserTagProperty;
		FProperty* ProfileDataProperty;

		FDeferEndProfileBlock(FProperty* InTagProp, FProperty* InDataProp) : UserTagProperty(InTagProp), ProfileDataProperty(InDataProp) {}

		EEmitResult Process(FCodeGenerator* CodeGen) override
		{
			return CodeGen->EmitEndProfileBlock(UserTagProperty, ProfileDataProperty);
		}
	};

	// Tracks a given code block scope including scope id and defer blocks: 
	//
	// Used with ScopePush() and ScopePop()
	struct FScope
	{
		// id for the scope (used to ensure variables are unique etc)
		// where 0 = parameter scope, 1 = main body, 1+ = nested scopes
		uint32 ScopeId;

		int32 BreakContextDepth;
		int32 FailureContextDepth;

		// Indicates if any of the defers tracked by this scope are jumped to due to an early exit
		bool bEarlyExit = false;

		// Accumulated `defer` blocks that occur within this scope (not including nesting scopes)
		// to generate in reverse order of occurrence at close of scope.
		// Index 0 is most recently encountered `defer` and index N was first encountered in scope.
		uLang::TSPtrArray<FDeferNote> Defers;

		FScope(uint32 InScopeId, int32 InBreakContextDepth, int32 InFailureContextDepth) : ScopeId(InScopeId), BreakContextDepth(InBreakContextDepth), FailureContextDepth(InFailureContextDepth) {}

		// Get most recent defer encountered and its associated jump label.
		uLang::TSPtr<FDeferNote> GetRecent() { return Defers.Num() ? Defers.Last() : nullptr; }
	};


	// A sequence of code, with mixed immediate and async expressions (which have suspend points) with meta info for a running task
	// that wraps each top-level async expression of an async macro. Represents essentially an auto "do" block.
	struct FTaskBlock
	{
		uint32 ScopeId; // Scope this task block is in
		FScriptWriter::LabelId BeginLabel;
		TArray<FSuspendPoint, TInlineAllocator<16>> SuspendPoints; // Array of suspend points
		FObjectProperty* CoroutineTaskProperty = nullptr; // Local variable where we store the coroutine task pointer at suspend points
		FProperty* CoroutineResultProperty = nullptr;     // Local variable where we store the result of the most recent coroutine update call

		// Arms aren't tasks on the BPVM, so a `race` can only cancel the subtasks a losing arm left running in
		// nested constructs, whether a `sync` or `race` it was suspended in or a `rush` or `branch` whose arms
		// outlived it, through those constructs' task locals (FORT-1165112).
		TArray<FObjectProperty*> NestedCoroutineTaskProperties;

		FTaskBlock(uint32 InScopeId, FScriptWriter::LabelId InBeginLabel) : ScopeId(InScopeId), BeginLabel(InBeginLabel) {}
	};

	void AssertResultDestinationIsNotStack(FProperty* ResultDestination)
	{
		ULANG_ASSERTF(
			ResultDestination != reinterpret_cast<FProperty*>(EResultDestination::Stack),
			"Expected ResultDestination to be a non-stack destination.");
	}

	/** 
		* Emits a 'JumpIfNot' statement; however, since the predicate for each fallable invocation is different,
		* the user is expected to pass a callback for emitting the failure condition -- it should return false if
		* the invocation fails.
		*
		* The passed emitter callback is in the form of:
		*		FCodeGenerator::EEmitResult EmitPredicate(FProperty* ResultDestination)
		* NOTE: The `ResultDestination` param can be null, if the invocation has no return value.
		*/
	template<typename PredicateEmitter>
	EEmitResult EmitConditionalFail(const uLang::CExpressionBase* LocusExpr, PredicateEmitter EmitPredicate)
	{
		if (!bCodegenUsingAutoRTFM)
		{
			//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
			// Fail out of failure context without running any defer blocks

			// Jump to end of failure context if not successful (failed)
			ScriptWriter << EX_JumpIfNot;

			// Failure context end target - patched when we exit the failure context
			if (!ScriptWriter.EmitFailureContextJumpTarget())
			{
				AppendGlitch(LocusExpr, uLang::EDiagnostic::ErrAssembler_Internal, "Failed to emit jump target.");
				return EEmitResult::HasError;
			}
			// Test for fail
			EmitPredicate();
		}
		else
		{
			ScriptWriter << EX_AutoRtfmAbortIfNot;
			// Success test (fail if false)
			EmitPredicate();
		}
		return EEmitResult::HasNoReturn;
	}

	// Gets the script writer
	FScriptWriter& GetScriptWriter() { return ScriptWriter; }

	// Emit an expression where the result is produced in a local variable
	template<class ExpressionType>
	EEmitResult EmitExpressionToLocal(EEmitResult(FCodeGenerator::* EmitToLocal)(const ExpressionType*, FProperty*), const uLang::CExpressionBase* Expr, FProperty* ResultDestination)
	{
		// Is result destination the stack?
		if (ResultDestination == (FProperty*)EResultDestination::Stack)
		{
			// Yes, create a temp variable that is used as the result
			ResultDestination = CreateLocalTemp(VarNameExprResult, Expr->GetResultType(*Program), Expr);
			EmitLocal(ResultDestination);

			// And insert the actual code as a statement beforehand
			FScopedScriptLayer TempLayer(ScriptWriter);
			return (this->*EmitToLocal)(static_cast<const ExpressionType*>(Expr), ResultDestination);
		}

		// Otherwise just emit directly
		return (this->*EmitToLocal)(static_cast<const ExpressionType*>(Expr), ResultDestination);
	}

	// Emit an expression where the result is produced on the stack
	template<class ExpressionType>
	EEmitResult EmitExpressionToStack(
		EEmitResult(FCodeGenerator::* EmitToStack)(const ExpressionType*, EResultDestination),
		const uLang::CExpressionBase* Expr,
		FProperty* ResultDestination)
	{
		// Is result destination a local variable?
		if (ResultDestination > (FProperty*)EResultDestination::Stack)
		{
			// Yes, generate an assignment to that variable
			EmitLetLocal(ResultDestination);
			return (this->*EmitToStack)(static_cast<const ExpressionType*>(Expr), EResultDestination::Stack);
		}

		// Check if the expression result type needs to be stored in a temporary.
		const uLang::CTypeBase* ResultType = Expr->GetResultType(*Program);
		ULANG_ASSERT(ResultType);
		if (DestinationRequirementForType(ResultType) == EDestinationRequirement::InitializedLocal)
		{
			// Insert a dummy Let instruction before this expression to receive the unused result
			// This prevents a crash that would otherwise happen if the result just went into uninitialized statement buffer memory
			FProperty* TempLocal = CreateLocalTemp(VarNameExprResultDummy, ResultType, Expr);
			EEmitResult Result;
			{
				FScopedScriptLayer TempLayer(ScriptWriter);
				EmitLetLocal(TempLocal);
				Result = (this->*EmitToStack)(static_cast<const ExpressionType*>(Expr), EResultDestination::Stack);
			}

			if (ResultDestination == (FProperty*)EResultDestination::Stack)
			{
				EmitLocal(TempLocal);
			}
			return Result;
		}
		else
		{
			return (this->*EmitToStack)(
				static_cast<const ExpressionType*>(Expr),
				static_cast<EResultDestination>(reinterpret_cast<PTRINT>(ResultDestination)));
		}
	}
	
	/**
	 * USVM Bytecode emission helpers.  Takes an expression from uLang, and emits the appropriate USVM bytecode for that block
	 */
	EEmitResult EmitExpression_Internal(const uLang::CExpressionBase* Expression, FProperty* ResultDestination);
	EEmitResult EmitLogic(const uLang::CExprLogic* Expr, EResultDestination ResultDestination);
	EEmitResult EmitInteger(const uLang::CExprNumber* Expr, EResultDestination ResultDestination);
	EEmitResult EmitFloat(const uLang::CExprNumber* Expr, EResultDestination ResultDestination);
	EEmitResult EmitChar(const uLang::CExprChar* Expr, EResultDestination ResultDestination);
	void EmitStringConst(const uLang::CUTF8String&);
	EEmitResult EmitString(const uLang::CExprString* Expr, FProperty* ResultDestination);
	EEmitResult EmitString(const uLang::CUTF8String& Expr, FProperty* ResultDestination);
	EEmitResult EmitEnumerator(const uLang::CExprEnumLiteral* Expr, EResultDestination ResultDestination);
	EEmitResult EmitDataDefinition(const uLang::CExprDataDefinition* Expr, FProperty* ResultDestination);
	EEmitResult EmitIdentifierClass(const uLang::CExprIdentifierClass* Expr, EResultDestination ResultDestination);
	EEmitResult EmitIdentifierData(const uLang::CExprIdentifierData* Expr, FProperty* ResultDestination);
	void EmitModuleData(const uLang::CDataDefinition&, FProperty* Property);
	FProperty* FindPropertyForDataDef(const uLang::CDataDefinition&, const uLang::CExpressionBase* Locus);
	FProperty* MaybeFindPropertyForDataDef(const uLang::CDataDefinition&) const;
	EEmitResult EmitTupleElement(const uLang::CExprTupleElement* Expr, EResultDestination ResultDestination);
	EEmitResult EmitIdentifierFunction(const uLang::CExprIdentifierFunction* Expr, EResultDestination ResultDestination);
	EEmitResult EmitIdentifierTypeAlias(const uLang::CExprIdentifierTypeAlias*, EResultDestination);
	EEmitResult EmitIdentifierTypeVariable(const uLang::CExprIdentifierTypeVariable*, EResultDestination);
	EEmitResult EmitSelf(const uLang::CExprSelf* Expr = nullptr, EResultDestination ResultDestination = EResultDestination::Stack);
	void EmitWorldContext();
	EEmitResult EmitInvocation(const uLang::CExprInvocation* Expr, FProperty* ResultDestination);
	EEmitResult EmitShortCircuitAnd(const uLang::CExprBinaryOp* Expr, FProperty* ResultDestination);
	EEmitResult EmitShortCircuitOr(const uLang::CExprShortCircuitOr* Expr, FProperty* ResultDestination);
	EEmitResult EmitLogicalNot(const uLang::CExprLogicalNot* Expr, FProperty* ResultDestination);
	EEmitResult EmitMakeOption(const uLang::CExprMakeOption* Expr, FProperty* ResultDestination);
	EEmitResult EmitMakeArray(const uLang::CExprMakeArray* Expr, FProperty* ResultDestination);
	EEmitResult EmitMakeMap(const uLang::CExprMakeMap* Expr, FProperty* ResultDestination);
	EEmitResult EmitMakeTuple(const uLang::CExprMakeTuple* Expr, FProperty* ResultDestination);
	EEmitResult EmitMakeRange(const uLang::CExprMakeRange* Expr, FProperty* ResultDestination);
	EEmitResult EmitFallibleInvokeType(const uLang::CExprInvokeType* Expr, FProperty* ResultDestination);
	EEmitResult EmitInvokeType(const uLang::CExprInvokeType* Expr, FProperty* ResultDestination);
	EEmitResult EmitPointerToReference(const uLang::CExprPointerToReference* Expr, FProperty* ResultDestination);
	EEmitResult EmitSetOperand(const uLang::CExpressionBase* Location, bool bDeferAccessors, FProperty* ResultDestination, FProperty** OutReferenceProperty = nullptr);
	EEmitResult EmitSet(const uLang::CExprSet*, FProperty*);
	EEmitResult EmitNewPointer(const uLang::CExprNewPointer* Expr, FProperty* ResultDestination);
	EEmitResult EmitReferenceToValue(const uLang::CExprReferenceToValue* Expr, FProperty* ResultDestination);

	const uLang::CClass& GetGeneralizedClass(const uLang::CTypeBase*);

	// For Float max and min are the FloatRank of the max and min.
	EEmitResult EmitConstrainedNumericInvokeType_Internal(const uLang::CExprInvokeType* Expr, FProperty* ResultDestination, int64_t Min, int64_t Max, UFunction* CheckConstrainedType);

	const FSolarisScopeBindingData* FindBindingDataForClass(const uLang::CTypeBase*);

	void EnsureAssembleBeforeLinkTimeEvaluation(const FSolarisScopeBindingData*);

	FProperty* CreateInstancingGraphLocal();

	void EmitInstancingGraphLocal(FProperty*);

	void EmitAddPropertyToSubobjectExclusionList(FProperty* InstancingGraph, FProperty*);

	void EmitObjectHasNoFlags(FProperty*, EObjectFlags);

	void EmitGetCurrentlyInstantiatedObject();

	void EmitBeginInstantiateObjectSure(
		const FSolarisScopeBindingData* BindingData,
		FProperty* InstancingGraphProperty,
		FProperty* ObjectProperty,
		const uLang::CAstNode* Expr);

	void EmitBeginInstantiateObjectSureDynamic(
		FProperty* TargetTypeProperty,
		FProperty* InstancingGraphProperty,
		FProperty* ObjectProperty,
		const uLang::CAstNode* Expr);

	void EmitEndInstantiateObjectSure();

	void EmitBeginInstantiateObjectFallible(
		const FSolarisScopeBindingData* BindingData,
		FProperty* InstancingGraphProperty,
		FProperty* ObjectProperty,
		const uLang::CAstNode* Expr);

	EEmitResult EmitConstructorInvocationConstructor(const uLang::CExprInvocation*, FProperty* ResultDestination);

	EEmitResult EmitInvocationConstructorSure(const uLang::CExprInvocation*, FProperty* ResultDestination);

	EEmitResult EmitInvocationConstructorFallible(const uLang::CExprInvocation*, FProperty* ResultDestination);

	void EmitBlockFunctionInvocations(
		const uLang::CExpressionBase* Expr,
		const uLang::CClass* AncestorClass,
		FProperty* ObjectProperty);

	struct SClassVarAssignment
	{
		TNonNullPtr<const uLang::CDataDefinition> VarDefinition;
		FProperty* VarProp; // can be null

		TVariant<uLang::CExpressionBase*, TNonNullPtr<FProperty>> Object;

		TNonNullPtr<const uLang::CExpressionBase> ValueExpr;
		FProperty* ValueProp{};
	};

	EEmitResult EmitClassArchetypeInstantiationArguments(
		const uLang::CExprArchetypeInstantiation*,
		const FSolarisScopeBindingData*,
		FProperty* InstancingGraphProperty,
		FProperty* ObjectProperty
	);

	EEmitResult EmitClassArchetypeBlockInvocation(
		const uLang::CExprArchetypeInstantiation*,
		FProperty* ObjectProperty);

	EEmitResult EmitConstructorBlockInvocation(
		const uLang::CExpressionBase* Expr,
		FProperty* ObjectProperty);

	void EmitBlockInvocation(
		const uLang::CExpressionBase* Expr,
		const uLang::CClass* ConstructorClass,
		FProperty* ObjectProperty);

	EEmitResult EmitStructArchetypeInstantiationArguments(
		const uLang::CExprArchetypeInstantiation*,
		const FSolarisScopeBindingData*,
		FProperty* StructProperty);

	EEmitResult EmitClassConstructorArchetypeInstantiation(
		const uLang::CExprArchetypeInstantiation*,
		const FSolarisScopeBindingData*);

	EEmitResult EmitClassArchetypeInstantiationSure(
		const uLang::CExprArchetypeInstantiation* Expr,
		const uLang::CTypeBase& ClassReturnType,
		const FSolarisScopeBindingData* BindingData,
		FProperty* ResultDestination);

	EEmitResult EmitClassArchetypeInstantiationFallible(
		const uLang::CExprArchetypeInstantiation*,
		const uLang::CTypeBase&,
		const FSolarisScopeBindingData*,
		FProperty* ResultDestination);

	EEmitResult EmitStructArchetypeInstantiation(
		const uLang::CExprArchetypeInstantiation*,
		const uLang::CTypeBase&,
		const FSolarisScopeBindingData*,
		FProperty* ResultDestination);

	EEmitResult EmitArchetypeInstantiation(const uLang::CExprArchetypeInstantiation*, FProperty* ResultDestination);

	EEmitResult EmitMakeNamed(const uLang::CExprMakeNamed*, FProperty* ResultDestination);
	EEmitResult EmitReturn(const uLang::CExprReturn* Expr, FProperty* ResultDestination);
	EEmitResult EmitBreak(const uLang::CExprBreak* Expr, FProperty* ResultDestination);
	EEmitResult EmitCodeBlock(const uLang::CExprCodeBlock* Expr, FProperty* ResultDestination);
	EEmitResult EmitBeginProfileBlock(const uLang::CExprProfileBlock* Expr, FProperty* ResultDestination);
	EEmitResult EmitEndProfileBlock(FProperty* UserTagProperty, FProperty* ProfileDataProperty);
	EEmitResult EmitLet(const uLang::CExprLet& Expr, FProperty* ResultDestination);
	EEmitResult EmitIf(const uLang::CExprIf* Expr, FProperty* ResultDestination);
	EEmitResult EmitLoop(const uLang::CExprLoop* Expr, FProperty* ResultDestination);
	EEmitResult EmitSync(const uLang::CExprSync* Expr, FProperty* ResultDestination);
	EEmitResult EmitRush(const uLang::CExprRush* Expr, FProperty* ResultDestination);
	EEmitResult EmitRace(const uLang::CExprRace* Expr, FProperty* ResultDestination);
	EEmitResult EmitBranch(const uLang::CExprBranch* Expr, FProperty* ResultDestination);
	EEmitResult EmitSpawn(const uLang::CExprSpawn* Expr, FProperty* ResultDestination);
	EEmitResult NoteDefer(const uLang::CExprDefer* Expr);
	EEmitResult EmitIrAllOne(const uLang::CIrAllOne* Expr, FProperty* ResultDestination);
	EEmitResult EmitIrFor(const uLang::CIrFor* Expr, FProperty* ResultDestination);
	EEmitResult EmitIrIteratedBody(const uLang::CIrIteratedBody* Expr, FProperty* ResultDestination);
	EEmitResult EmitIrArrayAdd(const uLang::CIrArrayAdd* Expr, FProperty* ResultDestination);
	EEmitResult EmitIrMapAdd(const uLang::CIrMapAdd* Expr, FProperty* ResultDestination);
	EEmitResult EmitIrArrayUnsafeCall(const uLang::CIrArrayUnsafeCall* Expr, FProperty* ResultDestination);
	EEmitResult EmitIrConvertToDynamic(const uLang::CIrConvertToDynamic* Expr, FProperty* ResultDestination);
	EEmitResult EmitIrConvertFromDynamic(const uLang::CIrConvertFromDynamic* Expr, FProperty* ResultDestination);
	EEmitResult EmitIrDataOfDynamic(const uLang::CIrDataOfDynamic*, EResultDestination ResultDestination);

	void EmitTypeLiteral(const uLang::CTypeBase&, EResultDestination, const uLang::CAstNode* Locus);
	void EmitNonClassLiteral();
	void EmitClassLiteral(const uLang::CClass&, const uLang::CAstNode* Locus);

	EEmitResult EmitNonClassLiteral(const uLang::CExpressionBase*, EResultDestination);
	EEmitResult EmitClassDefinition(const uLang::CExprClassDefinition*, EResultDestination);

	void EmitIrStmBegin();
	void EmitIrStmRollback(bool bDecrementDepth = true);
	void EmitIrStmCommit(bool bDecrementDepth = false);
	void EmitIrStmEnd();
	void EmitIrStmEnterFrame();
	void EmitIrStmLeaveFrame();
	void EmitEnforceClientPredictsBudget();
	EEmitResult EmitAssignment(const uLang::CExprAssignment* Expr, FProperty* ResultDestination);
	/**
	 * Evaluates the right operand of `Expr` into the temporary the store moves from, and returns it; null on error. With
	 * `ResultDestination`, the Verse value is left there too. `ConvertedProperty` is set when the location is a converted
	 * reflected field, or an element of one (FConvertedWriteTarget): the temporary is of that UE type, and the value is
	 * narrowed to it, as the store moves bytes between like properties.
	 */
	FProperty* EmitAssignmentSource(const uLang::CExprAssignment* Expr, FProperty* ConvertedProperty, FProperty* ResultDestination);
	/** Emits `Set(Reference, Source)`: the store, which moves the value in `SourceProperty` into the location `ReferenceProperty` refers to (USolarisUtilLibrary::Set). */
	void EmitSetCall(FProperty* ReferenceProperty, FProperty* SourceProperty);

	/**
	 * Emits what must be evaluated of the location `LValue`, the operand of a `set` or the part of it that the next step
	 * starts from, before the right operand.
	 *
	 * The location is a reference, `OutReferenceProperty` (see FReferencePropertyValue): one reference intrinsic for the
	 * root and one per step from it. Each is a statement of its own, so that code hoisted out of a key lands after the
	 * steps before it, and each validates the containers traversed so far, as does the final use.
	 *
	 * A root that is a field of an object is a reference into the object (EmitClassFieldLValueReference), which keeps
	 * the object alive while the right operand is suspended, as it may be when the location goes through no subscript.
	 * Any other root, a local or a module var, is a reference to its location (USolarisUtilLibrary::Addressof).
	 *
	 * With `bDeferAccessors`, only struct members follow `LValue`, and if it is the root, a proxy for its field's
	 * accessors is made when the reference is dereferenced, after the right operand; otherwise the steps that follow (a
	 * subscript or a box's data) need the proxy now.
	 */
	EEmitResult EmitLValueReference(const uLang::CExpressionBase* LValue, bool bDeferAccessors, FProperty*& OutReferenceProperty);
	/** A local for a reference to the location `LValue`, the result of the intrinsic that derives it (see FReferencePropertyValue). */
	FProperty* CreateReferenceTemp(const uLang::CExpressionBase* LValue);
	/** The struct whose storage the location `Member` is in, or null when `Member` is not a struct's member. */
	const uLang::CExpressionBase* GetLValueStruct(const uLang::CExprIdentifierData& Member);
	/** Whether the location `LValue` is in a container's storage: an element, a box's data, or a struct member there. */
	bool IsLValueInContainer(const uLang::CExpressionBase& LValue);
	EEmitResult EmitSubscriptLValueReference(FProperty* ReferenceProperty, const uLang::CExprInvocation& Subscript, FProperty* ContainerReferenceProperty, FProperty* InsertKeyProperty = nullptr);
	/**
	 * Evaluates `ReferenceProperty := ` a reference to `Field` of its context object, or to a proxy for the accessors the
	 * object's class may give it, made now or, with `bDeferAccessors`, when the reference is dereferenced
	 * (RefClassField). `ObjectProperty`, if given, holds the object, evaluated beforehand.
	 */
	EEmitResult EmitClassFieldLValueReference(FProperty* ReferenceProperty, const uLang::CExprIdentifierData& Field, bool bDeferAccessors, FProperty* ObjectProperty = nullptr);
	EEmitResult EmitStructFieldLValueReference(FProperty* ReferenceProperty, const uLang::CExprIdentifierData& Member, FProperty* ContainerReferenceProperty);
	EEmitResult EmitDataOfDynamicLValueReference(FProperty* ReferenceProperty, const uLang::CIrDataOfDynamic& DataOfDynamic, FProperty* BoxReferenceProperty);
	UFunction* FindIntrinsicUnrealFunction(const uLang::CExprInvocation* Expr, const uLang::CExpressionBase* ContextExpr, const uLang::CFunction* FunctionToInvoke);

	EEmitResult EmitClassVarProxyCreate(
		const uLang::CExprIdentifierData* Expr,
		FProperty* VarProp,
		FProperty* ResultDestination,
		bool bIsWrite);
	/** Emits the object, name, and property operands shared by the class var thunks, without the terminator. */
	EEmitResult EmitClassVarOperands(const uLang::CExprIdentifierData* Expr, FProperty* VarProp);
	/** Emits a read of a class var as one `ReadClassVar` call; used where no further proxy operation follows the read. */
	EEmitResult EmitClassVarRead(const uLang::CExprIdentifierData* Expr, FProperty* VarProp, FProperty* ResultDestination);
	/** The var a `set` writes, when the write can be one `SetClassVar` call; null otherwise. */
	const uLang::CExprIdentifierData* FindFusedClassVarSetTarget(const uLang::CExprSet& SetExpr);
	/** Emits an assignment to a class var as one `SetClassVar` call. */
	EEmitResult EmitClassVarSet(const uLang::CExprAssignment* Expr, const uLang::CExprIdentifierData* Field, FProperty* ResultDestination);
	EEmitResult EmitClassVarDynamicAccess(
		const uLang::CExprIdentifierData* Expr,
		FProperty* ResultDestination,
		TFunction<EEmitResult()> Emit);
	EEmitResult EmitClassVarDynamicWrite(const SClassVarAssignment& Assignment, FProperty* ResultDestination);

	enum class EClassVarProxyCall { Getter, Setter };
	void EmitClassVarProxyCallBegin(EClassVarProxyCall Flags);
	void EmitClassVarProxyCallEnd();

	void EmitClassVarProxyConditionalFail(const uLang::CExpressionBase* Expr, FProperty* ResultDestination);

	enum class EClassVarProxyDestroy { IgnoreResult, ForwardResultToCaller };
	void EmitClassVarProxyDestroyBegin(EClassVarProxyDestroy Flags);
	void EmitClassVarProxyDestroyEnd();
	void EmitClassVarProxyDestroy(EClassVarProxyDestroy Flags, TFunction<void()>);

	/** Emits either an explicit return or an implicitly returned subexpression. */
	EEmitResult EmitImplicitOrExplicitReturn(const uLang::CExpressionBase* Value);
	/** Is this an invocation of the ref-call operator of a `weak_map` or `[t]u`? */
	bool IsMapRefCall(const uLang::CExpressionBase&) const;
	/** Is this an invocation of the call operator of a module-scoped `var` `weak_map`? */
	bool IsPersistentVarWeakMapCall(const uLang::CFunction*, const uLang::CExprInvocation*) const;
	/** Emits the function part of an invocation, i.e., only the function not it's arguments */
	EEmitResult EmitFunctionPartOfInvocation(const uLang::CExprInvocation* Expr, bool bAsync = false);
	/** Emits an invocation of a coroutine (result in local variable) */
	EEmitResult EmitInvocationCoroutine(const uLang::CExprInvocation* Expr, FProperty* ResultDestination);

	/** The state a coroutine call site shares between making its task and awaiting it (EmitInvocationCoroutine, EmitLatentReflectedInvocation). */
	struct FCoroutineCallSite
	{
		FProperty* TaskProperty = nullptr;   // Local holding the callee task while it runs.
		bool bStoreTaskInResult = false;     // `spawn` with its `task` result wanted: the task is the result.
		bool bDeferOnCancel = false;         // The caller has defers to run if it is cancelled while suspended here.
		FScriptWriter::LabelId ResumeJumpPatchLabel = FScriptWriter::LabelId::Unspecified;
		FScriptWriter::LabelId CancelJumpPatchLabel = FScriptWriter::LabelId::Unspecified;
	};
	/** Starts a call site: picks the task local (the result itself when `spawn` wants the task). */
	FCoroutineCallSite BeginCoroutineCallSite(FProperty* ResultDestination);
	/** The CallingTask, CallerResumeState and CallerCancelState arguments of a task-making call. */
	void EmitCoroutineCallerArguments(FCoroutineCallSite& CallSite);
	/**
	 * Runs the task in CallSite.TaskProperty: calls its Update, registers the suspend point, and where the
	 * completed-immediately and resumed paths join, calls EmitCopyResult (not inside `spawn`), then the cancel section,
	 * TaskComplete and the release of the task local.
	 */
	EEmitResult EmitAwaitCoroutineTask(const uLang::CExpressionBase* Locus, const FCoroutineCallSite& CallSite, TFunctionRef<EEmitResult()> EmitCopyResult);
	/**
	 * A call of a reflected Blueprint latent UFunction (Verse::LatentTask): evaluates the receiver and the converted
	 * arguments into locals, then makes the latent call task with them and awaits it (EmitLatentTaskCall). Under a
	 * `spawn` that wants the task of a call with results, the call goes through a generated wrapper coroutine instead
	 * (EmitLatentSpawnThroughWrapper), so that `Await` finds the results on the spawned task.
	 */
	EEmitResult EmitLatentReflectedInvocation(const uLang::CExprInvocation* Expr, const uLang::CExprIdentifierFunction& CalleeIdentifier, const FSolarisFunctionBindingData& CalleeBinding, FProperty* ResultDestination);
	/** A latent call whose receiver and inputs are each ready in a property: a local of the call site, or an input of a spawn wrapper's task. */
	struct FLatentCall
	{
		UFunction* Function = nullptr;
		/** Name of Function's world context parameter (None if it has none): `WorldContext` is metadata, known only at compile time. */
		FName WorldContextParameterName;
		/** The receiver of an instance method; null for a static function, or for a call on `Self`. */
		FProperty* ReceiverProperty = nullptr;
		/** Function's Verse-visible inputs, in declaration order, each with its parameter's UE type. */
		TArray<FProperty*, TInlineAllocator<8>> InputProperties;
		/** Function's results: the return value, then the outputs in declaration order. */
		TArray<FProperty*, TInlineAllocator<4>> Results;
	};
	/**
	 * Makes the latent call task from Call's properties (USolarisCoroutineLibrary::TaskMakeLatent), awaits it as any
	 * coroutine, and on completion reads its results, converted, into ResultDestination of the Verse type ResultType.
	 */
	EEmitResult EmitLatentTaskCall(const uLang::CExpressionBase* Locus, const FLatentCall& Call, FProperty* ResultDestination, const uLang::CTypeBase* ResultType);
	/**
	 * Reads Results from the latent call task in TaskProperty by name (TaskGetLatentResult), each converted to Verse,
	 * into ResultDestination: the one result itself, or the elements of the tuple ResultType in order.
	 */
	EEmitResult EmitLatentResults(UFunction* Function, TArrayView<FProperty* const> Results, FProperty* TaskProperty, FProperty* ResultDestination, const uLang::CTypeBase* ResultType);
	/**
	 * `spawn{ F(Args) }` of a reflected latent F with results: calls the task-init function of the wrapper coroutine
	 * for F (FSolarisLatentSpawnWrapper) with the evaluated receiver and inputs, in the shape of EmitInvocationCoroutine.
	 */
	EEmitResult EmitLatentSpawnThroughWrapper(const uLang::CExprInvocation* Expr, const uLang::CFunction& SemanticFunction, const FLatentCall& Call, FProperty* ResultDestination);
	/** Emits an invocation of a method */
	EEmitResult EmitInvocationFunction(const uLang::CExprInvocation* Expr, FProperty* ResultDestination);
	/** Emits a fallible primitive invocation directly via EmitConditionalFail when supported, setting bOutHandled when handled. */
	EEmitResult TryEmitFallibleAsBranch(const uLang::CExprInvocation* Expr, FProperty* ResultDestination, bool& bOutHandled);
	struct FNonProxyOptionOperand
	{
		// Bytecode order: the option property first, then its enclosing properties, ending at the storage base.
		TArray<FProperty*, TInlineAllocator<4>> Properties;
		const uLang::CDataDefinition* ModuleData = nullptr;
		const uLang::CExpressionBase* Receiver = nullptr;
		bool bInstance = false;
		bool bNeedsValidate = false;
	};
	bool ResolveNonProxyOptionOperand(const uLang::CExpressionBase& Expr, FNonProxyOptionOperand& OutOperand) const;
	EEmitResult EmitNonProxyOptionOperand(const FNonProxyOptionOperand& Operand);
	bool MayWriteStmState(const uLang::CExpressionBase* Expr);
	/** Emits an explicit/known function call for the specified Expr */
	EEmitResult EmitInvocationIntrinsic(const uLang::CExprInvocation* Expr, const uLang::CExpressionBase* ContextExpr, const uLang::CFunction* FunctionToInvoke, UFunction* KnownFunction = nullptr);
	/** Emits a sure invocation without testing for failure */
	EEmitResult EmitInvocationFunctionSure(const uLang::CExprInvocation* Expr, FProperty* ResultDestination);
	EEmitResult EmitInvocationArguments(const uLang::CExprInvocation* Expr);

	// Calls to reflected (`/Script/`-imported) UFunctions: standard UE calling convention (one expression per parameter,
	// by-reference parameters as addressable locals), invoked directly via EX_FinalFunction / EX_VirtualFunction (instance)
	// or EX_CallMath (static), no Verse function-value dispatch. The return value and the output parameters are packed
	// into the Verse result afterwards (a tuple when there are several).
	EEmitResult EmitReflectedInvocation(const uLang::CExprInvocation* Expr, const uLang::CExprIdentifierFunction& CalleeIdentifier, const FSolarisFunctionBindingData& CalleeBinding, FProperty* ResultDestination);
	/** Writes a reflected call once the receiver and the arguments are ready, invoking EmitArguments where they go: a UFunction call, or a delegate's signature on a field. */
	using FEmitCall = TFunctionRef<EEmitResult(FProperty* ContextTemp, TFunctionRef<EEmitResult()> EmitArguments)>;
	/** Lowers the call Plan describes: its parameters filled from Arguments, its results packed into the Verse result. */
	EEmitResult EmitReflectedInvocationImpl(const uLang::CExpressionBase* Locus, const uLang::CTypeBase* ResultType, const Verse::BPVerseInterop::FReflectedCallPlan& Plan, TArrayView<const uLang::CExpressionBase* const> Arguments, const uLang::CExpressionBase* ReceiverContext, FEmitCall EmitCall, FProperty* ResultDestination);
	/** A delegate's Call: a reflected call whose callee is the signature function, made with EX_CallMulticastDelegate on the delegate field. */
	EEmitResult EmitDelegateInvocation(const uLang::CExprInvocation* Expr, const uLang::CExprIdentifierData& DelegateField, FMulticastDelegateProperty* DelegateProperty, const uLang::CExpressionBase* Argument, FProperty* ResultDestination);
	/** An operation on a delegate field: Call through EmitDelegateInvocation, Bind, Unbind and UnbindAll as the matching multicast delegate opcode. */
	EEmitResult EmitDelegateOperation(const uLang::CExprInvocation* Expr, Verse::BPVerseInterop::EDelegateOperation Operation, FProperty* ResultDestination);
	/** The receiver of a delegate operation: a reflected multicast delegate field the operation is allowed on. Null, with a glitch, otherwise. */
	const uLang::CExprIdentifierData* FindDelegateField(const uLang::CExpressionBase* Receiver, Verse::BPVerseInterop::EDelegateOperation Operation, FMulticastDelegateProperty*& OutProperty);
	/** The address of a reflected property on the receiver, for the opcodes that read it through MostRecentPropertyAddress. */
	EEmitResult EmitReflectedPropertyLValue(const uLang::CExpressionBase* ContextExpr, FProperty* ContextTemp, FProperty* Property);

	// The call of a reflected UFunction, and the call on the object of a member access. A super call names the nearest
	// ancestor's UFunction itself, as Blueprint's parent-call node does.
	UFunction* FindSuperCallTarget(UFunction* DeclaredFunction);
	void EmitFunctionOpcode(UFunction* Function, bool bSuperCall);
	EEmitResult EmitReflectedCall(UFunction* Function, FProperty* ContextTemp, TFunctionRef<EEmitResult(FContextEmitter&)> StartContext, TFunctionRef<EEmitResult()> EmitArguments, bool bSuperCall);
	EEmitResult StartMemberContext(FContextEmitter& ContextEmitter, const uLang::CExpressionBase* ContextExpr, FProperty* ContextTemp);
	EEmitResult EmitReflectedMemberCall(UFunction* Function, const uLang::CExpressionBase* ContextExpr, FProperty* ContextTemp, TFunctionRef<EEmitResult()> EmitArguments);

	// Blueprint's Get and Set nodes on a reflected class member: accessors, and the replication steps around a write.
	EEmitResult EmitReflectedGetterRead(const uLang::CExprIdentifierData* Expr, const Verse::BPVerseInterop::FReflectedPropertyPlan& Plan, FProperty* ResultDestination);
	EEmitResult EmitReflectedMemberAssignment(const uLang::CExprAssignment* Expr, const uLang::CExprIdentifierData& Target, FProperty* Property, FProperty* ResultDestination);
	/** A local FScriptDelegate of the given signature. */
	FProperty* CreateDelegateTemp(UFunction* Signature);
	/** EX_BindDelegate into the local: the named method and the object it is bound on. An error for anything but a named method. */
	EEmitResult EmitBindDelegate(const uLang::CExpressionBase* Callback, FProperty* DelegateTemp);
	FProperty* CreateReflectedTemp(FProperty* UEProperty);

	// A value crossing between Verse and a UE property whose type Verse stores differently (int32, int8, uint8, float,
	// FString, FName, enums with a wide storage, and containers of those): wraps the operand that EmitVerseValue /
	// EmitUEValue emits in the conversion, or emits it unchanged when the property needs none. Used for reflected call
	// arguments, return values and fields alike. The kinds are the rows of Verse::BPVerseInterop's conversion table
	// (BPVerseInteropConversions.h). A container is copied element by element by
	// USolarisUtilLibrary::ConvertReflectedContainer; the Verse side's layout comes from the same rules that declared the
	// property (Verse::ScriptReflection::GetVerseType). The overloads taking a row lower the one a plan already chose
	// (FReflectedCallPlan, FReflectedPropertyPlan); the others look the property's row up.
	EEmitResult EmitConvertVerseToUE(FProperty* UEProperty, TFunctionRef<EEmitResult()> EmitVerseValue);
	EEmitResult EmitConvertUEToVerse(FProperty* UEProperty, TFunctionRef<EEmitResult()> EmitUEValue);
	EEmitResult EmitConvertVerseToUE(FProperty* UEProperty, const Verse::BPVerseInterop::FTypeConversion* Conversion, TFunctionRef<EEmitResult()> EmitVerseValue);
	EEmitResult EmitConvertUEToVerse(FProperty* UEProperty, const Verse::BPVerseInterop::FTypeConversion* Conversion, TFunctionRef<EEmitResult()> EmitUEValue);
	// Converter(Value): one static conversion function around the value.
	EEmitResult EmitTypeConversion(UFunction* Converter, TFunctionRef<EEmitResult()> EmitValue);
	// ConvertReflectedContainer(Source, DestinationLocal, <value>): the value evaluated inline into the source's layout,
	// the result in the enclosing destination or, as an operand, in the local.
	EEmitResult EmitConvertReflectedContainer(FProperty* SourceProperty, FProperty* DestinationLocal, TFunctionRef<EEmitResult()> EmitSource);
	/** What a `set` of a converted reflected field writes: `set Field = V`, `set Field[I] = V` or `set Field[K] = V`. Empty for any other operand. */
	struct FConvertedWriteTarget
	{
		/** The field identifier. */
		const uLang::CExprIdentifierData* Field = nullptr;
		/** The UE property the value is narrowed to: the field, its array element, or the map itself (EmitAssignment narrows key and value). */
		FProperty* Property = nullptr;
	};
	FConvertedWriteTarget FindConvertedWriteTarget(const uLang::CExpressionBase* SetOperand);

	/** True for a field of a non-Verse type that is read and written through a conversion rather than in place. */
	static bool IsConvertedReflectedField(FProperty* Property);
	/** Returns whether EmitMessageLiteral can handle the given MakeMessageLiteral invocation */
	bool CanEmitMessageLiteral(const uLang::CExprInvocation* Expr);
	/** Emits a MakeMessageLiteral invocation with literal arguments as a direct EX_FinalFunction call with an in-place argument tuple. The result destination must already have been emitted. */
	void EmitMessageLiteral(const uLang::CExprInvocation* Expr);
	EEmitResult EmitInvocationIntrinsicArguments(const uLang::CExprInvocation*, int32 NumInputParameters, FProperty** OutRemoverReferenceProperty = nullptr);
	EEmitResult EmitInvocationIntrinsicSingleArgumentTuple(const uLang::CExpressionBase*, const uLang::CTupleType*, int32 NumInputParameters);
	/** Emits the context for a function call or reference. */
	EEmitResult EmitFunctionContext(FContextEmitter& ContextEmitter, const uLang::CExpressionBase* ContextExpr, const uLang::CFunction* Function, UFunction* UEFunction);

	void EmitBindingData(const FSolarisScopeBindingData* ClassBindingData, const uLang::CAstNode* Locus);
	void EmitClassValue(const uLang::CClass&, const uLang::CAstNode* LocusExpr);

	/** Emits a single integer constant */
	void EmitInt64Constant(int64 Value);
	void EmitInt32Constant(int32 Value);

	/** Increment a local integer variable */
	void EmitIncrementLocalInteger(FProperty* CounterProperty);

	/** Creates a local variable */
	FName GenerateNumberedVarName(const FName& NameRoot);
	FProperty* CreateLocal(const uLang::CDataDefinition* DataDefinition, const uLang::CExpressionBase* LocusExpr);
	FProperty* CreateLocal(uLang::CSymbol Name, const uLang::CTypeBase* Type, const uLang::CExpressionBase* LocusExpr);
	FProperty* CreateLocal(FName Name, const uLang::CTypeBase* Type, const uLang::CExpressionBase* LocusExpr);
	FProperty* CreateLocalTemp(const FName& NameRoot, const uLang::CTypeBase* Type, const uLang::CExpressionBase* LocusExpr = nullptr);

	void AppendLocalProperty(FProperty* Property);
	void AppendProperty(FStructHelper&, FProperty*);
	void AppendProperty(FFunctionHelper&, FProperty*);

	/** Emits value of local variable */
	void EmitLocal(FProperty* Property);
	/** Emits value of property contained in local variable */
	void EmitLocal(const TArray<FProperty*>& Properties);
	/** Emits value of instance variable */
	void EmitInstanceVar(FProperty* InstanceProperty, FProperty* ContextProperty = nullptr, bool bIsLValue = false);
	/** Emits value of the member of a (local) struct */
	void EmitLocalStructMember(FField* DataMemberField, FProperty* LocalStructProperty);

	/** Emit the proper EX_Let... command for the given property. */
	void EmitLet(FField*);
	/** Emit the prefix for an expression to store the result of the expression to a local. */
	void EmitLetLocal(FProperty* LocalProperty);
	/** Emit the prefix for an expression to store the result of the expression to a member of a (local) struct. */
	void EmitLetLocal(const TArray<FProperty*>& Properties);
	/** Emit the prefix for an expression to store the result of an expression to an instance member. */
	void EmitLetInstanceVar(FProperty* InstanceProperty, FProperty* ContextProperty = nullptr);
	/** Emit the prefix for an expression to store the result of an expression to the member of a (local) struct. */
	void EmitLetLocalStructMember(FField* DataMemberField, FProperty *LocalStructProperty);

	/** Emit code to set an integer structure member to a provided value */
	void EmitSetLocalStructMember(FField* DataMemberField, FProperty* LocalStructProperty, int64 Value);

	/** Emits value of converting a I64 expression to I32 */
	void EmitConvertI32I64Begin();
	void EmitConvertI32I64End();
	/** Emits value of converting a local I64 property to I32 */
	void EmitConvertLocalI32I64(FProperty* LocalI64Property);

	/**
	 * Surround a section of bytecode that reads InstanceProperty with a call to USolarisUtilLibrary::Validate().
	 * EmitValidateBegin emits nothing and returns false for an lvalue, and for a property Validate looks at nothing in
	 * (USolarisUtilLibrary::IsCheckedByValidate). EmitValidateEnd takes what EmitValidateBegin returned.
	 */
	bool EmitValidateBegin(FProperty* InstanceProperty, bool bIsLValue);
	void EmitValidateEnd(bool bValidate);

	/** Emits a runtime type value */
	void EmitRuntimeType(const uLang::CTypeBase* Type, const uLang::CAstNode* Locus);

	/** Emit an unset option */
	void EmitOptionUnset(FProperty* OptionProperty);

	/** Emit code to make a set option from a value. */
	template<typename EmitValueThunk>
	auto EmitMakeOptionFromValue(FField* OptionProperty, EmitValueThunk EmitValue) -> decltype(::Invoke(EmitValue));

	/** Emit a check whether a local option value is set. */
	void EmitIsOptionLocalSet(FProperty* OptionProperty);

	template <typename EmitValueThunk>
	auto EmitIsOptionSet(EmitValueThunk EmitValue) -> decltype(::Invoke(EmitValue));

	/** Emit a read from the value of a local option subexpression; assumes that the option is set. */
	void EmitGetOptionLocalValue(FProperty* OptionProperty);

	/** Emit a read from the value of an option subexpression; assumes that the option is set. */
	template <typename EmitValueThunk>
	void EmitGetOptionValue(EmitValueThunk EmitValue);

	/** Emit a functional update of `OptionProperty`'s value with `ValueProperty` */
	void EmitReplaceOptionValue(FProperty* ResultProperty, FProperty* OptionProperty, FProperty* ValueProperty);

	/** Emit a check whether a reference value is valid. */
	void EmitIsReferenceValid(FProperty* ReferenceProperty);

	/** Emit a dereference of a reference property */
	void EmitDereference(FProperty* ReferenceProperty);

	/** Finds a local variable, returning `nullptr` if this is not possible.
	 * This may not be possible if the expression is not a definition or if the
	 * definition cannot be accessed with a single `FProperty` (as is the case
	 * for function arguments). */
	FProperty* FindLocalProperty(const uLang::CExpressionBase&);

	/** Emit the appropriate code to read a data definition, including accessing
	 * the value contained in an `option` in the case of a named value */
	EEmitResult EmitLocalData(const uLang::CDataDefinition&, const uLang::CExpressionBase* LocusExpr);

	/** Emit the appropriate code to read a named data definition.  Note this
	 * will not read the the value contained in an `option` in the case of a
	 * named value, but rather the `option`. */
	EEmitResult EmitLocal(const uLang::CDataDefinition&, const uLang::CExpressionBase* LocusExpr);

	/** Emit the appropriate code to read a named data definition.If none is found, then
	 * emit a no-value sentinel. This is used primarily when emitting a null value
	 * in place of an unresolvable type variable when using parametrics */
	EEmitResult EmitLocalOrNull(const uLang::CDataDefinition&, const uLang::CExpressionBase* LocusExpr);

	/** Emit the appropriate code to read the address of a data definition. Note
	 * this will not read the address of the value contained in an `option` in
	 * the case of a named value, but rather the address of the `option`. */
	EEmitResult EmitLetLocal(const uLang::CDataDefinition&, const uLang::CExpressionBase* LocusExpr);

	/** Emit the runtime logic to check if a field with a default initializer has a
	* callsite-specific override and then skip the assignment in that case.
	*/
	template <typename EmitValueThunk>
	auto EmitDataMemberDefaulInitOverrideAssignment(FProperty* DataMemberProperty, FProperty* InitOverrideMapProperty, EmitValueThunk EmitValue) -> decltype(::Invoke(EmitValue));

	/** Get the `FField` describe the structure of the argument
	 * `CDataDefinition`.  Note that this property should not be used to access
	 * the definition, but only should only be used for type-related
	 * information. */
	FField* FindLastProperty(const uLang::CDataDefinition&, const uLang::CExpressionBase* LocusExpr);

	/** Generate jumps and labels needed to early exit specified scope */
	void EmitDeferExitCalls(FScope& Scope);

	/** Start new nested scope - generally for each code block */
	void ScopePush();

	uint32 GetCurrentScopeId() const  { return ScopeCurrent ? ScopeCurrent->ScopeId : 0; };

	/** Determines if any defers have been encountered up to and including the specified scope. */
	bool IsDeferWithinScope(uint32 ScopeId) const;

	/** Generate calls for any encountered defer code up to and including the specified scope. */
	void EmitDeferExitCallsUntilScope(uint32 ScopeId);

	/** End current scope and switch to any nesting scope. Returns false if it had an error generating code. **/
	bool ScopePop();

	class FScopeGuard {
	public:
		explicit FScopeGuard(FCodeGenerator* InCodeGenerator) 
		: CodeGenerator(InCodeGenerator) {
			CodeGenerator->ScopePush();
		}
		FScopeGuard(const FScopeGuard& Other) = delete;
		FScopeGuard(FScopeGuard&& Other) = delete;
		FScopeGuard& operator=(const FScopeGuard& Other) = delete;
		FScopeGuard& operator=(FScopeGuard&& Other) = delete;

		~FScopeGuard() {
			CodeGenerator->ScopePop();
		}
	private:
		FCodeGenerator* CodeGenerator;
	};

	/** Cached functions */
	UFunction* GetFunctionIntEqual();
	UFunction* GetFunctionIntLess();
	UFunction* GetFunctionIntLessOrEqual();
	UFunction* FindComparisonPredicateFunction(
		const uLang::CExprInvocation& Expr,
		const uLang::CFunction& FunctionToInvoke,
		const uLang::CExpressionBase*& OutLeft,
		const uLang::CExpressionBase*& OutRight,
		bool& bOutTypedEquality);

	/** Coroutine handling */
	void TaskBlockPush();
	void TaskBlockPop(int32 NumBlocksToPop = 1);
	FProperty* GetCoroutineTaskProperty();
	FProperty* GetCoroutineResultProperty(const uLang::CExpressionBase* LocusExpr);
	FProperty* CreateAsyncEndCountProperty(const uLang::CExpressionBase* LocusExpr);
	FScriptWriter::LabelId EmitJumpIfResumed(FScriptWriter::LabelId BeginLabel);
	void EmitSetCoroutineResult(ECoroutineResult Result);

	/** Finds a yet unlinked FProperty matching the specified name. Creates a glitch if the name is to long. */
	FProperty* FindUnlinkedPropertyByName(const uLang::CExpressionBase* LocusExpr, UStruct* Struct, const char* Name, const char* CrcName);

	// True if the data member (or the member it overrides) belongs to a reflected UE type; such members never go through Verse accessor proxies.
	static bool IsReflectedDataMember(const FSolClassGenerator& InClassDatabase, const uLang::CDataDefinition& DataDefinition);
	FProperty* FindUnlinkedPropertyByName(const uLang::CExpressionBase* LocusExpr, UStruct* Struct, const char* Name)
	{
		return FindUnlinkedPropertyByName(LocusExpr, Struct, Name, Name);
	}

	/** Accumulate a glitch/error for this assembly pass. `Expr` is used to pinpoint where it occurred and track the glitch across the system. */
	template<typename... ResultArgsType>
	void AppendGlitch(const uLang::CExpressionBase* Expr, ResultArgsType&&... ResultArgs)
	{
		BuildContext._Diagnostics->AppendGlitch(uLang::SGlitchResult(Forward<ResultArgsType>(ResultArgs)...), uLang::SGlitchLocus(Expr));
	}

	/** If we are generating code for a coroutine (as opposed to a regular method) */
	bool IsTargetCoroutine() const { return Effects[uLang::EEffect::suspends]; }
	/** If we are generating code for a function which can fail. */
	bool CanFail() const { return Effects[uLang::EEffect::decides]; }

	struct FClassVarAccessExpressions
	{
		using TNode = const uLang::CExpressionBase*;
		struct FAccess
		{
			bool bIsWrite;
			// `set Map[Key] : false` writes through the removers, not the setters
			bool bIsRemove = false;
		};

		TMap<TNode, FAccess> MakeProxy;
		TMap<TNode, FAccess> CallProxy;
		TSet<TNode> StructMember;
	};

	static bool FindClassVarAccessExpressions(
		const uLang::CDefinition* Def,
		const uLang::CSemanticProgram* Program,
		const FSolClassGenerator& InClassDatabase,
		FClassVarAccessExpressions* Out);
	FClassVarAccessExpressions ClassVarAccessExpressions;

	FProperty* FindOrAddFPropertyForRuntimeType(const uLang::CTypeBase* Type, const uLang::CAstNode* Locus);
	TMap<uLang::CUTF8String, FProperty*> SharedRuntimeTypeProperties;

	/** Whether we are generating the AutoRTFM codegen variant or not */
	bool bCodegenUsingAutoRTFM = false;
	FScriptWriter::LabelId AutoRTFMStartLabel = FScriptWriter::LabelId::Unspecified;

	/** The signature of the method we are translating the body of */
	const uLang::CTypeBase* SemReturnType;

#if WITH_SOL_DISASSEMBLY
	TSharedRef<FOutputDeviceStdout> StdoutOutputDevice;
	TSharedRef<FOutputDeviceNull> NullOutputDevice;
#endif

	const uLang::SEffectSet Effects;

	const uLang::CAstPackage* Package{nullptr};

	/** Containing definition being generated */
	const uLang::CDefinition* Definition;

	/** The encompassing semantic element. Used for emitting generalized failure errors when closing the generator. */
	const uLang::CExpressionBase* ErrorContextExpr = nullptr;

	/** Reference to the target UFunction that we're filling out a body for with this expression tree */
	FFunctionHelper TargetFunction;

	/** Reference to the target UStruct in which local variables live - for methods this is the same as UFunction, for coroutines, this is a separate context object */
	FStructHelper TargetContext;

	/** The single parameter property */
	FProperty* TargetParmProperty;

	/** The "_Self" property on the target coroutine task, if exists, null otherwise */
	FProperty* TargetSelfProperty;

	/** `true` if and only if this function is a `<constructor>` function */
	const bool bConstructor;

	/** Parameter instancing graph property to be used by archetype
	 * instantiations.  `nullptr` means the parameter should not be used, either
	 * because the function is not a constructor function or the archetype
	 * instantiation is not the result archetype instantiation. */
	FProperty* ArchetypeInstancingGraphProperty;

	/** Parameter currently instantiating object to be used by archetype
	 * instantiations.  `nullptr` means the parameter should not be used, either
	 * because the function is not a constructor function or the archetype
	 * instantiation is not the result archetype instantiation. */
	FProperty* ArchetypeObjectProperty;

	/** Parameter instancing graph property to be used by constructor invocations. */
	FProperty* ConstructorInstancingGraphProperty = nullptr;

	/** Parameter currently instantiating object to be used by constructor invocations. */
	FProperty* ConstructorObjectProperty = nullptr;

	/** If we are processing the body of a loop */
	bool bInsideLoop;

	/** Failure contexts that are active in enclosing for */
	TArray<FScriptWriter::FailureLabelArrayType*> ForFailureContexts;

	/** Unique id for numbering AutoRTFM transaction scopes */
	int32 NextTransactionId;

	/** Keep track of transaction ids for nested for loops */
	TArray<int32> ForLoopOpenTransactionIds;

	/** Keep track of transaction id for the parent for loop iteration*/
	int32 ForLoopCurrentIteratorTransactionId;

	/** Where to jump when done with first */
	TArray<FScriptWriter::LabelId, TInlineAllocator<1>> FirstDoneEndLabels;

	/** If we are processing the body of `spawn` */
	bool bInsideSpawn{false};

	/** If true then does not nest a level of scoping in next call to EmitCodeBlock(). EmitCodeBlock() will also toggle it back to false to ensure any nested code blocks that it has are scoped. */
	bool bSkipNextCodeBlockScope;

	/** Unique id for scopes - different than scope depth. 0 = parameter scope, 1 = main body, 1+ = unique nested scopes */
	uint32         ScopeIdLast;	 // Last unique scope id created - not necessarily current id. Use GetCurrentScopeId() for current scope id. Always incrementing to ensure it is unique to a given context.
	TArray<FScope> ScopeStack;
	FScope*        ScopeCurrent;

	/** Assigns incrementing numbers to temp variable identifier names to keep them unique within a scope and to prevent shadowing - this same incrementing value is used across all temp variables (not just the same root name) */
	uint32 CurrentTempVarId; // Starts at 1

	/** Coroutine state handling */
	TArray<FTaskBlock> TaskBlockStack;
	FTaskBlock* CurrentTaskBlock;

	/** Holds a serialization helper that lets us fill out the UFunction->Script array */
	FScriptWriter ScriptWriter;

	/** The semantic program */
	uLang::TSRef<uLang::CSemanticProgram> Program;

	/** A structure tracking all the UClasses created from semantic types. */
	FSolClassGenerator& ClassDatabase;

	/** The build context - including list of errors and mapping from semantic expressions to Vst elements. */
	const uLang::SBuildContext& BuildContext;

	/**
	  * If the code being generated will be evaluated at link time, identifies the task that will evaluate it.
	  * This can be used to add dependencies on other tasks that must complete before the code runs.
	  */
	FSolarisScopeBindingDataSimple* LinkTimeEvaluationBindingData;

	/**
	 * Classes named by class literals in the code evaluated at link time.  The evaluating task depends on
	 * them only if the code instantiates a class dynamically (see `bLinkTimeDynamicInstantiation`), as
	 * the class instantiated may be any of them.
	 */
	TArray<const FSolarisScopeBindingData*> LinkTimeClassLiteralBindings;
	bool bLinkTimeDynamicInstantiation = false;

	/**
	 * Default values in interfaces are translated into functions, need to keep track of link dependencies between tasks and those functions.
	 */
	void AddLinkDependencyOnFunction(const uLang::CDefinition* Function, UObject* Object);

	/**
	 * Set up the link-ordering requirements of emitting a call to Callee from code that may be evaluated at link time.
	 */
	void SetupFunctionCallLinkDependency(const uLang::CFunction& Callee, const uLang::CExpressionBase* Locus);

	/** Cached EmitResult from the last EmitExpression() call. Used when closing the generator to verify there were no errors. */
	EEmitResult WorkingEmitResult = EEmitResult::HasNoReturn;

	/** The intrinsic semantic function to UFunction map of the program being assembled. */
	const SolarisIntrinsicMappings::FSemanticFunctionMap& IntrinsicSemanticToUnrealFunctionMap;

	/** Mapping of local and parameter data definitions to arrays of properties.
	 * Local data can be accessed using a single property.  However, parameter
	 * data requires a list of properties that should be used to access into the
	 * single argument property of the function.  This list may contain more
	 * than two properties if `CExprMakeTuple` is nested in the domain of the
	 * function, e.g. `F(X:int, (Y:int, Z:int))`. */
	TMap<const uLang::CDataDefinition*, TArray<FProperty*>> LocalProperties;

	UFunction* CachedFunctionIntEqual = nullptr;
	UFunction* CachedFunctionIntLess = nullptr;
	UFunction* CachedFunctionIntLessOrEqual = nullptr;

	const uLang::TArray<uLang::CDataDefinition*>* ParamDefinitions = nullptr;

	/** Temp variables root names */
	static const FName VarNameArchetypeResult;
	static const FName VarNameArchetypeFieldValue;
	static const FName VarNameInstancingGraph;
	static const FName VarNameArgsTuple;
	static const FName VarNameAsyncBeginCount;
	static const FName VarNameAsyncEndCount;
	static const FName VarNameAsyncResult;
	static const FName VarNameAsyncTask;
	static const FName VarNameCallee;
	static const FName VarNameLeftHandSide;
	static const FName VarNameRightHandSide;
	static const FName VarNameKey;
	static const FName VarNameValueReference;
	static const FName VarNameExprResult;
	static const FName VarNameExprResultDummy;
	static const FName VarNameExprResultStack;
	static const FName VarNameFallibleType;
	static const FName VarNameForLength;
	static const FName VarNameForIndex;
	static const FName VarNameForIterable;
	static const FName VarNameForResult;
	static const FName VarNameInvokeResultDummy;
	static const FName VarNameInvokeSureResultDummy;
	static const FName VarNameReflectedTemp;
	static const FName VarNameOverrideArgument;
	static const FName VarNameOverrideResult;
	static const FName VarNameRushResult;
	static const FName VarNameTEMP;
};

#endif
