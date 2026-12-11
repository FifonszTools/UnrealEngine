// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Animation/AnimSequence.h"
#include "Animation/AnimComposite.h"
#include "Asset/UAFAnimGraphAssetData.h"
#include "BindableValue/UAFNativeFunction.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "RigVMCore/RigVMRegistry.h"
#include "UAF/UAFAssetData.h"

#include "UAF/UAFAssetFactory.h"
#include "UAF/AnimNodeCore/UAFAnimNodeDescEx.h"
#include "UAF/AnimNodeCore/UAFAnimNodeDescChildEntries.h"
#include "UAF/AnimNodeCore/UAFAnimNodeFactory.h"
#include "UAF/AnimNodeCore/UAFAnimTree.h"
#include "UAF/AnimNodeCore/UAFAnimNodeUpdate.h"
#include "UAF/AnimNodes/UAFAnimNodeDescAsset.h"
#include "UAF/AnimNodes/UAFAnimNodeDescAssetNode.h"
#include "UAF/AnimNodes/UAFAnimTreeNode.h"
#include "UAF/AnimNodeCore/UAFGraphFactoryAssetAnimNodeFactory.h"
#include "UAF/AnimNodeCore/UAFSubTreeInput.h"
#include "UAF/AnimNodes/IUAFAnimNodeTimeline.h"
#include "UAF/AnimNodes/UAFOverrideAssetRequest.h"
#include "UAF/AnimNodes/UAFSequencePlayerNode.h"
#include "UAF/AnimNodes/UAFCompositePlayerNode.h"
#include "AnimNode/UAFRunAnimNodeComponent.h"
#include "Factory/SystemFactory.h"
#include "Factory/UAFSystemFactoryParams.h"

namespace UE::UAF::AnimNode
{

static const FName TimelineNativeFunctionId(TEXT("Timeline"));
static const FName IsBlendingOutNativeFunctionId(TEXT("IsBlendingOut"));
static const FName PlayRateNativeFunctionId(TEXT("PlayRate"));
static const FName ScaledDeltaTimeNativeFunctionId(TEXT("ScaledDeltaTime"));
static const FName TargetPhaseNativeFunctionId(TEXT("TargetPhase"));
static const FName TotalWeightNativeFunctionId(TEXT("TotalWeight"));

#if WITH_EDITOR
static FText GetAnimNodeNativeFunctionCategory()
{
	return NSLOCTEXT("UAFAnimNode", "AnimNodeNativeFunctionCategory", "UAF|Anim Node");
}
#endif

// Registers a function that gives what InRead reads from the anim node update running on this thread, the way the matching
// Get ... (Only Valid During Node Update) rig unit does. Outside an update, or when InRead finds nothing, the bindable uses its constant,
// as the rig unit's Valid output is false.
template<typename T>
static void RegisterUpdateContextFunction(FName InId, bool (*InRead)(const FUAFAnimGraphUpdateContext&, T&), const FText& InDisplayName,
	const FText& InTooltip)
{
	FNativeFunction Function;
	Function.Id = InId;
	Function.Invoke = [InRead](FNativeFunctionContext& InContext)
	{
		const FUAFAnimGraphUpdateContext* UpdateContext = FUAFAnimGraphUpdateContext::GetCurrentFromTLS();
		T Value{};
		if (UpdateContext == nullptr || !InRead(*UpdateContext, Value))
		{
			return false;
		}

		InContext.EmplaceResult<T>() = Value;
		return true;
	};
#if WITH_EDITOR
	Function.ReturnType = FAnimNextParamType::GetType<T>();
	Function.DisplayName = InDisplayName;
	Function.Category = GetAnimNodeNativeFunctionCategory();
	Function.Tooltip = InTooltip;
#endif
	FNativeFunctionRegistry::Register(MoveTemp(Function));
}

class FModule : public IModuleInterface
{
public:

	virtual void StartupModule() override
	{
#if WITH_EDITORONLY_DATA
		// Build the child entry cache here, on the game thread. A descriptor reaches it from the async
		// loading thread when it converts old content, and creating it there would register its reload and
		// garbage collection delegates off the game thread
		InitChildNodeEntries();
#endif

		static TPair<UClass*, FRigVMRegistry::ERegisterObjectOperation> const AllowedObjectTypes[] =
		{
			{ UUAFAnimTree::StaticClass(), FRigVMRegistry::ERegisterObjectOperation::Class }
		};

		FRigVMRegistry::Get().RegisterObjectTypes(AllowedObjectTypes);
		
		static UScriptStruct* const AllowedStructTypes[] =
		{
			FUAFAnimNodeTimelineState::StaticStruct(),
			FPhaseValue::StaticStruct(),
			FUAFOverrideAssetRequest::StaticStruct(),
			FUAFSubTreeInput::StaticStruct()
		};

		FRigVMRegistry::Get().RegisterStructTypes(AllowedStructTypes);

		// Lets a bindable read the timeline state of the node being updated, or a member of it, the way the Get Timeline State rig unit does.
		// The value only exists during an update, so outside one the bindable uses its constant.
		{
			FNativeFunction Timeline;
			Timeline.Id = TimelineNativeFunctionId;
			Timeline.Invoke = [](FNativeFunctionContext& InContext)
			{
				const FUAFAnimGraphUpdateContext* UpdateContext = FUAFAnimGraphUpdateContext::GetCurrentFromTLS();
				const FUAFAnimNode* UpdatingNode = UpdateContext != nullptr ? UpdateContext->GetCurrentActiveNode() : nullptr;
				const IUAFAnimNodeTimeline* NodeTimeline = UpdatingNode != nullptr ? UpdatingNode->FindInterface<IUAFAnimNodeTimeline>() : nullptr;
				if (NodeTimeline == nullptr)
				{
					return false;
				}

				NodeTimeline->GetTimelineState(InContext.EmplaceResult<FUAFAnimNodeTimelineState>());
				return true;
			};
#if WITH_EDITOR
			Timeline.ReturnType = FAnimNextParamType::GetType<FUAFAnimNodeTimelineState>();
			Timeline.DisplayName = NSLOCTEXT("UAFAnimNode", "TimelineNativeFunctionName", "Timeline");
			Timeline.Category = GetAnimNodeNativeFunctionCategory();
			Timeline.Tooltip = NSLOCTEXT("UAFAnimNode", "TimelineNativeFunctionTooltip",
				"The timeline state of the node being updated. Only has a value during an anim node update; the constant is used otherwise.");
#endif
			FNativeFunctionRegistry::Register(MoveTemp(Timeline));
		}

		RegisterUpdateContextFunction<bool>(IsBlendingOutNativeFunctionId,
			[](const FUAFAnimGraphUpdateContext& InContext, bool& bOutValue)
			{
				bOutValue = InContext.IsBlendingOut();
				return true;
			},
			NSLOCTEXT("UAFAnimNode", "IsBlendingOutNativeFunctionName", "Is Blending Out"),
			NSLOCTEXT("UAFAnimNode", "IsBlendingOutNativeFunctionTooltip",
				"Whether the node being updated blends out. Only has a value during an anim node update; the constant is used otherwise."));
		RegisterUpdateContextFunction<float>(PlayRateNativeFunctionId,
			[](const FUAFAnimGraphUpdateContext& InContext, float& OutValue)
			{
				OutValue = InContext.GetPlayRate();
				return true;
			},
			NSLOCTEXT("UAFAnimNode", "PlayRateNativeFunctionName", "Play Rate"),
			NSLOCTEXT("UAFAnimNode", "PlayRateNativeFunctionTooltip",
				"The product of every play rate applied above the node being updated. Only has a value during an anim node update; the constant is used otherwise."));
		RegisterUpdateContextFunction<float>(ScaledDeltaTimeNativeFunctionId,
			[](const FUAFAnimGraphUpdateContext& InContext, float& OutValue)
			{
				OutValue = InContext.GetDeltaTime();
				return true;
			},
			NSLOCTEXT("UAFAnimNode", "ScaledDeltaTimeNativeFunctionName", "Scaled Delta Time"),
			NSLOCTEXT("UAFAnimNode", "ScaledDeltaTimeNativeFunctionTooltip",
				"The delta time of the node being updated, scaled by every play rate above it. Only has a value during an anim node update; the constant is used otherwise."));
		RegisterUpdateContextFunction<float>(TargetPhaseNativeFunctionId,
			[](const FUAFAnimGraphUpdateContext& InContext, float& OutValue)
			{
				return InContext.GetTargetPhase(OutValue);
			},
			NSLOCTEXT("UAFAnimNode", "TargetPhaseNativeFunctionName", "Target Phase"),
			NSLOCTEXT("UAFAnimNode", "TargetPhaseNativeFunctionTooltip",
				"The phase, in cycles, a syncing parent sets for the node being updated to match. Only has a value during an anim node update and while a parent drives sync; the constant is used otherwise."));
		RegisterUpdateContextFunction<float>(TotalWeightNativeFunctionId,
			[](const FUAFAnimGraphUpdateContext& InContext, float& OutValue)
			{
				OutValue = InContext.GetTotalWeight();
				return true;
			},
			NSLOCTEXT("UAFAnimNode", "TotalWeightNativeFunctionName", "Total Weight"),
			NSLOCTEXT("UAFAnimNode", "TotalWeightNativeFunctionTooltip",
				"The weight the node being updated reaches the graph output with. Only has a value during an anim node update; the constant is used otherwise."));

		SequencePath = FUAFAnimNodeFactory::RegisterAsset(UAnimSequence::StaticClass(),
			[](UObject* Object, FUAFAnimGraphUpdateContext& Context)
				{
					UAnimSequence* Sequence = CastChecked<UAnimSequence>(Object);
					return MakeAnimNode<FUAFSequencePlayerNode>(Context, Sequence);
				});
		
		CompositePath = FUAFAnimNodeFactory::RegisterAsset(UAnimComposite::StaticClass(),
			[](UObject* Object, FUAFAnimGraphUpdateContext& Context)
				{
					return MakeAnimNode<FUAFCompositePlayerNode>(Context, CastChecked<UAnimComposite>(Object));
				});

		SequenceStructPath = FUAFGraphFactoryAssetAnimNodeFactory::RegisterStruct(FUAFGraphFactoryAsset_Animation::StaticStruct() ,
			[](TConstStructView<FUAFGraphFactoryAsset> Struct, FUAFAnimGraphUpdateContext& Context)
				{
					const FUAFGraphFactoryAsset_Animation& Animation = Struct.Get<FUAFGraphFactoryAsset_Animation>();
					return MakeAnimNode<FUAFSequencePlayerNode>(Context, Animation.AnimationSequence, Animation.LoopMode);
				});
		
		UAFAnimTreePath = FUAFAnimNodeFactory::RegisterAsset(UUAFAnimTree::StaticClass(),
			[](UObject* Object, FUAFAnimGraphUpdateContext& Context)
				{
					UUAFAnimTree* Asset = CastChecked<UUAFAnimTree>(Object);
					return MakeAnimNode<FUAFAnimTreeNode>(Context, Asset);
				});

		AnimNodeDescAssetPath = FUAFAnimNodeFactory::RegisterAsset(UUAFAnimNodeDescAsset::StaticClass(),
			[](UObject* Object, FUAFAnimGraphUpdateContext& Context)
				{
					const UUAFAnimNodeDescAsset* Asset = CastChecked<UUAFAnimNodeDescAsset>(Object);
					return MakeAnimNode<FUAFAnimNodeDescAssetNode>(Context, Asset);
				});

		// A system asset, not a graph one: an anim tree has no graph form, so a graph request must come back empty
		// The tree plays in an Anim Tree node, and an Anim Tree node gives the tree no input pose.
		// So only a standalone tree can play here.
		UAFAnimTreeAssetPath = FAssetDataFactory::RegisterAsset<FUAFSystemFactoryAsset_AnimNode, UUAFAnimTree>(
			TFunction<TInstancedStruct<FUAFSystemFactoryAsset_AnimNode>(const UUAFAnimTree*)>([](const UUAFAnimTree* AnimTree)
				{
					if (GetAnimTreePlayer(AnimTree->InputKind) != EUAFAnimTreePlayer::AnimTreeNode)
					{
						return TInstancedStruct<FUAFSystemFactoryAsset_AnimNode>();
					}

					TInstancedStruct<FUAFAnimNodeDesc> AnimTreeDesc;
					AnimTreeDesc.InitializeAs<FUAFAnimTreeNodeDesc>().AnimTree = const_cast<UUAFAnimTree*>(AnimTree);

					return TInstancedStruct<FUAFSystemFactoryAsset_AnimNode>::Make(FUAFAnimNodeDescEx::Make(AnimTreeDesc, {}));
				}),
			[](const FAssetData& AssetData)
				{
					return GetAnimTreePlayer(UUAFAnimTree::GetInputKind(AssetData)) == EUAFAnimTreePlayer::AnimTreeNode;
				});

		// Register a built-on-the-fly system that runs a single anim node and writes its pose to the system output
		// (used to realize modifier-stack entries as systems).
		{
			FUAFSystemFactoryParams Params;
			Params.AddComponent<FUAFRunAnimNodeComponent>();
			Params.AddPublicVariablesStruct<FUAFRunAnimNodeData>();

			FSystemFactory::RegisterAsset<FUAFSystemFactoryAsset_AnimNode>(
				MoveTemp(Params),
				[](const FUAFSystemFactoryAsset_AnimNode& AssetData, FUAFSystemFactoryParams& InOutParams)
				{
					ensure(InOutParams.AccessVariablesStruct<FUAFRunAnimNodeData>([&AssetData](FUAFRunAnimNodeData& InData)
					{
						InData.Node = AssetData.Node;
						InData.AttributeSet = AssetData.AttributeSet;
					}));
				});
		}
	}

	virtual void ShutdownModule() override
	{
		FAssetDataFactory::UnregisterAsset(UAFAnimTreeAssetPath);
		FUAFAnimNodeFactory::UnregisterAsset(AnimNodeDescAssetPath);
		FUAFAnimNodeFactory::UnregisterAsset(UAFAnimTreePath);
		FUAFAnimNodeFactory::UnregisterAsset(SequencePath);
		FUAFAnimNodeFactory::UnregisterAsset(CompositePath);
		FUAFGraphFactoryAssetAnimNodeFactory::UnregisterStruct(SequenceStructPath);
		FNativeFunctionRegistry::Unregister(TimelineNativeFunctionId);
		FNativeFunctionRegistry::Unregister(IsBlendingOutNativeFunctionId);
		FNativeFunctionRegistry::Unregister(PlayRateNativeFunctionId);
		FNativeFunctionRegistry::Unregister(ScaledDeltaTimeNativeFunctionId);
		FNativeFunctionRegistry::Unregister(TargetPhaseNativeFunctionId);
		FNativeFunctionRegistry::Unregister(TotalWeightNativeFunctionId);
	}

private:
	FTopLevelAssetPath AnimNodeDescAssetPath;
	FTopLevelAssetPath UAFAnimTreePath;
	FTopLevelAssetPath UAFAnimTreeAssetPath;
	FTopLevelAssetPath SequencePath;
	FTopLevelAssetPath CompositePath;
	FTopLevelAssetPath SequenceStructPath;
	
};

}

IMPLEMENT_MODULE(UE::UAF::AnimNode::FModule, UAFAnimNode)
