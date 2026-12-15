// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

var mongoose = require('mongoose');

/**
 * Caller timeouts: one record holding the whole list, so each save replaces it in one write
 */
var callerTimeoutsSchema = new mongoose.Schema({
  name: { type: String, index: true },
  timeouts: [ {} ]
});

module.exports = mongoose.model('CallerTimeouts', callerTimeoutsSchema);
