// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "IModelContextProtocolResourceProvider.h"
#include "IModelContextProtocolTool.h"
#include "ModelContextProtocolVersion.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"

class FJsonObject;

namespace UE::A2UI
{
class IA2UISurfaceProvider;

/** Answers an MCP tool call with the key's surface data; runs on the game thread, so the provider is held until then. */
A2UIEDITORMCP_API void BuildSurfaceResult(const TSharedRef<IA2UISurfaceProvider>& Provider, const FString& Key, const FString& Message, IModelContextProtocolTool::FResultCallback OnComplete, const FString& NewFieldName = FString());
}
struct FModelContextProtocolResource;
struct FModelContextProtocolResourceDescriptorList;
struct FModelContextProtocolToolRequestId;

/** a2ui_surface {surfaceId, key}: the surface data of a key, as an embedded A2UI data-model message plus a text summary. */
struct A2UIEDITORMCP_API FA2UISurfaceTool : IModelContextProtocolTool
{
	virtual FString GetName() const override;
	virtual FString GetDescription() const override;
	virtual TSharedPtr<FJsonObject> GetInputJsonSchema() const override;
	virtual TSharedPtr<FJsonObject> GetAnnotations() const override;
	virtual void RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, const FResultCallback& OnComplete) override;
	virtual void RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, UE::ModelContextProtocol::EProtocolVersion Version, const FResultCallback& OnComplete) override;
};

/** a2ui_action: a user action from a surface, run through its provider's scripts; answers with the refreshed surface data. */
struct A2UIEDITORMCP_API FA2UIActionTool : IModelContextProtocolTool
{
	virtual FString GetName() const override;
	virtual FString GetDescription() const override;
	virtual TSharedPtr<FJsonObject> GetInputJsonSchema() const override;
	virtual TSharedPtr<FJsonObject> GetAnnotations() const override;
	virtual void RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, const FResultCallback& OnComplete) override;
	virtual void RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, UE::ModelContextProtocol::EProtocolVersion Version, const FResultCallback& OnComplete) override;
};

/** a2ui_publish_surface {surfaceId, key, components, valuePaths}: replaces the layout shown for a key, or the surface's default with key "*". */
struct A2UIEDITORMCP_API FA2UIPublishSurfaceTool : IModelContextProtocolTool
{
	virtual FString GetName() const override;
	virtual FString GetDescription() const override;
	virtual TSharedPtr<FJsonObject> GetInputJsonSchema() const override;
	virtual TSharedPtr<FJsonObject> GetAnnotations() const override;
	virtual void RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, const FResultCallback& OnComplete) override;
	virtual void RunAsync(const FModelContextProtocolToolRequestId& RequestId, const TSharedPtr<FJsonObject>& Params, UE::ModelContextProtocol::EProtocolVersion Version, const FResultCallback& OnComplete) override;
};

/** a2ui_revision: the change counter every surface's data carries. */
struct A2UIEDITORMCP_API FA2UIRevisionTool : IModelContextProtocolTool
{
	virtual FString GetName() const override;
	virtual FString GetDescription() const override;
	virtual TSharedPtr<FJsonObject> GetInputJsonSchema() const override;
	virtual TSharedPtr<FJsonObject> GetAnnotations() const override;
	virtual FModelContextProtocolToolResult Run(const TSharedPtr<FJsonObject>& Params) override;
};

/** a2ui_error: a client-side A2UI error, logged in the editor. */
struct A2UIEDITORMCP_API FA2UIErrorTool : IModelContextProtocolTool
{
	virtual FString GetName() const override;
	virtual FString GetDescription() const override;
	virtual TSharedPtr<FJsonObject> GetInputJsonSchema() const override;
	virtual TSharedPtr<FJsonObject> GetAnnotations() const override;
	virtual FModelContextProtocolToolResult Run(const TSharedPtr<FJsonObject>& Params) override;
};

/** Serves every surface's layout templates (a2ui://<surfaceId>, published ones under it) and authoring guides. */
struct A2UIEDITORMCP_API FA2UIResourceProvider : IModelContextProtocolResourceProvider
{
	virtual void ListResources(FModelContextProtocolResourceDescriptorList& OutResourceDescriptors) const override;
	virtual bool CanReadResource(const FString& Uri) const override;
	virtual TValueOrError<FModelContextProtocolResource, FString> ReadResource(const FString& Uri) const override;
};
