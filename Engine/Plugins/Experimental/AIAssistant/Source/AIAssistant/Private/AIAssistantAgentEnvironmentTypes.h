// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Serialization/JsonSerializable.h"
#include "Serialization/JsonSerializerMacros.h"

#include "AIAssistantToolAccessPreference.h"

namespace UE::AIAssistant
{
	// Preferences the user selected, serialized onto the environment descriptor for the
	// assistant to consume. The engine only advertises them; it enforces nothing.
	struct FUserPreferences : public FJsonSerializable
	{
		// Highest tool access mode allowed to run without asking the user first.
		// Initializes to None so a freshly parsed descriptor with no recognizable
		// toolAccessMode starts at prompt-for-everything. Parsing an unrecognized wire
		// value into an instance that already holds a mode keeps the held mode.
		//
		// Named for its wire key: the frontend and backend both call this toolAccessMode.
		EAIAssistantToolAccessPreference ToolAccessMode = EAIAssistantToolAccessPreference::None;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE_ENUM("toolAccessMode", ToolAccessMode);
		END_JSON_SERIALIZER
	};

	// What this build supports, serialized onto the environment descriptor. Set by the
	// build's own code, so a build from before a capability sends nothing for it.
	struct FAgentCapabilities : public FJsonSerializable
	{
		// The build ships the agentic assistant.
		bool bAgenticAssistant = true;
		// The host attaches its access token to the assistant service's requests.
		bool bHostAccessToken = false;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE("agenticAssistant", bAgenticAssistant);
			JSON_SERIALIZE("hostAccessToken", bHostAccessToken);
		END_JSON_SERIALIZER
	};

	// High level descriptor of the environment is interacting with.
	struct FAgentEnvironmentDescriptor : public FJsonSerializable
	{
		// Name of the current environment.
		// NOTE: This is a string so that this can be extended without
		// modifying anything in the data path from the assistant client to
		// the backend.
		// Valid values are initially "Web", "UE", "UEFN".
		FString EnvironmentName;
		// If applicable, the version of the environment. For example, given
		// a particular release version of the Unreal Engine this may allow
		// the assistant backend to reference a particular set of
		// documentation.
		FString EnvironmentVersion;
		// JSON dict of arbitrary key-value pairs for development options.
		FString DevOptionsRawJson;
		// Identifier of the user's project: the open island in UEFN mode, otherwise the host's
		// own project. Empty when there is none.
		FString ProjectId;
		// Analytics app id of the host, such as the editor's DataRouter app id. Empty when the
		// host reports no analytics context.
		FString AppId;
		// The host's analytics session id, so the assistant's usage events join the host's own.
		// Empty when the host reports no analytics context.
		FString SessionId;
		FUserPreferences UserPreferences;
		FAgentCapabilities Capabilities;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE("environmentName", EnvironmentName);
			JSON_SERIALIZE("environmentVersion", EnvironmentVersion);
			JSON_SERIALIZE_RAW_JSON_STRING("devOptions", DevOptionsRawJson);
			JSON_SERIALIZE("projectId", ProjectId);
			JSON_SERIALIZE("appId", AppId);
			JSON_SERIALIZE("sessionId", SessionId);
			JSON_SERIALIZE_OBJECT_SERIALIZABLE("userPreferences", UserPreferences);
			JSON_SERIALIZE_OBJECT_SERIALIZABLE("capabilities", Capabilities);
		END_JSON_SERIALIZER
	};

	struct FAgentEnvironmentSchema : public FJsonSerializable
	{
		// List of JSON schema objects that describe the interfaces
		// available to the web frontend in the current environment.
		// These are interactive modal tools we would expect the agent to
		// not make use of when responding. For example,
		// create a Verse file from a prior Verse code block response,
		// add to the current UEFN project and open it in VS code.
		//
		// Note: In JSON this is represented as an array of JSON schema objects,
		// but here we just store the raw JSON string.
		FString FrontendJsonSchemaRawJson;

		// List of JSON schema objects that describe the JSON schema
		// of tools available to the assistant in the current environment.
		// This is described by EDA Tool Calling Architecture
		//
		// Note: In JSON this is represented as an array of JSON schema objects,
		// but here we just store the raw JSON string.
		FString ToolsetsRawJson;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE_RAW_JSON_STRING("frontendJsonSchema", FrontendJsonSchemaRawJson);
			JSON_SERIALIZE_RAW_JSON_STRING("toolsets", ToolsetsRawJson);
		END_JSON_SERIALIZER
	};

	// Description of the agent's environment.
	struct FAgentEnvironment : public FJsonSerializable
	{
		// Very high level description of the environment.
		FAgentEnvironmentDescriptor Descriptor;
		// Schema of the environment's API.
		TOptional<FAgentEnvironmentSchema> Schema;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE_OBJECT_SERIALIZABLE("descriptor", Descriptor);
			JSON_SERIALIZE_OPTIONAL_OBJECT_SERIALIZABLE("schema", Schema);
		END_JSON_SERIALIZER
	};

	// Permanent storage ID of an agent environment
	// (e.g database generated ID)
	struct FAgentEnvironmentId : public FJsonSerializable
	{
		FString Id;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE("id", Id);
		END_JSON_SERIALIZER
	};

	// Hash of an agent environment.
	struct FAgentEnvironmentHash : public FJsonSerializable
	{
		// Name of the hash algorithm. If this is not specified, use SHA256.
		FString Algorithm;
		// Hash of the AgentEnvironment.
		FString Hash;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE("algorithm", Algorithm);
			JSON_SERIALIZE("hash", Hash);
		END_JSON_SERIALIZER
	};

	// Handle to an agent environment.
	struct FAgentEnvironmentHandle : public FJsonSerializable
	{
		// ID of the agent environment.
		FAgentEnvironmentId Id;
		// Hash of the environment.
		FAgentEnvironmentHash Hash;

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE_OBJECT_SERIALIZABLE("id", Id);
			JSON_SERIALIZE_OBJECT_SERIALIZABLE("hash", Hash);
		END_JSON_SERIALIZER
	};

	// Whether the loaded page runs the assistant.
	struct FWebApiAvailability : public FJsonSerializable
	{
		bool bValue = false;
		// The page is a bot check instead, which loads the requested page once it passes.
		bool bIsChallenge = false;

		operator bool() const { return bValue; }

		BEGIN_JSON_SERIALIZER
			JSON_SERIALIZE("value", bValue);
			JSON_SERIALIZE("isChallenge", bIsChallenge);
		END_JSON_SERIALIZER
	};
}
