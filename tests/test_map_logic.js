'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const js = fs.readFileSync('scripts/dev/vctl-map.js', 'utf8');
const context = {
  document: { hidden: true, getElementById: () => ({ getContext: () => ({}) }) },
  window: { addEventListener() {} }, setInterval() {},
};
vm.createContext(context);
vm.runInContext(js, context);
const pose = { x: 2, y: 3, th: 0, v: 1 };
const entry = { state: 'fresh', pose, age_ms: 20 };
assert.equal(context.mapPose(entry, 279).state, 'fresh');
assert.equal(context.mapPose(entry, 279).pose, pose);  // No extrapolation.
assert.equal(context.mapPose(entry, 280).state, 'stale');
assert.equal(context.mapPose({ state: 'unknown' }, 1000).state, 'unknown');
assert.equal(context.mapPose({ state: 'stale' }, 0).state, 'stale');
console.log('map JS: fresh, stale/disconnected and unknown; no pose extrapolation (mock DOM)');
