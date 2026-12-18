// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderTraceDatabaseExport.h"
#include "Common/ProviderLock.h"
#include "HAL/FileManager.h"
#include "IRenderTraceProvider.h"
#include "Misc/DateTime.h"
#include "Misc/Paths.h"
#include "RenderTraceMaterialCacheRows.h"
#include "RenderTraceModule.h"
#include "RenderTraceObjectViewModel.h"
#include "SQLiteDatabase.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Callstack.h"
#include "TraceServices/Model/Modules.h"
#include "TraceServices/Model/Threads.h"

namespace UE
{
namespace RenderTraceInsights
{

namespace RenderTraceDatabaseExportPrivate
{

static constexpr int32 SchemaVersion = 5;

// Conventions a reader needs before querying, stored in the meta table so the database is self-describing.
static const TCHAR* SchemaNotes = TEXT(
	"Material uniform buffer history from the MaterialCache render trace channel. "
	"Times are seconds from the start of the trace. analysis_complete = 0 means the export timed out before the whole trace was analyzed: "
	"the data stops early, and objects or consumers which look alive at the end may have been released later in the trace. "
	"Addresses are the traced process's pointers stored as signed 64-bit integers; the v_* views "
	"also show them as 16-digit uppercase hex, the format used by engine logs (NULL when the address is NULL). "
	"Uniform buffers, material proxies and primitive scene infos are identified by address, and addresses are reused, so each object "
	"has one row per lifetime (address_instance_index counts the instances at an address); always join on the *_id columns. "
	"create_observed/add_observed = 0 means the object existed before tracing started, and its create_time/add_time is the first time it "
	"was seen. destroy_observed = 0 with a destroy_time means the destruction wasn't traced and was inferred when a new object was created "
	"at the same address: destroy_time is that later creation, an upper bound, not the actual destruction (the same applies to a "
	"primitive scene info's remove_time when the same address was added again without a traced removal). "
	"primitive_scene_infos has one row per scene membership interval (add to remove); recreating a primitive's "
	"render state removes its scene info and adds a new one with the same primitive_component_id. NULL means not applicable or not traced. *_name_id columns reference strings.string_id. callstack_id references "
	"callstack_frames.callstack_id. consumers pairs Nanite bin registrations and mesh draw command caches with their releases; "
	"release_event_id is NULL if the consumer still held the buffer at the end of the trace. update_id is the engine's material "
	"update ID, which correlates the game thread and render thread events of one material update. "
	"material_updates.source says what started the update (update_sources). Shader compilation updates dirty components "
	"(update_components) whose render state is recreated later. FMaterialUpdateContext updates (edits in the editor) have an end, "
	"options (EOptions flags: 0x1 ReregisterComponents, 0x2 SyncWithRenderingThread, 0x4 RecreateRenderStates, "
	"0x8 SkipRecacheStaticPermutations, 0x10 SkipUpdateStaticDrawLists) and a refresh_mode (refresh_modes) saying how the primitives "
	"were refreshed. RecreateRenderStates and ReregisterComponents tear down and recreate the render state of every registered "
	"component: update_scene_updates lists the scene updates enqueued between the update's begin and end, the first being the "
	"teardown and the last the recreation, with the render thread time each was executed. StaticDrawLists rebuilds the cached draw "
	"commands and Nanite bins of the components listed in update_static_mesh_components in place, without removing their "
	"primitives from the scene; static_meshes_queued_time is when the render thread marked them, and the next scene update removes "
	"and rebuilds their cached draw commands and Nanite bins. update_instances lists the material instances whose uniform expressions the context recached, with the render "
	"proxy whose invalidations follow. processed = 0 means the context skipped the materials because their shader platform isn't "
	"active; the render state is still recreated in that case. "
	"nanite_stale_bin_scans lists the scans of the editor's safety net (r.Nanite.MaterialBins.RefreshStaleMaterialUB), which runs at "
	"the start of a scene update after a material buffer was released: NaniteStaleBinFound events are shading bins whose pipeline "
	"references a buffer other than its proxy's current one (uniform_buffer_id is the stale buffer, current_uniform_buffer_id the "
	"proxy's), NaniteStaleBinPrimitiveMarked events are the primitives holding one, whose Nanite bins are rebuilt later in the same "
	"scene update. The NaniteBinUnregistered events of that rebuild carry the scan's stale_bin_scan_id (v_consumers."
	"released_by_stale_bin_scan_id): those consumers held a released buffer and were rescued by the safety net. A stale bin with no "
	"marked primitive is a leaked registration. The scan matches stale bin IDs across mesh passes, so a primitive can be marked for a "
	"bin of another pass; those marks have no proxy or buffer. No scans means the safety net was disabled or no material buffer was "
	"released.");

static const TCHAR* SchemaSQL = TEXT(R"SQL(
CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT);
CREATE TABLE strings(string_id INTEGER PRIMARY KEY, text TEXT NOT NULL);
CREATE TABLE threads(thread_id INTEGER PRIMARY KEY, name TEXT);
CREATE TABLE modules(module_id INTEGER PRIMARY KEY, name TEXT);
CREATE TABLE symbols(symbol_id INTEGER PRIMARY KEY, module_id INTEGER, name TEXT, file TEXT, line INTEGER, status TEXT NOT NULL);
CREATE TABLE callstack_frames(callstack_id INTEGER NOT NULL, frame_index INTEGER NOT NULL, address INTEGER NOT NULL, symbol_id INTEGER,
	PRIMARY KEY(callstack_id, frame_index)) WITHOUT ROWID;
CREATE TABLE event_types(type INTEGER PRIMARY KEY, name TEXT NOT NULL);
CREATE TABLE mesh_passes(mesh_pass INTEGER PRIMARY KEY, name TEXT NOT NULL);
CREATE TABLE feature_levels(feature_level INTEGER PRIMARY KEY, name TEXT NOT NULL);
CREATE TABLE pipeline_kinds(pipeline_kind INTEGER PRIMARY KEY, name TEXT NOT NULL);
CREATE TABLE events(
	event_id INTEGER PRIMARY KEY,
	type INTEGER NOT NULL,
	thread_id INTEGER NOT NULL,
	time REAL NOT NULL,
	proxy_id INTEGER,
	primitive_id INTEGER,
	uniform_buffer_id INTEGER,
	uniform_buffer_vs_id INTEGER,
	previous_uniform_buffer_id INTEGER,
	previous_uniform_buffer_vs_id INTEGER,
	serial_number INTEGER,
	proxy_serial_number INTEGER,
	update_id INTEGER,
	callstack_id INTEGER,
	invalidation_event_id INTEGER,
	material_address INTEGER,
	shader_map_address INTEGER,
	layout_address INTEGER,
	layout_vs_address INTEGER,
	bin_id INTEGER,
	bin_index INTEGER,
	ref_count INTEGER,
	num_commands INTEGER,
	num_static_meshes INTEGER,
	mesh_pass INTEGER,
	material_section_index INTEGER,
	pipeline_kind INTEGER,
	feature_level INTEGER,
	is_vs INTEGER,
	current_uniform_buffer_id INTEGER,
	stale_bin_scan_id INTEGER);
CREATE TABLE nanite_stale_bin_scans(
	stale_bin_scan_id INTEGER PRIMARY KEY,
	scan_id INTEGER NOT NULL,
	time REAL NOT NULL,
	thread_id INTEGER NOT NULL,
	released_serial_number INTEGER NOT NULL);
CREATE TABLE uniform_buffers(
	uniform_buffer_id INTEGER PRIMARY KEY,
	address INTEGER NOT NULL,
	address_instance_index INTEGER NOT NULL,
	create_time REAL NOT NULL,
	create_observed INTEGER NOT NULL,
	destroy_time REAL,
	destroy_observed INTEGER NOT NULL,
	owner_proxy_id INTEGER,
	assign_event_id INTEGER,
	release_event_id INTEGER);
CREATE TABLE material_proxies(
	proxy_id INTEGER PRIMARY KEY,
	address INTEGER NOT NULL,
	address_instance_index INTEGER NOT NULL,
	name_id INTEGER,
	create_time REAL NOT NULL,
	create_observed INTEGER NOT NULL,
	destroy_time REAL,
	destroy_observed INTEGER NOT NULL,
	num_recreations INTEGER NOT NULL,
	last_serial_number INTEGER);
CREATE TABLE primitive_scene_infos(
	primitive_id INTEGER PRIMARY KEY,
	address INTEGER NOT NULL,
	scene_proxy_address INTEGER,
	scene_address INTEGER,
	primitive_component_id INTEGER,
	owner_name_id INTEGER,
	resource_name_id INTEGER,
	add_time REAL NOT NULL,
	add_observed INTEGER NOT NULL,
	remove_time REAL,
	is_nanite INTEGER NOT NULL);
CREATE TABLE material_updates(
	update_id INTEGER PRIMARY KEY,
	begin_time REAL NOT NULL,
	begin_observed INTEGER NOT NULL,
	begin_thread_id INTEGER,
	callstack_id INTEGER,
	shader_maps_applied_time REAL,
	shader_maps_applied_thread_id INTEGER,
	num_applied_materials INTEGER,
	feature_level_mask INTEGER,
	source INTEGER,
	options INTEGER,
	end_time REAL,
	refresh_mode INTEGER,
	processed INTEGER,
	static_meshes_queued_time REAL,
	static_meshes_queued_thread_id INTEGER,
	num_static_mesh_primitives INTEGER);
CREATE TABLE update_sources(source INTEGER PRIMARY KEY, name TEXT NOT NULL);
CREATE TABLE refresh_modes(refresh_mode INTEGER PRIMARY KEY, name TEXT NOT NULL);
CREATE TABLE update_materials(
	update_id INTEGER NOT NULL,
	time REAL NOT NULL,
	material_address INTEGER,
	material_interface_address INTEGER,
	name_id INTEGER);
CREATE TABLE update_components(
	component_id INTEGER PRIMARY KEY,
	update_id INTEGER NOT NULL,
	time REAL NOT NULL,
	component_address INTEGER,
	component_object_address INTEGER,
	scene_proxy_address INTEGER,
	primitive_component_id INTEGER,
	name_id INTEGER);
CREATE TABLE update_component_materials(
	component_id INTEGER NOT NULL,
	material_interface_address INTEGER,
	name_id INTEGER);
CREATE TABLE update_static_mesh_components(
	component_id INTEGER PRIMARY KEY,
	update_id INTEGER NOT NULL,
	time REAL NOT NULL,
	component_address INTEGER,
	component_object_address INTEGER,
	scene_proxy_address INTEGER,
	primitive_scene_info_address INTEGER,
	primitive_component_id INTEGER,
	name_id INTEGER);
CREATE TABLE update_static_mesh_component_materials(
	component_id INTEGER NOT NULL,
	material_interface_address INTEGER,
	name_id INTEGER);
CREATE TABLE update_instances(
	update_id INTEGER NOT NULL,
	time REAL NOT NULL,
	instance_address INTEGER,
	parent_address INTEGER,
	render_proxy_address INTEGER,
	proxy_id INTEGER,
	name_id INTEGER,
	has_static_permutation_resource INTEGER NOT NULL);
CREATE TABLE update_scene_updates(
	scene_update_id INTEGER PRIMARY KEY,
	update_id INTEGER NOT NULL,
	num_scenes INTEGER NOT NULL,
	enqueue_time REAL NOT NULL,
	enqueue_thread_id INTEGER NOT NULL,
	execute_time REAL,
	execute_thread_id INTEGER);
CREATE TABLE consumers(
	consumer_id INTEGER PRIMARY KEY,
	register_event_id INTEGER NOT NULL,
	release_event_id INTEGER);
)SQL");

// Created after the data is inserted, which is faster than maintaining them during the inserts.
static const TCHAR* IndexSQL = TEXT(R"SQL(
CREATE INDEX events_type ON events(type);
CREATE INDEX events_proxy ON events(proxy_id);
CREATE INDEX events_uniform_buffer ON events(uniform_buffer_id);
CREATE INDEX events_primitive ON events(primitive_id);
CREATE INDEX events_update ON events(update_id);
CREATE INDEX events_bin ON events(bin_id);
CREATE INDEX events_stale_bin_scan ON events(stale_bin_scan_id);
CREATE INDEX uniform_buffers_address ON uniform_buffers(address);
CREATE INDEX uniform_buffers_owner ON uniform_buffers(owner_proxy_id);
CREATE INDEX material_proxies_address ON material_proxies(address);
CREATE INDEX primitive_scene_infos_address ON primitive_scene_infos(address);
CREATE INDEX primitive_scene_infos_scene_proxy ON primitive_scene_infos(scene_proxy_address);
CREATE INDEX primitive_scene_infos_component ON primitive_scene_infos(primitive_component_id);
CREATE INDEX update_materials_update ON update_materials(update_id);
CREATE INDEX update_components_update ON update_components(update_id);
CREATE INDEX update_components_scene_proxy ON update_components(scene_proxy_address);
CREATE INDEX update_components_component ON update_components(primitive_component_id);
CREATE INDEX update_component_materials_component ON update_component_materials(component_id);
CREATE INDEX update_static_mesh_components_update ON update_static_mesh_components(update_id);
CREATE INDEX update_static_mesh_components_scene_proxy ON update_static_mesh_components(scene_proxy_address);
CREATE INDEX update_static_mesh_components_primitive ON update_static_mesh_components(primitive_scene_info_address);
CREATE INDEX update_static_mesh_components_component ON update_static_mesh_components(primitive_component_id);
CREATE INDEX update_static_mesh_component_materials_component ON update_static_mesh_component_materials(component_id);
CREATE INDEX update_instances_update ON update_instances(update_id);
CREATE INDEX update_instances_proxy ON update_instances(proxy_id);
CREATE INDEX update_scene_updates_update ON update_scene_updates(update_id);
CREATE INDEX consumers_register ON consumers(register_event_id);
CREATE INDEX consumers_release ON consumers(release_event_id);
)SQL");

// Joins the common lookups, so simple questions don't need to know the schema in detail.
static const TCHAR* ViewSQL = TEXT(R"SQL(
CREATE VIEW v_events AS
	SELECT e.*, et.name AS type_name, t.name AS thread_name
	FROM events e JOIN event_types et ON et.type = e.type LEFT JOIN threads t ON t.thread_id = e.thread_id;
CREATE VIEW v_uniform_buffers AS
	SELECT b.*, CASE WHEN b.address IS NULL THEN NULL ELSE printf('%016X', b.address) END AS address_hex, p.address AS owner_proxy_address,
		CASE WHEN p.address IS NULL THEN NULL ELSE printf('%016X', p.address) END AS owner_proxy_address_hex, ps.text AS owner_proxy_name
	FROM uniform_buffers b
		LEFT JOIN material_proxies p ON p.proxy_id = b.owner_proxy_id LEFT JOIN strings ps ON ps.string_id = p.name_id;
CREATE VIEW v_material_proxies AS
	SELECT p.*, CASE WHEN p.address IS NULL THEN NULL ELSE printf('%016X', p.address) END AS address_hex, s.text AS name
	FROM material_proxies p LEFT JOIN strings s ON s.string_id = p.name_id;
CREATE VIEW v_primitive_scene_infos AS
	SELECT psi.*, CASE WHEN psi.address IS NULL THEN NULL ELSE printf('%016X', psi.address) END AS address_hex, CASE WHEN psi.scene_proxy_address IS NULL THEN NULL ELSE printf('%016X', psi.scene_proxy_address) END AS scene_proxy_address_hex,
		o.text AS owner_name, r.text AS resource_name
	FROM primitive_scene_infos psi LEFT JOIN strings o ON o.string_id = psi.owner_name_id LEFT JOIN strings r ON r.string_id = psi.resource_name_id;
CREATE VIEW v_consumers AS
	SELECT c.consumer_id, et.name AS kind, reg.primitive_id, reg.uniform_buffer_id, reg.proxy_id, reg.serial_number AS captured_serial_number,
		reg.bin_id, reg.bin_index, reg.mesh_pass, reg.time AS acquire_time, rel.time AS release_time, c.register_event_id, c.release_event_id,
		psi.primitive_component_id, CASE WHEN psi.scene_proxy_address IS NULL THEN NULL ELSE printf('%016X', psi.scene_proxy_address) END AS scene_proxy_address_hex, o.text AS owner_name,
		psi.add_time AS scene_add_time, psi.remove_time AS scene_remove_time, rel.stale_bin_scan_id AS released_by_stale_bin_scan_id
	FROM consumers c JOIN events reg ON reg.event_id = c.register_event_id JOIN event_types et ON et.type = reg.type
		LEFT JOIN events rel ON rel.event_id = c.release_event_id
		LEFT JOIN primitive_scene_infos psi ON psi.primitive_id = reg.primitive_id LEFT JOIN strings o ON o.string_id = psi.owner_name_id;
CREATE VIEW v_update_components AS
	SELECT uc.*, CASE WHEN uc.scene_proxy_address IS NULL THEN NULL ELSE printf('%016X', uc.scene_proxy_address) END AS scene_proxy_address_hex, s.text AS name
	FROM update_components uc LEFT JOIN strings s ON s.string_id = uc.name_id;
CREATE VIEW v_material_updates AS
	SELECT u.*, us.name AS source_name, rm.name AS refresh_mode_name
	FROM material_updates u LEFT JOIN update_sources us ON us.source = u.source LEFT JOIN refresh_modes rm ON rm.refresh_mode = u.refresh_mode;
CREATE VIEW v_update_static_mesh_components AS
	SELECT uc.*, CASE WHEN uc.scene_proxy_address IS NULL THEN NULL ELSE printf('%016X', uc.scene_proxy_address) END AS scene_proxy_address_hex,
		CASE WHEN uc.primitive_scene_info_address IS NULL THEN NULL ELSE printf('%016X', uc.primitive_scene_info_address) END AS primitive_scene_info_address_hex, s.text AS name
	FROM update_static_mesh_components uc LEFT JOIN strings s ON s.string_id = uc.name_id;
CREATE VIEW v_update_instances AS
	SELECT ui.*, CASE WHEN ui.instance_address IS NULL THEN NULL ELSE printf('%016X', ui.instance_address) END AS instance_address_hex, CASE WHEN ui.render_proxy_address IS NULL THEN NULL ELSE printf('%016X', ui.render_proxy_address) END AS render_proxy_address_hex,
		s.text AS name
	FROM update_instances ui LEFT JOIN strings s ON s.string_id = ui.name_id;
CREATE VIEW v_stale_bins AS
	SELECT e.event_id, e.stale_bin_scan_id, e.time, e.mesh_pass, e.bin_id, e.bin_index, e.ref_count, e.serial_number AS captured_serial_number,
		e.proxy_id, ps.text AS proxy_name, e.uniform_buffer_id AS stale_uniform_buffer_id, CASE WHEN b.address IS NULL THEN NULL ELSE printf('%016X', b.address) END AS stale_uniform_buffer_address_hex,
		e.current_uniform_buffer_id, CASE WHEN cb.address IS NULL THEN NULL ELSE printf('%016X', cb.address) END AS current_uniform_buffer_address_hex,
		(SELECT COUNT(*) FROM events m JOIN event_types mt ON mt.type = m.type AND mt.name = 'NaniteStaleBinPrimitiveMarked'
			WHERE m.stale_bin_scan_id = e.stale_bin_scan_id AND m.bin_id = e.bin_id AND m.mesh_pass = e.mesh_pass) AS num_marked_primitives
	FROM events e JOIN event_types et ON et.type = e.type AND et.name = 'NaniteStaleBinFound'
		LEFT JOIN material_proxies p ON p.proxy_id = e.proxy_id LEFT JOIN strings ps ON ps.string_id = p.name_id
		LEFT JOIN uniform_buffers b ON b.uniform_buffer_id = e.uniform_buffer_id LEFT JOIN uniform_buffers cb ON cb.uniform_buffer_id = e.current_uniform_buffer_id;
CREATE VIEW v_stale_bin_marks AS
	SELECT e.event_id, e.stale_bin_scan_id, e.time, e.mesh_pass, e.bin_id, e.primitive_id, e.proxy_id, e.uniform_buffer_id AS stale_uniform_buffer_id,
		psi.primitive_component_id, CASE WHEN psi.address IS NULL THEN NULL ELSE printf('%016X', psi.address) END AS scene_info_address_hex, CASE WHEN psi.scene_proxy_address IS NULL THEN NULL ELSE printf('%016X', psi.scene_proxy_address) END AS scene_proxy_address_hex,
		o.text AS owner_name
	FROM events e JOIN event_types et ON et.type = e.type AND et.name = 'NaniteStaleBinPrimitiveMarked'
		LEFT JOIN primitive_scene_infos psi ON psi.primitive_id = e.primitive_id LEFT JOIN strings o ON o.string_id = psi.owner_name_id;
CREATE VIEW v_callstacks AS
	SELECT f.callstack_id, f.frame_index, CASE WHEN f.address IS NULL THEN NULL ELSE printf('%016X', f.address) END AS address_hex, m.name AS module, s.name AS symbol, s.file, s.line, s.status
	FROM callstack_frames f LEFT JOIN symbols s ON s.symbol_id = f.symbol_id LEFT JOIN modules m ON m.module_id = s.module_id;
)SQL");

// Binds the values of one row in column order, then inserts it. Sentinel values become NULL.
class FRowInserter
{
public:
	explicit FRowInserter(FSQLitePreparedStatement& InStatement)
		: Statement(InStatement)
	{}

	FRowInserter& Int(int64 Value)
	{
		bSucceeded &= Statement.SetBindingValueByIndex(BindingIndex++, Value);
		return *this;
	}

	FRowInserter& Real(double Value)
	{
		bSucceeded &= Statement.SetBindingValueByIndex(BindingIndex++, Value);
		return *this;
	}

	FRowInserter& Text(const TCHAR* Value)
	{
		bSucceeded &= Value ? Statement.SetBindingValueByIndex(BindingIndex++, Value) : Statement.SetBindingValueByIndex(BindingIndex++);
		return *this;
	}

	FRowInserter& Null()
	{
		bSucceeded &= Statement.SetBindingValueByIndex(BindingIndex++);
		return *this;
	}

	FRowInserter& IntIf(bool bCondition, int64 Value)
	{
		return bCondition ? Int(Value) : Null();
	}

	FRowInserter& RealIf(bool bCondition, double Value)
	{
		return bCondition ? Real(Value) : Null();
	}

	// Instance and event IDs.
	FRowInserter& ID(uint32 Value)
	{
		return IntIf(Value != INVALID_EVENT_ID, Value);
	}

	// Addresses, string IDs, callstack IDs and update IDs, for which 0 means none.
	FRowInserter& NonZero(uint64 Value)
	{
		return IntIf(Value != 0, static_cast<int64>(Value));
	}

	FRowInserter& Serial(int32 Value)
	{
		return IntIf(Value != INDEX_NONE, Value);
	}

	bool Insert()
	{
		const bool bInserted = bSucceeded && Statement.Execute();
		Statement.Reset();
		Statement.ClearBindings();
		BindingIndex = 1;
		bSucceeded = true;
		return bInserted;
	}

private:
	FSQLitePreparedStatement& Statement;
	int32 BindingIndex = 1;
	bool bSucceeded = true;
};

class FDatabaseWriter
{
public:
	FDatabaseWriter(const IRenderTraceProvider& InProvider, const TraceServices::IAnalysisSession& InSession)
		: Provider(InProvider)
		, Session(InSession)
	{}

	bool Write(const FString& Filename, bool bSymbolsResolved, FString& OutError);

private:
	// Runs semicolon-separated statements. FSQLiteDatabase::Execute only runs the first statement of a string.
	bool ExecuteScript(const TCHAR* SQL);
	bool Prepare(FSQLitePreparedStatement& OutStatement, const TCHAR* SQL);
	bool Fail(const FString& What);

	bool WriteMeta(bool bSymbolsResolved);
	bool WriteStrings();
	bool WriteThreads();
	bool WriteEnums();
	bool WriteEvents();
	bool WriteUniformBuffers();
	bool WriteMaterialProxies();
	bool WritePrimitiveSceneInfos();
	bool WriteMaterialUpdates();
	bool WriteConsumers();
	bool WriteNaniteStaleBinScans();
	bool WriteCallstacks();

	const IRenderTraceProvider& Provider;
	const TraceServices::IAnalysisSession& Session;
	FSQLiteDatabase Database;
	FString Error;

	// Filled while writing the events and updates, for the tables which only list the values actually used.
	TSet<uint32> CallstackIDs;
	TSet<uint8> MeshPasses;
	TSet<uint8> FeatureLevels;
};

bool FDatabaseWriter::Fail(const FString& What)
{
	Error = FString::Printf(TEXT("%s: %s"), *What, *Database.GetLastError());
	return false;
}

bool FDatabaseWriter::ExecuteScript(const TCHAR* SQL)
{
	// None of the scripts have semicolons inside literals, so splitting on them is enough.
	TArray<FString> Statements;
	FString(SQL).ParseIntoArray(Statements, TEXT(";"));
	for (const FString& Statement : Statements)
	{
		const FString TrimmedStatement = Statement.TrimStartAndEnd();
		if (!TrimmedStatement.IsEmpty() && !Database.Execute(*TrimmedStatement))
		{
			return Fail(FString::Printf(TEXT("failed to execute \"%s\""), *TrimmedStatement));
		}
	}
	return true;
}

bool FDatabaseWriter::Prepare(FSQLitePreparedStatement& OutStatement, const TCHAR* SQL)
{
	OutStatement = Database.PrepareStatement(SQL, ESQLitePreparedStatementFlags::Persistent);
	return OutStatement.IsValid() || Fail(FString::Printf(TEXT("failed to prepare \"%s\""), SQL));
}

bool FDatabaseWriter::Write(const FString& Filename, bool bSymbolsResolved, FString& OutError)
{
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	if (IFileManager::Get().FileExists(*Filename) && !IFileManager::Get().Delete(*Filename))
	{
		OutError = TEXT("couldn't delete the existing file");
		return false;
	}

	if (!Database.Open(*Filename, ESQLiteDatabaseOpenMode::ReadWriteCreate))
	{
		OutError = FString::Printf(TEXT("couldn't create the database: %s"), *Database.GetLastError());
		return false;
	}

	// The file is written once from scratch, so durability doesn't matter: a failed export is simply run again.
	const bool bSucceeded = ExecuteScript(TEXT("PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF; BEGIN;"))
		&& ExecuteScript(SchemaSQL)
		&& WriteMeta(bSymbolsResolved)
		&& WriteStrings()
		&& WriteThreads()
		&& WriteEvents()
		&& WriteUniformBuffers()
		&& WriteMaterialProxies()
		&& WritePrimitiveSceneInfos()
		&& WriteMaterialUpdates()
		&& WriteConsumers()
		&& WriteNaniteStaleBinScans()
		&& WriteCallstacks()
		&& WriteEnums()
		&& ExecuteScript(IndexSQL)
		&& ExecuteScript(ViewSQL)
		&& ExecuteScript(TEXT("COMMIT;"));

	Database.Close();
	if (!bSucceeded)
	{
		OutError = Error;
		IFileManager::Get().Delete(*Filename);
	}
	return bSucceeded;
}

bool FDatabaseWriter::WriteMeta(bool bSymbolsResolved)
{
	FSQLitePreparedStatement Statement;
	if (!Prepare(Statement, TEXT("INSERT INTO meta VALUES(?1, ?2)")))
	{
		return false;
	}

	const TPair<const TCHAR*, FString> Entries[] =
	{
		{ TEXT("schema_version"), FString::FromInt(SchemaVersion) },
		{ TEXT("trace"), Session.GetName() },
		{ TEXT("exported_at"), FDateTime::UtcNow().ToIso8601() },
		{ TEXT("trace_duration"), FString::SanitizeFloat(Session.GetDurationSeconds()) },
		{ TEXT("symbols_resolved"), bSymbolsResolved ? TEXT("1") : TEXT("0") },
		{ TEXT("analysis_complete"), Session.IsAnalysisComplete() ? TEXT("1") : TEXT("0") },
		{ TEXT("notes"), SchemaNotes },
	};

	FRowInserter Row(Statement);
	for (const TPair<const TCHAR*, FString>& Entry : Entries)
	{
		if (!Row.Text(Entry.Key).Text(*Entry.Value).Insert())
		{
			return Fail(TEXT("failed to write meta"));
		}
	}
	return true;
}

bool FDatabaseWriter::WriteStrings()
{
	FSQLitePreparedStatement Statement;
	if (!Prepare(Statement, TEXT("INSERT INTO strings VALUES(?1, ?2)")))
	{
		return false;
	}

	bool bSucceeded = true;
	FRowInserter Row(Statement);
	Provider.EnumerateStrings([&Row, &bSucceeded](uint32 StringID, const TCHAR* String)
	{
		bSucceeded = bSucceeded && Row.Int(StringID).Text(String).Insert();
	});
	return bSucceeded || Fail(TEXT("failed to write strings"));
}

bool FDatabaseWriter::WriteThreads()
{
	FSQLitePreparedStatement Statement;
	if (!Prepare(Statement, TEXT("INSERT INTO threads VALUES(?1, ?2)")))
	{
		return false;
	}

	bool bSucceeded = true;
	FRowInserter Row(Statement);
	TraceServices::ReadThreadProvider(Session).EnumerateThreads([&Row, &bSucceeded](const TraceServices::FThreadInfo& ThreadInfo)
	{
		bSucceeded = bSucceeded && Row.Int(ThreadInfo.Id).Text(ThreadInfo.Name).Insert();
	});
	return bSucceeded || Fail(TEXT("failed to write threads"));
}

bool FDatabaseWriter::WriteEnums()
{
	FSQLitePreparedStatement EventTypes;
	FSQLitePreparedStatement MeshPassNames;
	FSQLitePreparedStatement FeatureLevelNames;
	FSQLitePreparedStatement PipelineKindNames;
	FSQLitePreparedStatement UpdateSourceNames;
	FSQLitePreparedStatement RefreshModeNames;
	if (!Prepare(EventTypes, TEXT("INSERT INTO event_types VALUES(?1, ?2)"))
		|| !Prepare(MeshPassNames, TEXT("INSERT INTO mesh_passes VALUES(?1, ?2)"))
		|| !Prepare(FeatureLevelNames, TEXT("INSERT INTO feature_levels VALUES(?1, ?2)"))
		|| !Prepare(PipelineKindNames, TEXT("INSERT INTO pipeline_kinds VALUES(?1, ?2)"))
		|| !Prepare(UpdateSourceNames, TEXT("INSERT INTO update_sources VALUES(?1, ?2)"))
		|| !Prepare(RefreshModeNames, TEXT("INSERT INTO refresh_modes VALUES(?1, ?2)")))
	{
		return false;
	}

	// Must match EMaterialUpdateSource.
	static const TCHAR* UpdateSources[] =
	{
		TEXT("ShaderCompile"),
		TEXT("UpdateContext"),
	};
	static_assert(UE_ARRAY_COUNT(UpdateSources) == static_cast<int32>(EMaterialUpdateSource::UpdateContext) + 1, "UpdateSources must match EMaterialUpdateSource.");

	// Must match EMaterialUpdateRefreshMode.
	static const TCHAR* RefreshModes[] =
	{
		TEXT("None"),
		TEXT("StaticDrawLists"),
		TEXT("RecreateRenderStates"),
		TEXT("ReregisterComponents"),
	};
	static_assert(UE_ARRAY_COUNT(RefreshModes) == static_cast<int32>(EMaterialUpdateRefreshMode::ReregisterComponents) + 1, "RefreshModes must match EMaterialUpdateRefreshMode.");

	// Must match EMaterialCacheEventType.
	static const TCHAR* EventTypeNames[] =
	{
		TEXT("UniformBufferCreated"),
		TEXT("UniformBufferDestroyed"),
		TEXT("MaterialProxyCreated"),
		TEXT("MaterialProxyDestroyed"),
		TEXT("CacheInvalidated"),
		TEXT("UniformBufferReleased"),
		TEXT("ExpressionsEvaluated"),
		TEXT("NaniteBinRegistered"),
		TEXT("NaniteBinUnregistered"),
		TEXT("MeshDrawCommandsCached"),
		TEXT("MeshDrawCommandsRemoved"),
		TEXT("NaniteStaleBinFound"),
		TEXT("NaniteStaleBinPrimitiveMarked"),
	};
	static_assert(UE_ARRAY_COUNT(EventTypeNames) == static_cast<int32>(EMaterialCacheEventType::NaniteStaleBinPrimitiveMarked) + 1, "EventTypeNames must match EMaterialCacheEventType.");

	bool bSucceeded = true;
	FRowInserter EventTypeRow(EventTypes);
	for (int32 Type = 0; Type < UE_ARRAY_COUNT(EventTypeNames); ++Type)
	{
		bSucceeded = bSucceeded && EventTypeRow.Int(Type).Text(EventTypeNames[Type]).Insert();
	}

	FRowInserter MeshPassRow(MeshPassNames);
	for (const uint8 MeshPass : MeshPasses)
	{
		bSucceeded = bSucceeded && MeshPassRow.Int(MeshPass).Text(*RenderTraceFormat::MeshPass(MeshPass)).Insert();
	}

	FRowInserter FeatureLevelRow(FeatureLevelNames);
	for (const uint8 FeatureLevel : FeatureLevels)
	{
		bSucceeded = bSucceeded && FeatureLevelRow.Int(FeatureLevel).Text(*RenderTraceFormat::FeatureLevel(FeatureLevel)).Insert();
	}

	FRowInserter PipelineKindRow(PipelineKindNames);
	for (const ENaniteShadingPipelineKind Kind : { ENaniteShadingPipelineKind::Triangle, ENaniteShadingPipelineKind::Voxel, ENaniteShadingPipelineKind::Curve })
	{
		bSucceeded = bSucceeded && PipelineKindRow.Int(static_cast<uint8>(Kind)).Text(*RenderTraceFormat::PipelineKind(Kind)).Insert();
	}

	FRowInserter UpdateSourceRow(UpdateSourceNames);
	for (int32 Source = 0; Source < UE_ARRAY_COUNT(UpdateSources); ++Source)
	{
		bSucceeded = bSucceeded && UpdateSourceRow.Int(Source).Text(UpdateSources[Source]).Insert();
	}

	FRowInserter RefreshModeRow(RefreshModeNames);
	for (int32 RefreshMode = 0; RefreshMode < UE_ARRAY_COUNT(RefreshModes); ++RefreshMode)
	{
		bSucceeded = bSucceeded && RefreshModeRow.Int(RefreshMode).Text(RefreshModes[RefreshMode]).Insert();
	}

	return bSucceeded || Fail(TEXT("failed to write enum names"));
}

bool FDatabaseWriter::WriteEvents()
{
	FSQLitePreparedStatement Statement;
	if (!Prepare(Statement, TEXT("INSERT INTO events VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24, ?25, ?26, ?27, ?28, ?29, ?30, ?31)")))
	{
		return false;
	}

	FRowInserter Row(Statement);
	const int32 NumEvents = Provider.GetNumMaterialCacheEvents();
	for (int32 EventID = 0; EventID < NumEvents; ++EventID)
	{
		const FMaterialCacheEvent& Event = Provider.GetMaterialCacheEvent(EventID);

		// Which of the type-specific fields are meaningful depends on the type. The others have default values, which aren't
		// always distinguishable from real ones (e.g. mesh pass 0), so they're written as NULL.
		const bool bIsStaleBinFound = Event.Type == EMaterialCacheEventType::NaniteStaleBinFound;
		const bool bIsStaleBin = bIsStaleBinFound || Event.Type == EMaterialCacheEventType::NaniteStaleBinPrimitiveMarked;
		const bool bIsNaniteBin = Event.Type == EMaterialCacheEventType::NaniteBinRegistered || Event.Type == EMaterialCacheEventType::NaniteBinUnregistered;
		const bool bIsNanite = bIsNaniteBin || bIsStaleBin;
		const bool bHasBinIndex = bIsNaniteBin || bIsStaleBinFound;
		const bool bIsNaniteRegistration = Event.Type == EMaterialCacheEventType::NaniteBinRegistered;
		const bool bIsMeshDrawCommands = Event.Type == EMaterialCacheEventType::MeshDrawCommandsCached || Event.Type == EMaterialCacheEventType::MeshDrawCommandsRemoved;
		const bool bIsRelease = Event.Type == EMaterialCacheEventType::UniformBufferReleased;
		const bool bHasFeatureLevel = Event.FeatureLevel != 0xffu;

		if (Event.CallstackID != 0)
		{
			CallstackIDs.Add(Event.CallstackID);
		}
		if (bIsNanite)
		{
			MeshPasses.Add(Event.MeshPass);
		}
		if (bHasFeatureLevel)
		{
			FeatureLevels.Add(Event.FeatureLevel);
		}

		Row.Int(EventID)
			.Int(static_cast<uint8>(Event.Type))
			.Int(Event.ThreadID)
			.Real(Event.Timestamp)
			.ID(Event.ProxyID)
			.ID(Event.PrimitiveID)
			.ID(Event.UniformBufferID)
			.ID(Event.UniformBufferVSID)
			.ID(Event.PreviousUniformBufferID)
			.ID(Event.PreviousUniformBufferVSID)
			.Serial(Event.SerialNumber)
			.Serial(Event.ProxySerialNumber)
			.NonZero(Event.UpdateID)
			.NonZero(Event.CallstackID)
			.ID(Event.InvalidationEventID)
			.NonZero(Event.MaterialAddress)
			.NonZero(Event.ShaderMapAddress)
			.NonZero(Event.LayoutAddress)
			.NonZero(Event.LayoutVSAddress)
			.IntIf(bIsNanite && Event.BinID != INDEX_NONE, Event.BinID)
			.IntIf(bHasBinIndex && Event.BinIndex != 0xffffu, Event.BinIndex)
			.IntIf(bHasBinIndex, Event.RefCount)
			.IntIf(bIsMeshDrawCommands, Event.NumCommands)
			.IntIf(bIsMeshDrawCommands, Event.NumStaticMeshes)
			.IntIf(bIsNanite, Event.MeshPass)
			.IntIf(bIsNaniteRegistration, Event.MaterialSectionIndex)
			.IntIf(bIsNaniteRegistration, static_cast<uint8>(Event.PipelineKind))
			.IntIf(bHasFeatureLevel, Event.FeatureLevel)
			.IntIf(bIsRelease, Event.bIsVS ? 1 : 0)
			.ID(Event.CurrentUniformBufferID)
			.ID(Event.StaleBinScanID);

		if (!Row.Insert())
		{
			return Fail(FString::Printf(TEXT("failed to write event %d"), EventID));
		}
	}
	return true;
}

bool FDatabaseWriter::WriteUniformBuffers()
{
	FSQLitePreparedStatement Statement;
	if (!Prepare(Statement, TEXT("INSERT INTO uniform_buffers VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)")))
	{
		return false;
	}

	FRowInserter Row(Statement);
	const int32 NumBuffers = Provider.GetNumUniformBuffers();
	for (int32 BufferID = 0; BufferID < NumBuffers; ++BufferID)
	{
		const FUniformBufferInstance& Buffer = Provider.GetUniformBuffer(BufferID);
		Row.Int(BufferID)
			.Int(static_cast<int64>(Buffer.Address))
			.Int(Buffer.AddressInstanceIndex)
			.Real(Buffer.CreateTime)
			.Int(Buffer.bCreateObserved ? 1 : 0)
			.RealIf(Buffer.bDestroyed, Buffer.DestroyTime)
			.Int(Buffer.bDestroyObserved ? 1 : 0)
			.ID(Buffer.OwnerProxyID)
			.ID(Buffer.AssignEventID)
			.ID(Buffer.ReleaseEventID);

		if (!Row.Insert())
		{
			return Fail(FString::Printf(TEXT("failed to write uniform buffer %d"), BufferID));
		}
	}
	return true;
}

bool FDatabaseWriter::WriteMaterialProxies()
{
	FSQLitePreparedStatement Statement;
	if (!Prepare(Statement, TEXT("INSERT INTO material_proxies VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)")))
	{
		return false;
	}

	FRowInserter Row(Statement);
	const int32 NumProxies = Provider.GetNumMaterialProxies();
	for (int32 ProxyID = 0; ProxyID < NumProxies; ++ProxyID)
	{
		const FMaterialProxyInstance& Proxy = Provider.GetMaterialProxy(ProxyID);
		Row.Int(ProxyID)
			.Int(static_cast<int64>(Proxy.Address))
			.Int(Proxy.AddressInstanceIndex)
			.NonZero(Proxy.NameID)
			.Real(Proxy.CreateTime)
			.Int(Proxy.bCreateObserved ? 1 : 0)
			.RealIf(Proxy.bDestroyed, Proxy.DestroyTime)
			.Int(Proxy.bDestroyObserved ? 1 : 0)
			.Int(Proxy.NumRecreations)
			.Serial(Proxy.LastSerialNumber);

		if (!Row.Insert())
		{
			return Fail(FString::Printf(TEXT("failed to write material proxy %d"), ProxyID));
		}
	}
	return true;
}

bool FDatabaseWriter::WritePrimitiveSceneInfos()
{
	FSQLitePreparedStatement Statement;
	if (!Prepare(Statement, TEXT("INSERT INTO primitive_scene_infos VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)")))
	{
		return false;
	}

	FRowInserter Row(Statement);
	const int32 NumPrimitives = Provider.GetNumPrimitiveSceneInfos();
	for (int32 PrimitiveID = 0; PrimitiveID < NumPrimitives; ++PrimitiveID)
	{
		const FPrimitiveSceneInfoRecord& Primitive = Provider.GetPrimitiveSceneInfo(PrimitiveID);

		// Records without a traced addition only have what their removal carried (scene proxy and PrimitiveId), or nothing if they
		// were created from a consumer event. PrimitiveComponentId 0 is the invalid ID.
		Row.Int(PrimitiveID)
			.Int(static_cast<int64>(Primitive.Address))
			.NonZero(Primitive.SceneProxyAddress)
			.NonZero(Primitive.SceneAddress)
			.NonZero(Primitive.PrimitiveComponentId)
			.NonZero(Primitive.OwnerNameID)
			.NonZero(Primitive.ResourceNameID)
			.Real(Primitive.AddTime)
			.Int(Primitive.bAddObserved ? 1 : 0)
			.RealIf(Primitive.bRemoved, Primitive.RemoveTime)
			.Int(Primitive.bIsNanite ? 1 : 0);

		if (!Row.Insert())
		{
			return Fail(FString::Printf(TEXT("failed to write primitive scene info %d"), PrimitiveID));
		}
	}
	return true;
}

bool FDatabaseWriter::WriteMaterialUpdates()
{
	FSQLitePreparedStatement Updates;
	FSQLitePreparedStatement Materials;
	FSQLitePreparedStatement Components;
	FSQLitePreparedStatement ComponentMaterials;
	FSQLitePreparedStatement StaticMeshComponents;
	FSQLitePreparedStatement StaticMeshComponentMaterials;
	FSQLitePreparedStatement Instances;
	FSQLitePreparedStatement SceneUpdates;
	if (!Prepare(Updates, TEXT("INSERT INTO material_updates VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17)"))
		|| !Prepare(Materials, TEXT("INSERT INTO update_materials VALUES(?1, ?2, ?3, ?4, ?5)"))
		|| !Prepare(Components, TEXT("INSERT INTO update_components VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)"))
		|| !Prepare(ComponentMaterials, TEXT("INSERT INTO update_component_materials VALUES(?1, ?2, ?3)"))
		|| !Prepare(StaticMeshComponents, TEXT("INSERT INTO update_static_mesh_components VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)"))
		|| !Prepare(StaticMeshComponentMaterials, TEXT("INSERT INTO update_static_mesh_component_materials VALUES(?1, ?2, ?3)"))
		|| !Prepare(Instances, TEXT("INSERT INTO update_instances VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)"))
		|| !Prepare(SceneUpdates, TEXT("INSERT INTO update_scene_updates VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)")))
	{
		return false;
	}

	FRowInserter UpdateRow(Updates);
	FRowInserter MaterialRow(Materials);
	FRowInserter ComponentRow(Components);
	FRowInserter ComponentMaterialRow(ComponentMaterials);
	FRowInserter StaticMeshComponentRow(StaticMeshComponents);
	FRowInserter StaticMeshComponentMaterialRow(StaticMeshComponentMaterials);
	FRowInserter InstanceRow(Instances);
	FRowInserter SceneUpdateRow(SceneUpdates);
	int64 ComponentID = 0;
	int64 StaticMeshComponentID = 0;

	auto WriteUsedMaterials = [](FRowInserter& Row, int64 OwnerComponentID, const FMaterialUpdateComponent& Component)
	{
		for (const FMaterialUpdateUsedMaterial& UsedMaterial : Component.UsedMaterials)
		{
			if (!Row.Int(OwnerComponentID).NonZero(UsedMaterial.MaterialInterfaceAddress).NonZero(UsedMaterial.NameID).Insert())
			{
				return false;
			}
		}
		return true;
	};

	const int32 NumUpdates = Provider.GetNumMaterialUpdates();
	for (int32 RecordID = 0; RecordID < NumUpdates; ++RecordID)
	{
		const FMaterialUpdateRecord& Update = Provider.GetMaterialUpdate(RecordID);
		const int64 UpdateID = static_cast<int64>(Update.UpdateID);
		if (Update.CallstackID != 0)
		{
			CallstackIDs.Add(Update.CallstackID);
		}

		UpdateRow.Int(UpdateID)
			.Real(Update.BeginTime)
			.Int(Update.bBeginObserved ? 1 : 0)
			.IntIf(Update.bBeginObserved, Update.BeginThreadID)
			.NonZero(Update.CallstackID)
			.RealIf(Update.bShaderMapsApplied, Update.ShaderMapsAppliedTime)
			.IntIf(Update.bShaderMapsApplied, Update.ShaderMapsAppliedThreadID)
			.IntIf(Update.bShaderMapsApplied, Update.NumAppliedMaterials)
			.IntIf(Update.bShaderMapsApplied, Update.FeatureLevelMask)
			.IntIf(Update.bBeginObserved, static_cast<uint8>(Update.Source))
			.IntIf(Update.bBeginObserved, Update.Options)
			.RealIf(Update.bEndObserved, Update.EndTime)
			.IntIf(Update.bEndObserved, static_cast<uint8>(Update.RefreshMode))
			.IntIf(Update.bEndObserved, Update.bProcessed ? 1 : 0)
			.RealIf(Update.bStaticMeshesQueued, Update.StaticMeshesQueuedTime)
			.IntIf(Update.bStaticMeshesQueued, Update.StaticMeshesQueuedThreadID)
			.IntIf(Update.bStaticMeshesQueued, Update.NumStaticMeshPrimitives);
		if (!UpdateRow.Insert())
		{
			return Fail(FString::Printf(TEXT("failed to write material update %lld"), UpdateID));
		}

		for (const FMaterialUpdateMaterial& Material : Update.Materials)
		{
			MaterialRow.Int(UpdateID)
				.Real(Material.Timestamp)
				.NonZero(Material.MaterialAddress)
				.NonZero(Material.MaterialInterfaceAddress)
				.NonZero(Material.NameID);
			if (!MaterialRow.Insert())
			{
				return Fail(FString::Printf(TEXT("failed to write a material of update %lld"), UpdateID));
			}
		}

		for (const FMaterialUpdateComponent& Component : Update.Components)
		{
			ComponentRow.Int(ComponentID)
				.Int(UpdateID)
				.Real(Component.Timestamp)
				.NonZero(Component.ComponentInterfaceAddress)
				.NonZero(Component.ComponentObjectAddress)
				.NonZero(Component.SceneProxyAddress)
				.NonZero(Component.PrimitiveComponentId)
				.NonZero(Component.NameID);
			if (!ComponentRow.Insert() || !WriteUsedMaterials(ComponentMaterialRow, ComponentID, Component))
			{
				return Fail(FString::Printf(TEXT("failed to write a component of update %lld"), UpdateID));
			}
			++ComponentID;
		}

		for (const FMaterialUpdateComponent& Component : Update.StaticMeshComponents)
		{
			StaticMeshComponentRow.Int(StaticMeshComponentID)
				.Int(UpdateID)
				.Real(Component.Timestamp)
				.NonZero(Component.ComponentInterfaceAddress)
				.NonZero(Component.ComponentObjectAddress)
				.NonZero(Component.SceneProxyAddress)
				.NonZero(Component.PrimitiveSceneInfoAddress)
				.NonZero(Component.PrimitiveComponentId)
				.NonZero(Component.NameID);
			if (!StaticMeshComponentRow.Insert() || !WriteUsedMaterials(StaticMeshComponentMaterialRow, StaticMeshComponentID, Component))
			{
				return Fail(FString::Printf(TEXT("failed to write a static mesh component of update %lld"), UpdateID));
			}
			++StaticMeshComponentID;
		}

		for (const FMaterialUpdateInstance& Instance : Update.RecachedInstances)
		{
			InstanceRow.Int(UpdateID)
				.Real(Instance.Timestamp)
				.NonZero(Instance.InstanceAddress)
				.NonZero(Instance.ParentAddress)
				.NonZero(Instance.RenderProxyAddress)
				.ID(Instance.ProxyID)
				.NonZero(Instance.NameID)
				.Int(Instance.bHasStaticPermutationResource ? 1 : 0);
			if (!InstanceRow.Insert())
			{
				return Fail(FString::Printf(TEXT("failed to write a recached instance of update %lld"), UpdateID));
			}
		}

		for (const FMaterialUpdateSceneUpdate& SceneUpdate : Update.SceneUpdates)
		{
			SceneUpdateRow.Int(static_cast<int64>(SceneUpdate.SceneUpdateID))
				.Int(UpdateID)
				.Int(SceneUpdate.NumScenes)
				.Real(SceneUpdate.EnqueueTime)
				.Int(SceneUpdate.EnqueueThreadID)
				.RealIf(SceneUpdate.bExecuted, SceneUpdate.ExecuteTime)
				.IntIf(SceneUpdate.bExecuted, SceneUpdate.ExecuteThreadID);
			if (!SceneUpdateRow.Insert())
			{
				return Fail(FString::Printf(TEXT("failed to write a scene update of update %lld"), UpdateID));
			}
		}
	}
	return true;
}

bool FDatabaseWriter::WriteConsumers()
{
	FSQLitePreparedStatement Statement;
	if (!Prepare(Statement, TEXT("INSERT INTO consumers VALUES(?1, ?2, ?3)")))
	{
		return false;
	}

	TArray<uint32> EventIDs;
	EventIDs.Reserve(Provider.GetNumMaterialCacheEvents());
	for (int32 EventID = 0; EventID < Provider.GetNumMaterialCacheEvents(); ++EventID)
	{
		EventIDs.Add(EventID);
	}

	FRowInserter Row(Statement);
	int64 ConsumerID = 0;
	for (const MaterialCacheRows::FConsumerInterval& Interval : MaterialCacheRows::PairConsumers(Provider, EventIDs))
	{
		if (!Row.Int(ConsumerID++).Int(Interval.RegisterEventID).ID(Interval.ReleaseEventID).Insert())
		{
			return Fail(TEXT("failed to write consumers"));
		}
	}
	return true;
}

bool FDatabaseWriter::WriteNaniteStaleBinScans()
{
	FSQLitePreparedStatement Statement;
	if (!Prepare(Statement, TEXT("INSERT INTO nanite_stale_bin_scans VALUES(?1, ?2, ?3, ?4, ?5)")))
	{
		return false;
	}

	FRowInserter Row(Statement);
	const int32 NumScans = Provider.GetNumNaniteStaleBinScans();
	for (int32 ScanRecordID = 0; ScanRecordID < NumScans; ++ScanRecordID)
	{
		const FNaniteStaleBinScanRecord& Scan = Provider.GetNaniteStaleBinScan(ScanRecordID);
		if (!Row.Int(ScanRecordID).Int(static_cast<int64>(Scan.ScanID)).Real(Scan.Timestamp).Int(Scan.ThreadID).Int(Scan.ReleasedSerialNumber).Insert())
		{
			return Fail(FString::Printf(TEXT("failed to write stale bin scan %d"), ScanRecordID));
		}
	}
	return true;
}

bool FDatabaseWriter::WriteCallstacks()
{
	const TraceServices::ICallstacksProvider* CallstacksProvider = TraceServices::ReadCallstacksProvider(Session);
	if (!CallstacksProvider || CallstackIDs.IsEmpty())
	{
		return true;
	}

	FSQLitePreparedStatement Frames;
	FSQLitePreparedStatement Symbols;
	FSQLitePreparedStatement Modules;
	if (!Prepare(Frames, TEXT("INSERT INTO callstack_frames VALUES(?1, ?2, ?3, ?4)"))
		|| !Prepare(Symbols, TEXT("INSERT INTO symbols VALUES(?1, ?2, ?3, ?4, ?5, ?6)"))
		|| !Prepare(Modules, TEXT("INSERT INTO modules VALUES(?1, ?2)")))
	{
		return false;
	}

	FRowInserter FrameRow(Frames);
	FRowInserter SymbolRow(Symbols);
	FRowInserter ModuleRow(Modules);

	// Symbols are shared by all the frames at the same address, so the module provider's symbol objects are the natural key.
	TMap<const TraceServices::FResolvedSymbol*, int64> SymbolIDs;
	TMap<FString, int64> ModuleIDs;

	TArray<uint32> SortedCallstackIDs = CallstackIDs.Array();
	SortedCallstackIDs.Sort();
	for (const uint32 CallstackID : SortedCallstackIDs)
	{
		const TraceServices::FCallstack* Callstack = CallstacksProvider->GetCallstack(CallstackID);
		const uint32 NumFrames = Callstack ? Callstack->Num() : 0;
		for (uint32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
		{
			const TraceServices::FStackFrame* Frame = Callstack->Frame(static_cast<uint8>(FrameIndex));
			if (!Frame)
			{
				continue;
			}

			TOptional<int64> SymbolID;
			if (const TraceServices::FResolvedSymbol* Symbol = Frame->Symbol)
			{
				if (const int64* ExistingID = SymbolIDs.Find(Symbol))
				{
					SymbolID = *ExistingID;
				}
				else
				{
					// The resolver thread fills in the symbol's fields and then publishes them by setting the result, so read the result
					// first. The export can run while symbols are still pending (after a timeout), and a pending symbol's fields are
					// still being written.
					const TraceServices::ESymbolQueryResult Result = Symbol->GetResult();
					const bool bIsPending = Result == TraceServices::ESymbolQueryResult::Pending;
					const bool bIsResolved = Result == TraceServices::ESymbolQueryResult::OK;

					TOptional<int64> ModuleID;
					if (!bIsPending && Symbol->Module)
					{
						if (const int64* ExistingModuleID = ModuleIDs.Find(Symbol->Module))
						{
							ModuleID = *ExistingModuleID;
						}
						else
						{
							ModuleID = ModuleIDs.Num();
							ModuleIDs.Add(Symbol->Module, ModuleID.GetValue());
							if (!ModuleRow.Int(ModuleID.GetValue()).Text(Symbol->Module).Insert())
							{
								return Fail(TEXT("failed to write a module"));
							}
						}
					}

					static const TCHAR* StatusNames[] =
					{
						TEXT("Pending"),
						TEXT("OK"),
						TEXT("NotLoaded"),
						TEXT("Mismatch"),
						TEXT("NotFound"),
						TEXT("ModuleNotFound")
					};
					static_assert(UE_ARRAY_COUNT(StatusNames) == static_cast<int32>(TraceServices::ESymbolQueryResult::StatusNum), "StatusNames must match ESymbolQueryResult.");

					SymbolID = SymbolIDs.Num();
					SymbolIDs.Add(Symbol, SymbolID.GetValue());
					SymbolRow.Int(SymbolID.GetValue())
						.IntIf(ModuleID.IsSet(), ModuleID.Get(0))
						.Text(bIsResolved ? Symbol->Name : nullptr)
						.Text(bIsResolved ? Symbol->File : nullptr)
						.IntIf(bIsResolved, bIsResolved ? Symbol->Line : 0)
						.Text(StatusNames[static_cast<int32>(Result)]);
					if (!SymbolRow.Insert())
					{
						return Fail(TEXT("failed to write a symbol"));
					}
				}
			}

			FrameRow.Int(CallstackID)
				.Int(FrameIndex)
				.Int(static_cast<int64>(Frame->Addr))
				.IntIf(SymbolID.IsSet(), SymbolID.Get(0));
			if (!FrameRow.Insert())
			{
				return Fail(FString::Printf(TEXT("failed to write callstack %u"), CallstackID));
			}
		}
	}
	return true;
}

} //namespace RenderTraceDatabaseExportPrivate

bool ExportMaterialCacheTrace(const TraceServices::IAnalysisSession& Session, const FString& Filename, bool bSymbolsResolved, FString& OutError)
{
	TraceServices::FAnalysisSessionReadScope SessionReadScope(Session);
	const IRenderTraceProvider* Provider = ReadRenderTraceProvider(Session);
	if (!Provider)
	{
		OutError = TEXT("the trace has no RenderTrace data");
		return false;
	}

	TraceServices::FProviderReadScopeLock ProviderReadScope(*Provider);
	RenderTraceDatabaseExportPrivate::FDatabaseWriter Writer(*Provider, Session);
	return Writer.Write(Filename, bSymbolsResolved, OutError);
}

} //namespace RenderTraceInsights
} //namespace UE
