// node:internal/modules/typescript: TypeScript's types stripped from code.
'use strict';

function stripTypeScriptTypes() {
  throw internal.codeError(Error, 'ERR_NO_TYPESCRIPT', 'Node.js is not compiled with TypeScript support');
}

module.exports = { stripTypeScriptTypes };
