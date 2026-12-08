// node:trace_events: Tracing objects that enable and disable categories;
// nothing records the events on this console.
'use strict';

const { ERR_TRACE_EVENTS_CATEGORY_REQUIRED } = require('internal/errors').codes;
const { validateObject, validateStringArray } = require('internal/validators');

const kMaxTracingCount = 10;
const enabledTracingObjects = new Set();

class Tracing {
  #categories;
  #enabled = false;

  constructor(categories) {
    this.#categories = categories;
  }

  enable() {
    if (!this.#enabled) {
      this.#enabled = true;
      enabledTracingObjects.add(this);
      if (enabledTracingObjects.size > kMaxTracingCount) {
        process.emitWarning('Possible trace_events memory leak detected. There are more than '
          + `${kMaxTracingCount} enabled Tracing objects.`);
      }
    }
  }

  disable() {
    if (this.#enabled) {
      this.#enabled = false;
      enabledTracingObjects.delete(this);
    }
  }

  get enabled() { return this.#enabled; }

  get categories() { return this.#categories.join(','); }

  [Symbol.for('nodejs.util.inspect.custom')](depth, options, inspect) {
    if (typeof depth === 'number' && depth < 0) return this;
    const obj = { enabled: this.enabled, categories: this.categories };
    return `Tracing ${inspect(obj, { ...options, depth: options.depth == null ? null : options.depth - 1 })}`;
  }
}

function createTracing(options) {
  validateObject(options, 'options');
  validateStringArray(options.categories, 'options.categories');
  if (options.categories.length <= 0) throw new ERR_TRACE_EVENTS_CATEGORY_REQUIRED();
  return new Tracing(options.categories);
}

function getEnabledCategories() {
  const categories = new Set();
  for (const t of enabledTracingObjects) for (const c of t.categories.split(',')) categories.add(c);
  return categories.size ? [...categories].join(',') : undefined;
}

module.exports = { createTracing, getEnabledCategories };
