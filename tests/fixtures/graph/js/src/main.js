import { add, Counter } from './util';
const path = require('path');

function run() {
  const c = new Counter();
  c.inc();
  return add(1, 2) + path.sep.length;
}

export default run;
