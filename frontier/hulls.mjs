// Noses point along +X. The tugs share a nozzle layout so the flight
// controller's main, braking and manoeuvring jets fit every silhouette.
export function tug(v, kind) {
  const finch = kind === 'finch', gull = kind === 'gull';
  const trim = finch ? 'blue' : gull ? 'gold' : kind === 'crew' ? 'teal' : 'copper';
  const shell = finch ? 'steel' : 'hull';

  // Belly, blunt tow socket and the raised spine behind the glass.
  v.box(-4,-2,-1, 5,2,0, 'slate');
  v.box(-5,-1,0, 6,1,0, shell);
  v.box(-6,-1,0, -5,1,0, 'ink');
  v.set(-6,0,0, 'steel');
  v.box(-4,-1,1, 5,1,1, shell);
  v.box(-3,-1,1, -1,1,1, trim);
  v.box(-3,0,2, -1,0,2, trim);
  v.box(0,-1,1, 4,1,1, 'ink');
  v.box(1,-1,2, 3,1,2, 'teal');
  v.box(1,-1,2, 3,0,2, 'mint');
  v.set(1,-1,2, 'ice');
  v.set(4,0,2, 'teal');
  v.set(7,0,0, 'ice');

  for (const s of [-1,1]) {
    // Wing roots reach the cockpit. Engine cowls sit a deck higher.
    v.box(-5,2*s,0, 4,2*s,0, shell);
    v.box(-4,2*s,0, -1,2*s,0, 'slate');
    v.box(-6,3*s,-1, 5,3*s,0, 'slate');
    v.box(-5,4*s,0, 1,4*s,0, trim);
    v.box(-5,3*s,1, 2,3*s,1, trim);
    v.box(-3,3*s,1, -2,3*s,1, shell);
    v.set(3,3*s,0, shell);
    v.set(-6,3*s,0, 'mint');
    v.set(-4,4*s,0, 'ink');
    v.set(4,3*s,0, 'steel');

    if (finch) {
      // A forked survey prow and narrow swept aerials.
      v.box(4,2*s,0, 7,2*s,0, trim);
      v.set(7,2*s,0, 'mint');
      v.box(-6,5*s,0, -2,5*s,0, shell);
      v.set(-6,6*s,0, 'mint');
    } else if (gull) {
      // Exposed gold tanks and a wide radiator on the hauler.
      v.box(-4,5*s,0, 2,5*s,0, 'slate');
      v.box(-4,5*s,1, 1,5*s,1, trim);
      for (const x of [-3,0]) v.set(x,5*s,1, 'steel');
      v.box(2,4*s,0, 3,4*s,0, 'steel');
    } else {
      v.box(-5,5*s,0, -1,5*s,0, trim);
      v.box(-3,4*s,1, -2,4*s,1, shell);
      v.set(-5,5*s,1, 'ice');
    }
  }
}

export function cargo(v, kind) {
  if (kind === 'coil') {
    // Windings sit above an open torus. Four steel clamps break the glow.
    for (let x=-7; x<=7; x++) for (let y=-7; y<=7; y++) {
      const r = x*x + y*y;
      if (r < 13 || r > 52) continue;
      const clamp = x*y === 0;
      v.set(x,y,-1, 'slate');
      v.set(x,y,0, clamp ? 'steel' : 'teal');
      if (r <= 42) v.set(x,y,1, clamp ? 'hull' : r <= 22 ? 'ice' : 'mint');
    }
  } else if (kind === 'frame') {
    // Hollow truss with diagonal webbing and four raised couplers.
    for (let i=-3; i<=3; i++) {
      const x = 3-i;
      v.box(-x-1,i,0, -x,i,0, 'violet');
      v.box(x,i,0, x+1,i,0, 'violet');
    }
    for (const s of [-1,1]) {
      v.box(-7,4*s,-1, 7,4*s,0, 'violet');
      v.box(-7,3*s,0, 7,3*s,0, 'steel');
      v.box(7*s,-3,-1, 7*s,3,0, 'violet');
      for (const y of [-4,4]) v.set(7*s,y,1, 'ice');
    }
  } else if (kind === 'mail') {
    // Recessed enamel envelope with a stepped fold and a wax seal.
    v.box(-6,-4,-1, 6,4,0, 'ink');
    for (const s of [-1,1]) {
      v.box(-6,5*s,0, 6,5*s,1, 'rose');
      v.box(7*s,-4,0, 7*s,4,1, 'rose');
    }
    v.box(-5,-3,1, 5,3,1, 'hull');
    for (let x=-5; x<=5; x++)
      v.set(x,1-Math.round(Math.abs(x)*0.8),1, 'ink');
    v.box(-1,1,2, 1,1,2, 'rose');
    v.set(0,0,2, 'rose');
    v.set(0,2,2, 'rose');
  } else if (kind === 'buoy') {
    v.box(-2,0,0, 2,0,0, 'rose');
    v.box(-1,-1,0, 1,1,0, 'rose');
    v.box(0,-2,0, 0,2,0, 'rose');
    v.set(0,0,1, 'ice');
  }
}
