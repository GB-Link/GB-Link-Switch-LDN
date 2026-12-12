/**
 * Timers that keep their time in a hidden tab. A browser holds a background tab's timers back to about one a second, and to one a
 * minute after a few minutes. The 3DS's link is paced frame by frame and the board stops after 10 s without a word from the page, so
 * a page behind another tab (the emulator's, for one) would lose the 3DS. A dedicated worker's timers are not held back: these run
 * there, and the page's own timers stand in where there is no worker.
 */

const WORKER_SOURCE = `
const timers = new Map();
onmessage = ({ data: [id, ms, repeat] }) => {
    if (ms === null) {
        clearTimeout(timers.get(id));
        clearInterval(timers.get(id));
        timers.delete(id);
    } else if (repeat) {
        timers.set(id, setInterval(() => postMessage(id), ms));
    } else {
        timers.set(id, setTimeout(() => { timers.delete(id); postMessage(id); }, ms));
    }
};`;

let worker;                 // undefined until first needed, null without one
let nextId = 1;
const pending = new Map();  // id -> timer, while the worker keeps it

function local(timer) {
    timer.handle = timer.repeat
        ? setInterval(timer.fn, timer.ms)
        : setTimeout(timer.fn, Math.max(0, timer.due - performance.now()));
}

function timerWorker() {
    if (worker !== undefined) return worker;
    worker = null;
    if (typeof Worker === 'undefined' || typeof Blob === 'undefined' || typeof URL === 'undefined') return worker;
    try {
        worker = new Worker(URL.createObjectURL(new Blob([WORKER_SOURCE], { type: 'text/javascript' })));
    } catch {
        return (worker = null);
    }
    worker.onmessage = ({ data: id }) => {
        const timer = pending.get(id);
        if (!timer) return;
        if (!timer.repeat) pending.delete(id);
        timer.fn();
    };
    // A page that may not start workers: what the worker held goes to the page's own timers
    worker.onerror = () => {
        worker = null;
        for (const timer of pending.values()) local(timer);
        pending.clear();
    };
    return worker;
}

/** Calls `fn` after `ms`, or every `ms` with `repeat`. Returns the timer for clearTimer. */
export function setTimer(fn, ms, { repeat = false } = {}) {
    const timer = { fn, ms: Math.max(0, ms), repeat, due: performance.now() + ms, id: null, handle: null };
    const w = timerWorker();
    if (w) {
        timer.id = nextId++;
        pending.set(timer.id, timer);
        w.postMessage([timer.id, timer.ms, repeat]);
    } else {
        local(timer);
    }
    return timer;
}

export function clearTimer(timer) {
    if (!timer) return;
    if (timer.id !== null && pending.delete(timer.id)) worker?.postMessage([timer.id, null]);
    if (timer.handle !== null) (timer.repeat ? clearInterval : clearTimeout)(timer.handle);
}

export const sleep = (ms) => new Promise((resolve) => { setTimer(resolve, ms); });
