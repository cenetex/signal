// A small radio vocabulary. Each new relay adds a note to the reply.
export function radio() {
  let ctx, bus, drone, motor, filter;
  let enabled = true;
  function unlock() {
    if (!enabled || !globalThis.AudioContext) return;
    if (!ctx) {
      ctx = new AudioContext();
      bus = ctx.createGain();
      bus.gain.value = .34;
      bus.connect(ctx.destination);
      filter = ctx.createBiquadFilter();
      filter.frequency.value = 155;
      drone = ctx.createGain();
      drone.gain.value = 0;
      motor = ctx.createOscillator();
      motor.type = 'sawtooth';
      motor.frequency.value = 42;
      motor.connect(filter).connect(drone).connect(bus);
      motor.start();
    }
    if (ctx.state === 'suspended') ctx.resume().catch(() => {});
  }
  function tone(from, to, time, volume, delay = 0, wave = 'sine', pan = 0) {
    if (!enabled || !ctx || ctx.state !== 'running') return;
    const start = ctx.currentTime + delay, end = start + time;
    const note = ctx.createOscillator(), env = ctx.createGain();
    note.type = wave;
    note.frequency.setValueAtTime(from, start);
    note.frequency.exponentialRampToValueAtTime(to, end);
    env.gain.setValueAtTime(.0001, start);
    env.gain.exponentialRampToValueAtTime(volume, start + .009);
    env.gain.exponentialRampToValueAtTime(.0001, end);
    note.connect(env);
    if (pan && ctx.createStereoPanner) {
      const channel = ctx.createStereoPanner();
      channel.pan.value = pan;
      env.connect(channel).connect(bus);
    } else env.connect(bus);
    note.start(start);
    note.stop(end);
  }
  function event(e, stage) {
    if (e.type === 'hit' || e.type === 'bump' || e.type === 'death') {
      tone(155, 31, e.type === 'death' ? .94 : .24, .12 + .38 * (e.power || .3),
        0, 'triangle', .8 * Math.cos(e.angle || 0));
    }
    if (e.type === 'snap') {
      tone(170, 52, .12, .34, 0, 'triangle');
      tone(920, 410, .065, .08, .045);
    }
    if (e.type === 'break') tone(620, 42, .38, .31, 0, 'triangle');
    if (e.type === 'tow') tone(280, 540, .17, .23);
    if (e.type === 'throw') tone(410, 85, .25, .2);
    if (e.type === 'sell' || e.type === 'link') {
      const notes = e.type === 'sell' ? [330, 495] : [220, 330, 440, 660, 880].slice(0, 2 + stage);
      notes.forEach((hz, i) => tone(hz, hz, .94, .23, .14 * i));
    }
  }
  return {
    unlock, event,
    toggle() {
      enabled = !enabled;
      if (enabled) unlock();
      if (bus) bus.gain.setTargetAtTime(enabled ? .34 : 0, ctx.currentTime, .02);
      return enabled;
    },
    engine(p) {
      if (!ctx) return;
      const t = ctx.currentTime;
      motor.frequency.setTargetAtTime(p?.beam ? 94 : 42, t, .08);
      drone.gain.setTargetAtTime(p?.beam ? .12 : p?.thrust ? .086 : 0, t, .05);
    }
  };
}
