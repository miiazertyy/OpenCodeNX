// node:internal/v8/startup_snapshot — no startup snapshots are built here.
'use strict';

module.exports = {
  namespace: {
    isBuildingSnapshot() { return 0; },   // Node reads it off a Uint8Array
    addSerializeCallback() {},
    addDeserializeCallback() {},
    setDeserializeMainFunction() {},
  },
  isBuildingSnapshot() { return false; },
  runDeserializeCallbacks() {},
  throwIfBuildingSnapshot() {},
};
