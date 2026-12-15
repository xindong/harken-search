// Behavioral test for the startup loading page progress contract.
// Usage: node startup_progress_behavior.js <extracted-snippet.js>
//
// Runs the real updateProgress() from src/StartupWebUi.cpp against fake DOM
// elements and a fake clock, so the five-second hint, repeated reports and
// stage switches are exercised instead of only grepping the source.
const fs = require('fs');

const snippet = fs.readFileSync(process.argv[2], 'utf8');

let now = 0;
let seq = 0;
const timers = [];
global.setTimeout = (fn, ms) => {
  const timer = { id: ++seq, at: now + ms, fn, cancelled: false, fired: false };
  timers.push(timer);
  return timer.id;
};
global.clearTimeout = (id) => {
  const timer = timers.find((entry) => entry.id === id);
  if (timer) timer.cancelled = true;
};
function advance(ms) {
  const target = now + ms;
  for (;;) {
    const pending = timers
      .filter((timer) => !timer.cancelled && !timer.fired && timer.at <= target)
      .sort((left, right) => left.at - right.at);
    if (!pending.length) break;
    now = pending[0].at;
    pending[0].fired = true;
    pending[0].fn();
  }
  now = target;
}

const elements = {
  progressBar: { style: { width: '' } },
  progressDetail: { textContent: '' },
  statusText: { textContent: '' },
};
global.document = { getElementById: (id) => elements[id] || null };
global.window = {};
const slowHint = '仍在进行…';

eval(snippet + '\n;globalThis.__update = window.updateProgress;');
const update = globalThis.__update;
const detail = () => elements.progressDetail.textContent;
const width = () => elements.progressBar.style.width;

function expect(label, actual, wanted) {
  if (actual !== wanted) {
    console.error('FAIL ' + label + ': got ' + JSON.stringify(actual) +
                  ' want ' + JSON.stringify(wanted));
    process.exit(1);
  }
}

// 1) the hint appears exactly five seconds into the same stage
update(0, 7, '正在打开数据库…');
expect('initial detail', detail(), '0 / 7');
advance(4999);
expect('no hint before five seconds', detail(), '0 / 7');
advance(1);
expect('hint at five seconds', detail(), '0 / 7 · ' + slowHint);

// 2) repeated identical reports must not restart the timer
update(1, 7, '正在准备交互音库…');
advance(3000);
update(1, 7, '正在准备交互音库…');
advance(1999);
expect('repeat keeps the original deadline', detail(), '1 / 7');
advance(1);
expect('hint still fires at five seconds', detail(), '1 / 7 · ' + slowHint);
advance(2000);
update(1, 7, '正在准备交互音库…');
expect('repeat after the hint keeps it', detail(), '1 / 7 · ' + slowHint);

// 3) a stage change clears the hint and restarts the timer
update(6, 7, '准备封面列表…');
expect('stage change clears the hint', detail(), '6 / 7');
advance(4999);
expect('new stage has its own deadline', detail(), '6 / 7');
advance(1);
expect('new stage gets the hint', detail(), '6 / 7 · ' + slowHint);

// 4) the bar never moves backwards, even for an out-of-order report
const sixOfSeven = '85.71428571428571%';
expect('bar reaches 6/7', width(), sixOfSeven);
update(0, 7, '回退');
expect('bar keeps the highest value', width(), sixOfSeven);

console.log('ok');
