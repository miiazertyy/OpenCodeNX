// node:internal/v8/startup_snapshot — no startup snapshots are built here.
'use strict';

module.exports = {
  namespace: {
    isBuildingSnapshot() { return false; },
    addSerializeCallback() {},
    addDeserializeCallback() {},
    setDeserializeMainFunction() {},
  },
  isBuildingSnapshot() { return false; },
  runDeserializeCallbacks() {},
  throwIfBuildingSnapshot() {},
};
