// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Admin tweakables panel. Renders the live-tweakable settings and the recent
// stomp backout-restore decision log, and applies changes via the admin API.
//
// All dynamic values are written with jQuery .text() / value setters and never
// interpolated into HTML, so a value coming back from the server cannot inject
// markup.

function showAdminMessage(text, isError) {
	const $msg = $('#adminMessage').empty();
	$('<div>')
		.addClass(isError ? 'alert alert-danger' : 'alert alert-success')
		.attr('role', 'alert')
		.text(text)
		.appendTo($msg);
}

// Build the per-row editor control for a tweakable, seeded with its current
// effective value. Returns a function that reads the control's current value.
function buildEditor(t) {
	let $input;
	let $control;
	let readValue;

	if (t.type === 'bool') {
		// Slider switch matching the dark-mode toggle (track + sliding thumb +
		// On/Off label). role="switch" keeps it keyboard-accessible; the on/off
		// state is driven by aria-checked rather than the global theme class.
		const checked = !!t.effectiveValue;
		const $btn = $('<button type="button" class="tweak-switch" role="switch">')
			.attr('aria-checked', checked ? 'true' : 'false')
			.attr('aria-label', t.label);
		$btn.append(
			$('<span class="tweak-switch-track" aria-hidden="true">')
				.append($('<span class="tweak-switch-thumb">')),
			// Label mirrors the Deployed column, which renders booleans as true/false.
			$('<span class="tweak-switch-label">').text(checked ? 'true' : 'false')
		);
		$btn.on('click', () => {
			const now = $btn.attr('aria-checked') !== 'true';
			$btn.attr('aria-checked', now ? 'true' : 'false');
			$('.tweak-switch-label', $btn).text(now ? 'true' : 'false');
		});
		$input = $btn;
		$control = $btn;
		readValue = () => $btn.attr('aria-checked') === 'true' ? 'true' : 'false';
	}
	else if (t.type === 'enum') {
		$input = $('<select class="form-control form-control-sm">');
		(t.enumValues || []).forEach(v => {
			$('<option>').attr('value', v).text(v).appendTo($input);
		});
		$input.val(t.effectiveValue);
		$control = $input;
		readValue = () => $input.val();
	}
	else if (t.type === 'string') {
		$input = $('<input type="text" class="form-control form-control-sm">')
			.val(t.effectiveValue);
		$control = $input;
		readValue = () => $input.val();
	}
	else { // int
		$input = $('<input type="number" class="form-control form-control-sm">')
			.val(t.effectiveValue);
		if (t.min !== undefined && t.min !== null) $input.attr('min', t.min);
		if (t.max !== undefined && t.max !== null) $input.attr('max', t.max);
		$control = $input;
		readValue = () => $input.val();
	}

	return { $input, $control, readValue };
}

function renderTweakable(t) {
	const $row = $('<tr>');

	const $setting = $('<td>');
	$('<strong>').text(t.label).appendTo($setting);
	$('<div>').addClass('text-muted').css('font-size', '0.85em').text(t.description).appendTo($setting);
	$setting.appendTo($row);

	const editor = buildEditor(t);
	const $valueCell = $('<td>');
	editor.$control.appendTo($valueCell);
	if (t.overridden) {
		$('<span>')
			.addClass('badge badge-warning')
			.css('margin-left', '0.5em')
			.text('overridden')
			.appendTo($valueCell);
	}
	$valueCell.appendTo($row);

	$('<td>').text(String(t.bootValue)).appendTo($row);

	// envVar is empty for runtime-only levers (e.g. log verbosity).
	$('<td>').append($('<code>').text(t.envVar || '(runtime only)')).appendTo($row);

	const $applyCell = $('<td>');
	$('<button>')
		.addClass('btn btn-sm btn-primary')
		.text('Apply')
		.click(() => applyTweakable(t.key, editor.readValue()))
		.appendTo($applyCell);
	$applyCell.appendTo($row);

	return $row;
}

function renderTweakables(list) {
	const $body = $('#tweakablesBody').empty();
	(list || []).forEach(t => $body.append(renderTweakable(t)));
}

function loadTweakables() {
	$.get('/api/admin/tweakables')
		.done(data => renderTweakables(data))
		.fail(xhr => showAdminMessage('Failed to load tweakables: ' + (xhr.responseText || xhr.statusText), true));
}

function applyTweakable(key, value) {
	$.post('/api/admin/tweakables/' + encodeURIComponent(key) + '?value=' + encodeURIComponent(value))
		.done(data => {
			showAdminMessage('Applied "' + key + '". Remember: this resets on restart.', false);
			// The handler returns the fresh view; re-render from it.
			if (data && data.data) {
				renderTweakables(data.data);
			}
			else {
				loadTweakables();
			}
		})
		.fail(xhr => showAdminMessage('Could not apply "' + key + '": ' + (xhr.responseText || xhr.statusText), true));
}

function backoutClCell(cl, swarmURL) {
	const $td = $('<td>');
	if (!cl) {
		return $td;
	}
	$td.append($(makeClMenuButton(cl, swarmURL)));
	return $td;
}

function renderBackoutLog(list) {
	const $body = $('#backoutLogBody').empty();
	if (!list || list.length === 0) {
		$('<tr>').append($('<td colspan="7">').addClass('text-muted').text('No decisions recorded since startup.')).appendTo($body);
		return;
	}
	list.forEach(e => {
		const $row = $('<tr>');
		$('<td>').text(new Date(e.time).toLocaleString()).appendTo($row);
		$('<td>').text(e.target).appendTo($row);
		backoutClCell(e.sourceCl, e.swarmURL).appendTo($row);
		backoutClCell(e.newCl, e.swarmURL).appendTo($row);
		$('<td>').text(e.outcome).appendTo($row);
		$('<td>').text(e.fileCount).appendTo($row);
		$('<td>').text(e.detail || '').appendTo($row);
		$body.append($row);
	});
}

function loadBackoutLog() {
	$.get('/api/admin/backout-restore-log')
		.done(data => renderBackoutLog(data))
		.fail(xhr => showAdminMessage('Failed to load backout-restore log: ' + (xhr.responseText || xhr.statusText), true));
}

function renderCollisionLog(list) {
	const $body = $('#collisionLogBody').empty();
	if (!list || list.length === 0) {
		$('<tr>').append($('<td colspan="7">').addClass('text-muted').text('No collisions swallowed since startup.')).appendTo($body);
		return;
	}
	list.forEach(e => {
		const $row = $('<tr>');
		$('<td>').text(new Date(e.time).toLocaleString()).appendTo($row);
		$('<td>').text(e.edge).appendTo($row);
		backoutClCell(e.sourceCl, e.swarmURL).appendTo($row);
		backoutClCell(e.collidingCl, e.swarmURL).appendTo($row);
		$('<td>').text(e.fileCount).appendTo($row);
		$('<td>').text(e.outcome).appendTo($row);
		$('<td>').text(e.detail || '').appendTo($row);
		$body.append($row);
	});
}

function loadCollisionLog() {
	$.get('/api/admin/integration-collision-log')
		.done(data => renderCollisionLog(data))
		.fail(xhr => showAdminMessage('Failed to load integration-collision log: ' + (xhr.responseText || xhr.statusText), true));
}

function formatMs(ms) {
	if (ms < 1000) return ms + ' ms';
	const seconds = ms / 1000;
	if (seconds < 60) return seconds.toFixed(1) + ' s';
	const minutes = seconds / 60;
	if (minutes < 60) return minutes.toFixed(1) + ' min';
	return (minutes / 60).toFixed(1) + ' h';
}

const byP4Time = entries => Object.keys(entries || {})
	.sort((a, b) => entries[b].p4Ms - entries[a].p4Ms || entries[b].requests - entries[a].requests);

// The breakdown's columns, shown or hidden along with the caller table's column of the same key
const BREAKDOWN_COLUMNS = [
	{ key: 'requests', label: 'Requests', request: true, show: c => c.requests },
	{ key: 'requestMs', label: 'Request time', request: true, show: c => formatMs(c.requestMs) },
	{ key: 'requestFailures', label: 'Request failures', request: true, show: c => c.requestFailures },
	{ key: 'p4Commands', label: 'p4 commands', show: c => c.p4Commands },
	{ key: 'p4Ms', label: 'p4 time', show: c => formatMs(c.p4Ms) },
	{ key: 'p4Failures', label: 'p4 failures', show: c => c.p4Failures }
];

// One caller's operations, most p4 time first, each followed by the p4 commands it ran. p4 commands run under no
// operation come last. The request columns only show when an operation made requests (core's never do).
function callerBreakdown(r) {
	const ops = r.ops || {};
	const opCommands = r.opCommands || {};
	const withRequests = Object.keys(ops).some(op => ops[op].requests > 0);
	const columns = BREAKDOWN_COLUMNS.filter(c => callerTable.shownColumns.has(c.key) && (withRequests || !c.request));
	const $table = $('<table class="table table-sm">').css({ 'margin-bottom': '0.5em', width: 'auto' });
	const $head = $('<tr>').append($('<th>').text('Operation / p4 command'));
	columns.forEach(c => $head.append($('<th>').text(c.label)));
	$('<thead>').append($head).appendTo($table);
	const $body = $('<tbody>').appendTo($table);
	const addRow = (name, c, isCommand) => {
		const $name = $('<td>').text(name);
		if (isCommand) {
			$name.css('padding-left', '2em');
		}
		const $row = $('<tr>').append($name);
		if (!isCommand) {
			$row.css('font-weight', 'bold');
		}
		// a command's requests are its operation's
		columns.forEach(col => $('<td>').text(isCommand && col.request ? '' : col.show(c)).appendTo($row));
		$body.append($row);
	};
	const addCommands = op => {
		const commands = opCommands[op] || {};
		byP4Time(commands).forEach(command => addRow(command, commands[command], true));
	};
	byP4Time(ops).forEach(op => {
		addRow(op, ops[op], false);
		addCommands(op);
	});
	if (opCommands['']) {
		const sum = field => Object.values(opCommands['']).reduce((total, c) => total + c[field], 0);
		addRow('(no operation)', { requests: 0, requestMs: 0, requestFailures: 0,
			p4Commands: sum('p4Commands'), p4Ms: sum('p4Ms'), p4Failures: sum('p4Failures') }, false);
		addCommands('');
	}
	return $table;
}

// Signed-in users' web reads that ran no p4 commands (mostly dashboard polling) are counted together as user '*'
const isSharedWebRow = r => r.channel === 'web' && r.user === '*';

// Caller table columns. share is of all p4 time counted in the window, not just the rows the filter shows.
const CALLER_COLUMNS = [
	{ key: 'channel', label: 'Channel', text: true, value: r => r.channel },
	{ key: 'user', label: 'User', text: true, value: r => r.user,
		show: (v, r) => isSharedWebRow(r) ? '(all users, dashboard refresh)' : !v && r.channel === 'web' ? '(not signed in)' : v },
	{ key: 'agent', label: 'Agent', text: true, value: r => r.agent },
	{ key: 'requests', label: 'Requests', value: r => r.totals.requests },
	{ key: 'requestMs', label: 'Request time', value: r => r.totals.requestMs, show: formatMs },
	{ key: 'requestFailures', label: 'Request failures', value: r => r.totals.requestFailures, hidden: true },
	{ key: 'p4Commands', label: 'p4 commands', value: r => r.totals.p4Commands },
	{ key: 'p4Ms', label: 'p4 time', value: r => r.totals.p4Ms, show: formatMs },
	{ key: 'share', label: 'Share of p4 time', value: r => r.share, show: v => v === null ? '' : v.toFixed(1) + '%' },
	{ key: 'p4Failures', label: 'p4 failures', value: r => r.totals.p4Failures, hidden: true },
	{ key: 'lastSeen', label: 'Last seen', value: r => r.lastSeen, show: v => v ? new Date(v).toLocaleString() : '' }
];

const callerTable = {
	shownColumns: new Set(CALLER_COLUMNS.filter(c => !c.hidden).map(c => c.key)),
	view: null,
	timeouts: [],
	timingOut: null, // the row whose timeout editor is open
	rowDraft: null,  // what is typed in it
	addDraft: null,  // what is typed in Add timeout, while it is open
	sortKey: 'p4Ms',
	descending: true,
	expanded: new Set(), // rows left open stay open across a refresh or a re-sort
	expandedAgents: new Set(), // the same for agents' rows, when grouped by agent
	// operations left out of the counts; an operation not in here is counted
	hiddenOps: new Set(['getMcpMode']) // asked before every MCP request
};

const callerRowKey = r => r.channel + '\n' + r.user + '\n' + r.agent;

// Matches anywhere in the value, as if wrapped in *...*: * is any run of characters, ? any one. Case-insensitive.
function wildcardMatcher(pattern) {
	pattern = pattern.trim();
	if (!pattern) return () => true;
	const source = pattern.split('').map(ch =>
		ch === '*' ? '.*' : ch === '?' ? '.' : ch.replace(/[.+^${}()|[\]\\]/g, '\\$&')).join('');
	const re = new RegExp(source, 'i');
	return value => re.test(value);
}

const CALLER_CHANNELS = [
	{ value: 'core', label: 'core' },
	{ value: 'web', label: 'web' },
	{ value: 'api', label: 'api' },
	{ value: 'mcp', label: 'mcp' },
	{ value: 'slack', label: 'slack' }
];

function checkedChannels() {
	return CALLER_CHANNELS.map(c => c.value).filter(v => $('#callerChannels input[value="' + v + '"]').prop('checked'));
}

// Same checkbox dropdown as the log page's level filter
function buildChannelMenu() {
	const $group = $('#callerChannels').empty();
	CALLER_CHANNELS.forEach(c => {
		const $box = $('<input type="checkbox">').attr('value', c.value).prop('checked', true);
		$('<label>').addClass('level-chip').append($box).append(document.createTextNode(' ' + c.label)).appendTo($group);
	});
	const $shortcuts = $('<div>').addClass('level-shortcuts').prependTo($group);
	$('<a href="#">').addClass('level-shortcut').attr('data-channels', CALLER_CHANNELS.map(c => c.value).join(',')).text('All').appendTo($shortcuts);
	$('<a href="#">').addClass('level-shortcut').attr('data-channels', 'api,mcp').text('Agents (api, mcp)').appendTo($shortcuts);
	$('<a href="#">').addClass('level-shortcut').attr('data-channels', 'web,api,mcp,slack').text('All but core').appendTo($shortcuts);
	updateChannelSummary();
}

function updateChannelSummary() {
	const channels = checkedChannels();
	$('#callerChannelSummary').text(channels.length === CALLER_CHANNELS.length ? 'All channels' : channels.join(', '));
}

const shownCallerColumns = () => CALLER_COLUMNS.filter(c => callerTable.shownColumns.has(c.key));

// Same checkbox dropdown as the channels
function buildColumnMenu() {
	const $group = $('#callerColumns').empty();
	CALLER_COLUMNS.forEach(c => {
		const $box = $('<input type="checkbox">').attr('value', c.key).prop('checked', callerTable.shownColumns.has(c.key));
		$('<label>').addClass('level-chip').append($box).append(document.createTextNode(' ' + c.label)).appendTo($group);
	});
	updateColumnSummary();
}

function updateColumnSummary() {
	const hidden = CALLER_COLUMNS.length - callerTable.shownColumns.size;
	$('#callerColumnSummary').text(hidden === 0 ? 'All columns' : hidden + ' hidden');
}

// Every operation in the window, A to Z
function seenOps() {
	const ops = new Set();
	((callerTable.view && callerTable.view.rows) || []).forEach(r => Object.keys(r.ops || {}).forEach(op => ops.add(op)));
	return [...ops].sort((a, b) => a.localeCompare(b));
}

// Same checkbox dropdown as the channels, rebuilt on each load as the operations come from the data
function buildOpMenu() {
	const $group = $('#callerOps').empty();
	const ops = seenOps();
	ops.forEach(op => {
		const $box = $('<input type="checkbox">').attr('value', op).prop('checked', !callerTable.hiddenOps.has(op));
		$('<label>').addClass('level-chip').append($box).append(document.createTextNode(' ' + op)).appendTo($group);
	});
	if (ops.length === 0) {
		$('<span>').addClass('text-muted').text('None in this window').appendTo($group);
	}
	const hidden = ops.filter(op => callerTable.hiddenOps.has(op)).length;
	$('#callerOpSummary').text(hidden === 0 ? 'All operations' : hidden + ' hidden');
}

// The row without its hidden operations: their counts come off its totals and commands. null if nothing is left.
function withShownOps(r) {
	const hidden = Object.keys(r.ops || {}).filter(op => callerTable.hiddenOps.has(op));
	if (hidden.length === 0) {
		return r;
	}
	const subtract = (from, c) => {
		const left = { ...from };
		Object.keys(left).forEach(field => left[field] -= c[field]);
		return left;
	};
	let totals = r.totals;
	const ops = { ...r.ops };
	const opCommands = { ...(r.opCommands || {}) };
	const commands = { ...(r.commands || {}) };
	hidden.forEach(op => {
		totals = subtract(totals, r.ops[op]);
		Object.keys(opCommands[op] || {}).forEach(command => commands[command] = subtract(commands[command], opCommands[op][command]));
		delete ops[op];
		delete opCommands[op];
	});
	if (Object.values(totals).every(v => v === 0)) {
		return null;
	}
	return { ...r, totals, ops, opCommands, commands };
}

function renderCallerHead() {
	const $row = $('<tr>');
	shownCallerColumns().forEach(col => {
		const sorted = callerTable.sortKey === col.key;
		const icon = sorted ? (callerTable.descending ? 'fa-sort-down' : 'fa-sort-up') : 'fa-sort';
		$('<th>')
			.css({ cursor: 'pointer', 'user-select': 'none' })
			.attr('aria-sort', sorted ? (callerTable.descending ? 'descending' : 'ascending') : 'none')
			// the label may wrap, but the icon stays with its last word
			.text(col.label + '\u00a0')
			.append($('<i>').addClass('fas ' + icon).css('opacity', sorted ? 1 : 0.35))
			.on('click', () => {
				if (callerTable.sortKey === col.key) {
					callerTable.descending = !callerTable.descending;
				}
				else {
					callerTable.sortKey = col.key;
					// names read best A to Z, numbers biggest first
					callerTable.descending = !col.text;
				}
				renderCallerStats();
			})
			.appendTo($row);
	});
	$('<th>').appendTo($row); // timeout actions
	$('#callerStatsHead').empty().append($row);
}

function renderCallerStats() {
	renderCallerHead();
	const view = callerTable.view;
	const $body = $('#callerStatsBody').empty();
	$('#callerSince').text(view && view.since ? 'From ' + new Date(view.since).toLocaleString() : '');
	const all = ((view && view.rows) || []).map(withShownOps).filter(r => r);
	const totalP4Ms = all.reduce((sum, r) => sum + r.totals.p4Ms, 0);
	all.forEach(r => r.share = totalP4Ms > 0 ? 100 * r.totals.p4Ms / totalP4Ms : null);

	const channels = new Set(checkedChannels());
	const userMatches = wildcardMatcher($('#callerUserFilter').val() || '');
	const agentMatches = wildcardMatcher($('#callerAgentFilter').val() || '');
	const rows = all.filter(r => channels.has(r.channel) && userMatches(r.user) && agentMatches(r.agent));

	const col = CALLER_COLUMNS.find(c => c.key === callerTable.sortKey);
	const direction = callerTable.descending ? -1 : 1;
	const order = (a, b) => {
		const va = col.value(a), vb = col.value(b);
		// numeric so that "10 users" sorts after "2 users"
		const byColumn = col.text ? String(va).localeCompare(String(vb), undefined, { numeric: true }) : (va || 0) - (vb || 0);
		return direction * byColumn || b.totals.p4Ms - a.totals.p4Ms;
	};
	rows.sort(order);

	$('#callerShown').text(all.length === 0 ? '' : `Showing ${rows.length} of ${all.length}`);
	const columns = shownCallerColumns();
	if (rows.length === 0) {
		$('<tr>').append($('<td>').attr('colspan', columns.length + 1).addClass('text-muted')
			.text(all.length === 0 ? 'Nothing recorded in this window.' : 'No callers match the filter.')).appendTo($body);
		return;
	}

	if ($('#callerGroupByAgent').prop('checked')) {
		agentGroups(rows).sort(order).forEach(g => {
			const open = callerTable.expandedAgents.has(g.agent);
			$body.append(agentRow(g, open));
			if (open) {
				// already in sort order, as rows was sorted before grouping
				g.members.forEach(r => appendCallerRow($body, r, true));
			}
		});
	}
	else {
		rows.forEach(r => appendCallerRow($body, r, false));
	}

	// Totals for the rows shown
	const sum = field => rows.reduce((total, r) => total + r.totals[field], 0);
	const shownP4Ms = sum('p4Ms');
	const totals = {
		channel: 'Total', user: '', agent: '',
		requests: sum('requests'), requestMs: formatMs(sum('requestMs')), requestFailures: sum('requestFailures'),
		p4Commands: sum('p4Commands'), p4Ms: formatMs(shownP4Ms),
		share: totalP4Ms > 0 ? (100 * shownP4Ms / totalP4Ms).toFixed(1) + '%' : '',
		p4Failures: sum('p4Failures'), lastSeen: ''
	};
	const $total = $('<tr>').addClass('caller-row').css('font-weight', 'bold');
	// 'Total' goes in the first column shown, whichever it is
	columns.forEach((c, index) => $('<td>').text(index === 0 ? 'Total' : totals[c.key]).appendTo($total));
	$('<td>').appendTo($total);
	$body.append($total);
}

// One caller's row, then its timeout editor if open, then its breakdown (shown once clicked). nested indents it
// under its agent's row.
function appendCallerRow($body, r, nested) {
	const key = callerRowKey(r);
	const columns = shownCallerColumns();
	const $row = $('<tr>').addClass('caller-row').css('cursor', 'pointer');
	// rows that stand for many people rather than one, greyed out so they don't read as a user
	const groupTooltip = isSharedWebRow(r)
		? 'Every signed-in user\'s page loads and dashboard refreshes, counted together rather than per user. ' +
			'Only reads that ran no p4 commands land here. Anything a user does (pause, skip, reconsider, ...) ' +
			'or any read that ran p4 (e.g. Track Change) is counted under that user\'s own row.'
		: r.channel === 'web' && !r.user
			? 'Requests from people who were not signed in, e.g. the branch map preview page. ' +
				'There is no user to put them down to, so they are counted together here, p4 commands included.'
			: null;
	if (groupTooltip) {
		$row.addClass('text-muted').css('font-style', 'italic').attr('title', groupTooltip);
	}
	columns.forEach((c, index) => {
		const v = c.value(r);
		const $td = $('<td>').text(c.show ? c.show(v, r) : v).appendTo($row);
		if (nested && index === 0) {
			$td.css('padding-left', '2em');
		}
	});
	$row.append(timeoutCell(r, key));

	const $cell = $('<td>').attr('colspan', columns.length + 1).append(callerBreakdown(r));
	const $detail = $('<tr>').append($cell).toggle(callerTable.expanded.has(key));
	$row.on('click', () => {
		$detail.toggle();
		if (callerTable.expanded.has(key)) callerTable.expanded.delete(key);
		else callerTable.expanded.add(key);
	});
	$body.append($row);
	if (callerTable.timingOut === key) {
		$body.append(timeoutEditor(r));
	}
	$body.append($detail);
}

// One row per agent name, whatever the channel, summing its callers' rows. Rows with no agent go together under ''.
function agentGroups(rows) {
	const byAgent = new Map();
	rows.forEach(r => {
		if (!byAgent.has(r.agent)) byAgent.set(r.agent, []);
		byAgent.get(r.agent).push(r);
	});
	return [...byAgent].map(([agent, members]) => {
		const totals = {};
		Object.keys(members[0].totals).forEach(field => totals[field] = members.reduce((sum, m) => sum + m.totals[field], 0));
		const shares = members.filter(m => m.share !== null);
		return {
			agent, members, totals,
			channel: [...new Set(members.map(m => m.channel))].join(', '),
			// rows, not people: core, (not signed in) and the dashboard refresh row aren't one user each
			user: members.length + (members.length === 1 ? ' caller' : ' callers'),
			share: shares.length > 0 ? shares.reduce((sum, m) => sum + m.share, 0) : null,
			lastSeen: Math.max(...members.map(m => m.lastSeen || 0)) || null
		};
	});
}

// An agent's row: click to show or hide its callers under it
function agentRow(g, open) {
	const $row = $('<tr>').addClass('caller-row').css({ cursor: 'pointer', 'font-weight': 'bold' })
		.on('click', () => {
			if (open) callerTable.expandedAgents.delete(g.agent);
			else callerTable.expandedAgents.add(g.agent);
			renderCallerStats();
		});
	shownCallerColumns().forEach((c, index) => {
		const v = c.value(g);
		const $td = $('<td>').appendTo($row);
		if (index === 0) {
			$('<i>').addClass('fas ' + (open ? 'fa-caret-down' : 'fa-caret-right')).css({ width: '1em', 'margin-right': '0.3em' }).appendTo($td);
		}
		if (c.key === 'agent' && !v) {
			$('<span>').addClass('text-muted').text('(no agent)').appendTo($td);
		}
		else {
			$td.append(document.createTextNode(c.show ? c.show(v, g) : v));
		}
	});
	$('<td>').appendTo($row); // timeouts are set on the callers' rows
	return $row;
}

function loadCallerStats() {
	$.get('/api/admin/caller-stats?window=' + encodeURIComponent($('#callerWindow').val()))
		.done(data => {
			callerTable.view = data;
			buildOpMenu();
			renderCallerStats();
		})
		.fail(xhr => showAdminMessage('Failed to load caller activity: ' + (xhr.responseText || xhr.statusText), true));
}

// Caller timeouts: an agent on one gets 429s for its Bearer-token requests (see src/robo/caller-timeouts.ts)
function renderCallerTimeouts(list) {
	callerTable.timeouts = list || [];
	renderCallerStats();
	$('#callerTimeoutsCount').text('(' + callerTable.timeouts.length + ' active)');
	const $body = $('#callerTimeoutsBody').empty();
	if (!list || list.length === 0) {
		$('<tr>').append($('<td colspan="7">').addClass('text-muted').text('No agent is timed out.')).appendTo($body);
	}
	(list || []).forEach(t => {
		const $row = $('<tr>');
		$('<td>').text(t.user || '(any user)').toggleClass('text-muted', !t.user).appendTo($row);
		$('<td>').text(t.agent || '(any agent)').toggleClass('text-muted', !t.agent).appendTo($row);
		$('<td>').text(t.until ? new Date(t.until).toLocaleString() : 'Permanent').appendTo($row);
		$('<td>').text(t.reason).appendTo($row);
		$('<td>').text(t.by).appendTo($row);
		$('<td>').text(new Date(t.at).toLocaleString()).appendTo($row);
		$('<td>').append($('<button>').addClass('btn btn-sm btn-secondary').text('Lift')
			.on('click', () => liftCallerTimeout(t.user, t.agent))).appendTo($row);
		$body.append($row);
	});
	$body.append(addTimeoutRow());
}

// The last row of the timeouts table: for a timeout no activity row offers, e.g. an agent whoever runs it
function addTimeoutRow() {
	const $cell = $('<td colspan="7">');
	// what is typed lives in callerTable.addDraft, so a re-render (e.g. after a refused set) keeps it
	const draft = callerTable.addDraft;
	if (!draft) {
		$('<button>').addClass('btn btn-sm btn-outline-danger').text('Add timeout...')
			.on('click', () => {
				callerTable.addDraft = newTimeoutDraft({ user: '', agent: '' });
				renderCallerTimeouts(callerTable.timeouts);
				$('#callerTimeoutsBody input[type="text"]').first().focus();
			})
			.appendTo($cell);
		return $('<tr>').append($cell);
	}
	const $form = $('<div>').addClass('form-inline').appendTo($cell);
	const field = (name, placeholder) => $('<input type="text">').attr('placeholder', placeholder).val(draft[name])
		.addClass('form-control form-control-sm').css('margin-right', '1em').on('input', function () { draft[name] = $(this).val(); });
	$form.append($('<label>').css('margin-right', '0.5em').text('User'), field('user', '(any user) e.g. *.contractor'),
		$('<label>').css('margin-right', '0.5em').text('Agent'), field('agent', '(any agent) e.g. claude*'),
		$('<span>').css('margin-right', '0.5em').text('for'), durationControls(draft));
	$('<button>').addClass('btn btn-sm btn-danger').css('margin-right', '0.5em').text('Time out')
		.on('click', () => {
			const user = draft.user.trim(), agent = draft.agent.trim();
			if (coversEveryName(user) && coversEveryName(agent)) {
				showAdminMessage('Give a user, an agent or both: a timeout cannot cover every agent of every user.', true);
				return;
			}
			applyCallerTimeout(user, agent, draft, () => callerTable.addDraft = null);
		})
		.appendTo($form);
	$('<button>').addClass('btn btn-sm btn-secondary').text('Cancel')
		.on('click', () => {
			callerTable.addDraft = null;
			renderCallerTimeouts(callerTable.timeouts);
		})
		.appendTo($form);
	return $('<tr>').append($cell);
}

// As set() in caller-timeouts.ts: a blank, or only * and ? with a *, covers every name
const coversEveryName = pattern => pattern === '' || (/^[*?]+$/.test(pattern) && pattern.includes('*'));

function newTimeoutDraft(fields) {
	return { ...fields, amount: '1', unit: '60', reason: '' };
}

// Duration (minutes, hours, days or permanent) and reason, for both ways of setting a timeout, kept in the draft
function durationControls(draft) {
	const $amount = $('<input type="number" min="1">').val(draft.amount).prop('disabled', draft.unit === 'permanent')
		.addClass('form-control form-control-sm').css({ width: '5rem', 'margin-right': '0.3em' })
		.on('input', () => draft.amount = $amount.val());
	const $unit = $('<select>').addClass('form-control form-control-sm').css('margin-right', '1em');
	[['1', 'minutes'], ['60', 'hours'], ['1440', 'days'], ['permanent', 'permanent']].forEach(([value, label]) =>
		$('<option>').attr('value', value).text(label).appendTo($unit));
	$unit.val(draft.unit).on('change', () => {
		draft.unit = $unit.val();
		$amount.prop('disabled', draft.unit === 'permanent');
	});
	const $reason = $('<input type="text" placeholder="reason (the agent is told this)">').val(draft.reason)
		.addClass('form-control form-control-sm').css({ width: '20rem', 'margin-right': '1em' })
		.on('input', () => draft.reason = $reason.val());
	return $([$amount[0], $unit[0], $reason[0]]);
}

const draftMinutes = draft => draft.unit === 'permanent' ? null : Number(draft.amount) * Number(draft.unit);

function loadCallerTimeouts() {
	$.get('/api/admin/caller-timeouts')
		.done(data => renderCallerTimeouts(data))
		.fail(xhr => showAdminMessage('Failed to load caller timeouts: ' + (xhr.responseText || xhr.statusText), true));
}

const describeTarget = (user, agent) =>
	!user ? 'agent ' + agent + ' (any user)' : agent ? user + ' (agent ' + agent + ')' : user + ' (any agent)';

// A timeout's user or agent pattern against a name, as patternMatches in caller-timeouts.ts: the whole name, case
// ignored, * any run of characters, ? any one, '' any name. Goes back only to the last *, so it is never slow.
function patternMatches(pattern, name) {
	if (!pattern) return true;
	const p = pattern.toLowerCase(), n = name.toLowerCase();
	let pi = 0, ni = 0, star = -1, starNi = 0;
	while (ni < n.length) {
		if (pi < p.length && (p[pi] === '?' || p[pi] === n[ni])) { ++pi; ++ni; }
		else if (pi < p.length && p[pi] === '*') { star = pi++; starNi = ni; }
		else if (star >= 0) { pi = star + 1; ni = ++starNi; }
		else return false;
	}
	while (pi < p.length && p[pi] === '*') ++pi;
	return pi === p.length;
}

// The timeout refusing this row's requests, chosen as activeTimeout in caller-timeouts.ts does: the permanent one,
// else the one that runs longest
function rowTimeout(r) {
	const now = Date.now();
	let found;
	callerTable.timeouts.forEach(t => {
		if ((t.until === null || Date.parse(t.until) > now) && patternMatches(t.user, r.user) && patternMatches(t.agent, r.agent) &&
			(!found || t.until === null || (found.until !== null && Date.parse(t.until) > Date.parse(found.until)))) {
			found = t;
		}
	});
	return found;
}

// Only agents (api and mcp: a Bearer token) can be timed out
function timeoutCell(r, key) {
	const $td = $('<td>').addClass('caller-timeout').on('click', e => e.stopPropagation());
	if ((r.channel !== 'api' && r.channel !== 'mcp') || !r.user) {
		return $td;
	}
	const timeout = rowTimeout(r);
	if (timeout) {
		const $line = $('<div>').css('white-space', 'nowrap').appendTo($td);
		$('<span>').addClass('badge badge-danger').css('margin-right', '0.5em')
			.text('Timed out')
			.attr('title', 'Set by ' + timeout.by + ' on ' + describeTarget(timeout.user, timeout.agent))
			.appendTo($line);
		$('<button>').addClass('btn btn-sm btn-secondary').text('Lift')
			.on('click', () => liftCallerTimeout(timeout.user, timeout.agent)).appendTo($line);
		// under the badge rather than in it, so the column stays narrow
		const $notes = $('<div>').addClass('text-muted').css('font-size', '0.85em').appendTo($td);
		$('<div>').text(timeout.until ? 'until ' + new Date(timeout.until).toLocaleString() : 'permanently').appendTo($notes);
		if (timeout.reason) {
			$('<div>').text(timeout.reason).appendTo($notes);
		}
		return $td;
	}
	$('<button>').addClass('btn btn-sm btn-outline-danger').text('Time out')
		.on('click', () => {
			const opening = callerTable.timingOut !== key;
			callerTable.timingOut = opening ? key : null;
			// with no agent name, all of the user's agents is the only choice
			callerTable.rowDraft = opening ? newTimeoutDraft({ all: !r.agent }) : null;
			renderCallerStats();
		})
		.appendTo($td);
	return $td;
}

// Opened under the row by its Time out button; what is typed lives in callerTable.rowDraft, so a re-render keeps it
function timeoutEditor(r) {
	const draft = callerTable.rowDraft;
	const $form = $('<div>').addClass('form-inline');
	const $all = $('<input type="checkbox">').prop('checked', draft.all).prop('disabled', !r.agent)
		.on('change', () => draft.all = $all.prop('checked'));
	const $allLabel = $('<label>').css('margin-right', '1em')
		.attr('title', 'An agent picks its own name, so a timeout on one name can be got round by changing it')
		.append($all, document.createTextNode(' all of ' + r.user + '\'s agents'));

	$form.append($('<span>').css('margin-right', '0.5em').text('Time out ' + (r.agent ? r.agent + ' (' + r.user + ')' : r.user) + ' for'),
		durationControls(draft), $allLabel);
	$('<button>').addClass('btn btn-sm btn-danger').css('margin-right', '0.5em').text('Time out')
		.on('click', () => applyCallerTimeout(r.user, draft.all ? '' : r.agent, draft, () => {
			callerTable.timingOut = null;
			callerTable.rowDraft = null;
		}))
		.appendTo($form);
	$('<button>').addClass('btn btn-sm btn-secondary').text('Cancel')
		.on('click', () => {
			callerTable.timingOut = null;
			callerTable.rowDraft = null;
			renderCallerStats();
		})
		.appendTo($form);
	return $('<tr>').append($('<td>').attr('colspan', shownCallerColumns().length + 1).append($form));
}

// done runs once the timeout is set, to close the form it came from
function applyCallerTimeout(user, agent, draft, done) {
	const minutes = draftMinutes(draft);
	const params = { user, agent, reason: draft.reason };
	if (minutes === null) {
		params.permanent = 'true';
	}
	else {
		params.minutes = minutes;
	}
	const who = describeTarget(user, agent);
	$.post('/api/admin/caller-timeouts?' + $.param(params))
		.done(data => {
			showAdminMessage('Timed out ' + who + '.', false);
			done();
			renderCallerTimeouts(data && data.data);
		})
		.fail(xhr => {
			showAdminMessage('Could not time out ' + who + ': ' + (xhr.responseText || xhr.statusText), true);
			loadCallerTimeouts();
		});
}

async function liftCallerTimeout(user, agent) {
	if (!await confirmAsync('Lift the timeout on ' + describeTarget(user, agent) + '?', {okLabel: 'Lift'})) {
		return;
	}
	$.post('/api/admin/caller-timeouts/lift?' + $.param({ user, agent }))
		.done(data => {
			showAdminMessage('Lifted the timeout on ' + describeTarget(user, agent) + '.', false);
			renderCallerTimeouts(data && data.data);
		})
		.fail(xhr => {
			// e.g. it ran out, or another admin lifted it, since the page loaded
			showAdminMessage('Could not lift the timeout: ' + (xhr.responseText || xhr.statusText), true);
			loadCallerTimeouts();
		});
}

// Agent allowlist: the write actions each user's agents may take (see src/robo/agent-allowlist.ts)
const allowlist = {
	entries: [],
	actions: [],
	// the row being edited: {user, actions: Set, isNew}, kept across a re-render
	draft: null
};

function renderAllowlist(data) {
	if (data) {
		allowlist.entries = data.entries || [];
		allowlist.actions = data.actions || [];
		// a change's answer comes from the bot process, which doesn't say; only the list's GET does
		if (data.enabled !== undefined) {
			$('#allowlistDisabled').toggle(!data.enabled);
		}
	}
	const $body = $('#allowlistBody').empty();
	const draft = allowlist.draft;
	// users with no entry of their own
	const $defaults = $('<tr>').addClass('text-muted');
	$('<td>').append($('<em>').text('everyone else')).appendTo($defaults);
	$('<td>').text(defaultActions().join(', ')).appendTo($defaults);
	$('<td colspan="3">').text('the defaults').appendTo($defaults);
	$body.append($defaults);
	allowlist.entries.forEach(e => {
		if (draft && !draft.isNew && draft.user.toLowerCase() === e.user.toLowerCase()) {
			$body.append(allowlistEditor());
			return;
		}
		const $row = $('<tr>');
		$('<td>').text(e.user).appendTo($row);
		$('<td>').text(e.actions.length ? e.actions.join(', ') : '(none)').toggleClass('text-muted', !e.actions.length).appendTo($row);
		$('<td>').text(e.by).appendTo($row);
		$('<td>').text(new Date(e.at).toLocaleString()).appendTo($row);
		$('<td>').css('white-space', 'nowrap').append(
			$('<button>').addClass('btn btn-sm btn-secondary').css('margin-right', '0.5em').text('Edit')
				.on('click', () => {
					// an action the server no longer offers has no checkbox, so it is dropped on save
					const known = new Set(allowlist.actions.map(a => a.action));
					allowlist.draft = { user: e.user, actions: new Set(e.actions.filter(a => known.has(a))), isNew: false };
					renderAllowlist();
				}),
			$('<button>').addClass('btn btn-sm btn-outline-danger').text('Reset to defaults')
				.on('click', () => resetAllowlistUser(e.user))
		).appendTo($row);
		$body.append($row);
	});
	if (draft && draft.isNew) {
		$body.append(allowlistEditor());
	}
	else if (!draft) {
		$('<tr>').append($('<td colspan="5">').append($('<button>').addClass('btn btn-sm btn-outline-primary').text('Add user...')
			.on('click', () => {
				allowlist.draft = { user: '', actions: new Set(defaultActions()), isNew: true };
				renderAllowlist();
				$('#allowlistBody input[type="text"]').first().focus();
			}))).appendTo($body);
	}
}

// A row with a checkbox per action, grouped as the server lists them
function allowlistEditor() {
	const draft = allowlist.draft;
	const $cell = $('<td colspan="5">');
	if (draft.isNew) {
		$('<div>').addClass('form-inline').css('margin-bottom', '0.5em').append(
			$('<label>').css('margin-right', '0.5em').text('User'),
			$('<input type="text">').addClass('form-control form-control-sm').css('margin-right', '0.5em').attr('placeholder', 'e.g. jane.doe').val(draft.user)
				.on('input', function () { draft.user = $(this).val(); }),
			$('<small>').addClass('text-muted').text('the name whoami shows for the agent')
		).appendTo($cell);
	}
	else {
		$('<strong>').text(draft.user).appendTo($('<div>').css('margin-bottom', '0.5em').appendTo($cell));
	}
	// ticks or unticks these actions and redraws
	const tickOnly = (actions, on) => {
		actions.forEach(a => on ? draft.actions.add(a.action) : draft.actions.delete(a.action));
		renderAllowlist();
	};
	const smallButton = (text, onClick) => $('<button>').addClass('btn btn-sm btn-link').css('padding', '0 0.4em').text(text).on('click', onClick);
	$('<div>').css('margin-bottom', '0.5em').append(
		$('<span>').addClass('text-muted').text('Everything:'),
		smallButton('All', () => tickOnly(allowlist.actions, true)),
		smallButton('None', () => tickOnly(allowlist.actions, false)),
		smallButton('Defaults', () => {
			draft.actions = new Set(defaultActions());
			renderAllowlist();
		})
	).appendTo($cell);
	const groups = new Map();
	allowlist.actions.forEach(a => {
		if (!groups.has(a.group)) groups.set(a.group, []);
		groups.get(a.group).push(a);
	});
	groups.forEach((actions, group) => {
		const $group = $('<div>').css('margin-bottom', '0.5em').appendTo($cell);
		$('<div>').append(
			$('<span>').addClass('text-muted').text(group),
			smallButton('All', () => tickOnly(actions, true)),
			smallButton('None', () => tickOnly(actions, false))
		).appendTo($group);
		actions.forEach(a => {
			const $box = $('<input type="checkbox">').css('margin-right', '0.3em').prop('checked', draft.actions.has(a.action))
				.on('change', function () {
					if ($(this).prop('checked')) draft.actions.add(a.action);
					else draft.actions.delete(a.action);
				});
			const $label = $('<label>').css('margin-right', '1.2em').attr('title', a.description).append($box, document.createTextNode(a.action.replace(/^(node|edge)_op:/, '')));
			if (a.privileged) {
				$('<span>').addClass('badge badge-warning').css('margin-left', '0.3em').attr('title', 'also needs the privileged tag').text('privileged').appendTo($label);
			}
			if (a.byDefault) {
				$('<span>').addClass('badge badge-secondary').css('margin-left', '0.3em').text('default').appendTo($label);
			}
			$label.appendTo($group);
		});
	});
	$('<button>').addClass('btn btn-sm btn-primary').css('margin-right', '0.5em').text('Save')
		.on('click', () => {
			const user = draft.user.trim();
			if (!user) {
				showAdminMessage('Give a user.', true);
				return;
			}
			if (draft.isNew && allowlist.entries.some(e => e.user.toLowerCase() === user.toLowerCase())) {
				showAdminMessage(user + ' is already listed: use Edit on their row.', true);
				return;
			}
			setAllowlist(user, [...draft.actions], () => allowlist.draft = null);
		})
		.appendTo($cell);
	$('<button>').addClass('btn btn-sm btn-secondary').text('Cancel')
		.on('click', () => {
			allowlist.draft = null;
			renderAllowlist();
		})
		.appendTo($cell);
	return $('<tr>').append($cell);
}

function loadAllowlist() {
	$.get('/api/admin/agent-allowlist')
		.done(data => renderAllowlist(data))
		.fail(xhr => showAdminMessage('Failed to load the agent allowlist: ' + (xhr.responseText || xhr.statusText), true));
}

const defaultActions = () => allowlist.actions.filter(a => a.byDefault).map(a => a.action);

// actions null resets the user to the defaults
function setAllowlist(user, actions, done) {
	const params = actions === null ? { user, reset: 'true' } : { user, actions: actions.join(',') };
	$.post('/api/admin/agent-allowlist?' + $.param(params))
		.done(data => {
			showAdminMessage(actions === null ? user + "'s agents are back to the defaults." : 'Saved the allowed actions for ' + user + '.', false);
			done();
			renderAllowlist(data && data.data);
		})
		.fail(xhr => showAdminMessage('Could not change the allowlist for ' + user + ': ' + (xhr.responseText || xhr.statusText), true));
}

async function resetAllowlistUser(user) {
	if (!await confirmAsync('Give ' + user + "'s agents the default actions instead of their own list?", {okLabel: 'Reset'})) {
		return;
	}
	setAllowlist(user, null, () => {});
}

$(function() {
	loadAllowlist();
	loadTweakables();
	loadBackoutLog();
	loadCollisionLog();
	// before the first load, which filters on it
	buildChannelMenu();
	buildColumnMenu();
	loadCallerStats();
	loadCallerTimeouts();
	$('#callerWindow').on('change', loadCallerStats);
	$('#callerRefresh').on('click', loadCallerStats);
	$('#callerChannels').on('change', 'input', function () {
		// at least one channel stays on, otherwise there is nothing to show
		if (checkedChannels().length === 0) {
			$(this).prop('checked', true);
			return;
		}
		updateChannelSummary();
		renderCallerStats();
	});
	$('#callerChannels').on('click', '.level-shortcut', function (e) {
		e.preventDefault();
		const wanted = $(this).attr('data-channels').split(',');
		$('#callerChannels input').each(function () { $(this).prop('checked', wanted.includes($(this).val())); });
		updateChannelSummary();
		renderCallerStats();
	});
	$('#callerColumns').on('change', 'input', function () {
		const key = $(this).val();
		if ($(this).prop('checked')) {
			callerTable.shownColumns.add(key);
		}
		// at least one column stays on, otherwise there is nothing to show
		else if (callerTable.shownColumns.size > 1) {
			callerTable.shownColumns.delete(key);
		}
		else {
			$(this).prop('checked', true);
			return;
		}
		updateColumnSummary();
		renderCallerStats();
	});
	$('#callerOps').on('change', 'input', function () {
		if ($(this).prop('checked')) callerTable.hiddenOps.delete($(this).val());
		else callerTable.hiddenOps.add($(this).val());
		buildOpMenu();
		renderCallerStats();
	});
	$(document).on('click', e => {
		['#callerChannelMenu', '#callerColumnMenu', '#callerOpMenu'].forEach(menu => {
			if (!$(e.target).closest(menu).length) $(menu).removeAttr('open');
		});
	});
	$(document).on('keydown', e => {
		if (e.key === 'Escape') $('#callerChannelMenu, #callerColumnMenu, #callerOpMenu').removeAttr('open');
	});
	$('#callerUserFilter, #callerAgentFilter').on('input', renderCallerStats);
	$('#callerGroupByAgent').on('change', renderCallerStats);
});
