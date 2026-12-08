// node:internal/options — getOptionValue: Node's defaults for the options its
// library asks about, and what the command line set (process.execArgv).
'use strict';

const defaults = {
  '--network-family-autoselection': true,
  '--network-family-autoselection-attempt-timeout': 250,
  '--dns-result-order': '',
  '--insecure-http-parser': false,
  '--max-http-header-size': 16 * 1024,
  '--pending-deprecation': false,
  '--no-deprecation': false,
  '--trace-deprecation': false,
  '--throw-deprecation': false,
  '--expose-internals': false,
  '--frozen-intrinsics': false,
  '--use-openssl-ca': false,
  '--use-bundled-ca': false,
  '--tls-min-v1.0': false,
  '--tls-min-v1.1': false,
  '--tls-min-v1.2': false,
  '--tls-min-v1.3': false,
  '--tls-max-v1.2': false,
  '--tls-max-v1.3': false,
  '--tls-cipher-list': '',
  '--tls-keylog': '',
  '--experimental-network-inspection': false,
};

function getOptionValue(name) {
  let value = defaults[name];
  for (const arg of process.execArgv || []) {
    if (arg === name) value = true;
    else if (arg === `--no-${name.slice(2)}`) value = false;
    else if (arg.startsWith(`${name}=`)) {
      const v = arg.slice(name.length + 1);
      value = typeof defaults[name] === 'number' ? Number(v) : v;
    }
  }
  return value;
}

module.exports = {
  getOptionValue,
  getEmbedderOptions() { return { shouldNotRegisterESMLoader: true, noGlobalSearchPaths: false, hasEmbedderPreload: false }; },
  refreshOptions() {},
};
