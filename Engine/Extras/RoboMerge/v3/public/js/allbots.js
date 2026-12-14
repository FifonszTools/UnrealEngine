// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
"use strict"

var data = undefined;
var botSelector = new BotSelector('allBotsBotselect', 'checkboxes');
var botAliases = new Map();
// graph node ids the user has hidden; ids not in the current graph are kept for when they come back
var hiddenNodes = new Set();

// Called once the DOM is ready, with the /api/branches response
function initAllBots(requestData)
{
    data = requestData;
    botAliases = new Map([...data.botStates].map(([botName, botState]) => [botName, botState.aliases || []]));

    const hide = location.search.match(/hide=([^&]*)/);
    hiddenNodes = new Set(hide ? hide[1].split(',').filter(id => id) : []);

    const bots = location.search.match(/bots=([^&]*)/);
    const allBots = getAllBots(data.branches);
    populateControlPanel(bots ? bots[1].split(',') : [], Array.from(allBots));

    if (location.search.match(/reload/i))
    {
        document.getElementById('controlpanel').open = true;
    }

    controlPanelChanged();
}

function setNodeHidden(id, hidden)
{
    if (hidden)
    {
        hiddenNodes.add(id);
    }
    else
    {
        hiddenNodes.delete(id);
    }
    controlPanelChanged();
}

function showAllNodes()
{
    hiddenNodes.clear();
    controlPanelChanged();
}

// Fills the control panel's node list and the hidden-nodes line above the graph
function updateNodeList(nodes)
{
    // a name more than one node has gets its bots added, e.g. 'Main (FORTNITE)'
    const counts = new Map();
    nodes.forEach(node => counts.set(node.name, (counts.get(node.name) || 0) + 1));
    const sorted = nodes.map(node => ({ ...node, name: counts.get(node.name) > 1 ? `${node.name} (${node.bots.join(', ')})` : node.name }))
        .sort((a, b) => a.name.localeCompare(b.name));

    const $list = $('#nodeList').empty();
    for (const node of sorted)
    {
        const $box = $('<input type="checkbox" class="form-check-input">')
            .attr('id', 'node_' + node.id)
            .prop('checked', !hiddenNodes.has(node.id))
            .on('change', function() { setNodeHidden(node.id, !this.checked); });
        const $label = $('<label>').attr('for', 'node_' + node.id).attr('title', node.tooltip).text(node.name);
        $('<div class="form-check">').append($box, $label).appendTo($list);
    }

    const $note = $('#hiddenNodesNote').empty();
    const hidden = sorted.filter(node => hiddenNodes.has(node.id));
    if (hidden.length === 0)
    {
        $note.text('Shift-click a node to hide it.');
        return;
    }
    $note.append('Hidden: ');
    hidden.forEach((node, i) => {
        if (i > 0) $note.append(', ');
        $('<a href="#">').text(node.name).attr('title', 'Show ' + node.name)
            .on('click', e => { e.preventDefault(); setNodeHidden(node.id, false); })
            .appendTo($note);
    });
    $note.append(' (');
    $('<a href="#">').text('show all').on('click', e => { e.preventDefault(); showAllNodes(); }).appendTo($note);
    $note.append(')');
}

function updateLink()
{
    let a = document.getElementById("share-url");
    if (a === undefined) return;

    let url = createUrlFromParameters(false);

    a.href = url;

    if (url.length > 32)
    {
        a.textContent = url.substring(0, 29) + "...";
    }
    else
    {
        a.textContent = url;
    }
    
    a.title = url;
}

function populateControlPanel(bots, allBots)
{
    const option = parseOptions(location.search);

    let hideDisconnected = document.getElementById('hideDisconnected');
    hideDisconnected.checked = option.hideDisconnected;
    hideDisconnected.addEventListener('change', controlPanelChanged);

    let showFiltered = document.getElementById('showFiltered');
    showFiltered.checked = option.showFiltered;
    showFiltered.addEventListener('change', controlPanelChanged);

    let showGroups = document.getElementById('showGroups');
    showGroups.checked = option.showGroups;
    showGroups.addEventListener('change', controlPanelChanged);
    
    let showOnlyForced = document.getElementById('showOnlyForced');
    showOnlyForced.checked = option.showOnlyForced;
    showOnlyForced.addEventListener('change', controlPanelChanged);

    botSelector.botselectInit(bots, allBots, controlPanelChanged)
    updateLink()
}

function controlPanelChanged()
{
    if (data === undefined ) return;
	
	let options = new FlowOptions();
    
    const hideDisconnected = document.getElementById('hideDisconnected');
	options.hideDisconnected = hideDisconnected.checked;

    const showFiltered = document.getElementById('showFiltered');
    options.showFiltered = showFiltered.checked;

    const showGroups = document.getElementById('showGroups');
    options.showGroups = showGroups.checked;

    const showOnlyForced = document.getElementById('showOnlyForced');
	options.showOnlyForced = showOnlyForced.checked;

    let selectedBots = botSelector.getBotsSelection();

	$('#graph').html("");
	$('#graph').append(showFlowGraph(
        data.branches,
        { botNames: selectedBots, aliases: botAliases, hiddenNodes, ...options,
          onGraphNodes: updateNodeList, onNodeClick: (id, e) => { if (e.shiftKey) setNodeHidden(id, true); } },
        false)
    );
    updateLink()   
}

function clearBotsSelection()
{
    botSelector.clearBotsSelection();

    controlPanelChanged();
}

function createUrlFromParameters(reload)
{
    if (data === undefined ) return;
	
    let args = [];

    const hideDisconnected = document.getElementById('hideDisconnected');
	if (hideDisconnected.checked)
    {
        args.push("hideDisconnected");
    }

    const showFiltered = document.getElementById('showFiltered');
    if (showFiltered.checked)
    {
        args.push("showFiltered");
    }

    const showGroups = document.getElementById('showGroups');
    if (showGroups.checked)
    {
        args.push("showGroups");
    }

    const showOnlyForced = document.getElementById('showOnlyForced');
    if (showOnlyForced.checked)
    {
        args.push("showOnlyForced");
    }

    let selectedBots = botSelector.getBotsSelection();
    if(selectedBots.length > 0)
    {
        args.push(`bots=${selectedBots.join(",")}`);
    }

    if (hiddenNodes.size > 0)
    {
        args.push(`hide=${[...hiddenNodes].join(",")}`);
    }

    if (reload)
    {
        args.push("reload");
    }

    let url = `${window.location.origin}${window.location.pathname}`;

    if (args.length > 0)
    {
        url += `?${args.join('&')}`;
    }

    return url;
}

function reloadData()
{
    let url = createUrlFromParameters(true);
    window.location.href = url;
}

function copyURL()
{
    let url = createUrlFromParameters(false);
    navigator.clipboard.writeText(url);
}