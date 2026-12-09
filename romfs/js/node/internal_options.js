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
  '--force-fips': false,
  '--enable-fips': false,
  '--secure-heap': 0,
  '--secure-heap-min': 2,
  '--no-experimental-global-webcrypto': false,
  '--use-env-proxy': false,
  '--use-system-ca': false,
  '--tls-keylog': '',
  '--experimental-network-inspection': false,
  '--warnings': true,
  '--experimental-detect-module': true,
  '--experimental-require-module': true,
  '--disable-warning': [],
  '--redirect-warnings': '',
  '--diagnostic-dir': '',
};

// An option's value: its last setting on the command line (each one, for an
// option given more than once like --disable-warning), its value given as
// --name=value or as the argument after it.
function getOptionValue(name) {
  const def = defaults[name];
  const list = Array.isArray(def);
  let value = list ? [] : def;
  const argv = process.execArgv || [];
  const takesValue = internal.nodeValueOptions;
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    let v;
    if (arg === name) {
      v = typeof def === 'boolean' || def === undefined ? true : argv[i + 1];
    } else if (arg === `--no-${name.slice(2)}` && typeof def === 'boolean') {
      v = false;
    } else if (arg.startsWith(`${name}=`)) {
      v = arg.slice(name.length + 1);
    }
    // The argument after an option that takes one is its value, not an option.
    if (takesValue && takesValue.has(arg)) i++;
    if (v === undefined) continue;
    if (list) value.push(v);
    else value = typeof def === 'number' ? Number(v) : v;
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
