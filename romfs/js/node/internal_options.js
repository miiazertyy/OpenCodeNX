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
  '--tls-cipher-list': 'TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256:' +
    'ECDHE-RSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES256-GCM-SHA384:' +
    'ECDHE-ECDSA-AES256-GCM-SHA384:DHE-RSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-SHA256:DHE-RSA-AES128-SHA256:' +
    'ECDHE-RSA-AES256-SHA384:DHE-RSA-AES256-SHA384:ECDHE-RSA-AES256-SHA256:DHE-RSA-AES256-SHA256:' +
    'HIGH:!aNULL:!eNULL:!EXPORT:!DES:!RC4:!MD5:!PSK:!SRP:!CAMELLIA',
  '--trace-tls': false,
  '--use-env-proxy': false,
  '--use-system-ca': false,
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

// NODE_TLS_REJECT_UNAUTHORIZED=0, with Node's warning the first time.
let warnOnAllowUnauthorized = true;
function getAllowUnauthorized() {
  const allowUnauthorized = process.env.NODE_TLS_REJECT_UNAUTHORIZED === '0';
  if (allowUnauthorized && warnOnAllowUnauthorized) {
    warnOnAllowUnauthorized = false;
    process.emitWarning('Setting the NODE_TLS_REJECT_UNAUTHORIZED ' +
      'environment variable to \'0\' makes TLS connections ' +
      'and HTTPS requests insecure by disabling ' +
      'certificate verification.');
  }
  return allowUnauthorized;
}

module.exports = {
  getOptionValue,
  getAllowUnauthorized,
  getEmbedderOptions() { return { shouldNotRegisterESMLoader: true, noGlobalSearchPaths: false, hasEmbedderPreload: false }; },
  refreshOptions() {},
};
