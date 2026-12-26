// Octagonal pressure vessel with an open flight path through its centre.
// Each riser reaches from the dark keel up to the cladding on the roof.
export function ring(v, home, online) {
  const light = online ? 'mint' : 'copper';
  const plate = online ? 'hull' : 'steel';
  for (let x = -13; x <= 13; x++) for (let y = -13; y <= 13; y++) {
    const a = Math.max(Math.abs(x),Math.abs(y));
    const b = Math.min(Math.abs(x),Math.abs(y));
    const radius = Math.max(a, (a+b)*0.71);
    if (radius < 9 || radius >= (home ? 14 : 12)) continue;
    const rim = radius < 10;
    v.box(x,y,-2,x,y,0,rim ? 'teal' : 'slate');
    if (rim) {
      v.set(x,y,1,b > 1 && a-b > 1 ? light : 'ink');
    } else if (home && b >= 4 && a-b >= 2) {
      // Porcelain heat shields with a recessed channel down each shoulder.
      v.set(x,y,1,'steel');
      v.set(x,y,2,radius < 11 ? 'ink' : plate);
    }
  }

  // Four identical quadrants. Radial boxes are turned in whole cells.
  for (const [dx,dy] of [[1,0],[0,1],[-1,0],[0,-1]]) {
    function piece(x,y,z,w,h,d,material) {
      const u = dx*x-dy*y, t = dy*x+dx*y;
      const i = dx*(w-1)-dy*(h-1), j = dy*(w-1)+dx*(h-1);
      v.box(u+Math.min(0,i),t+Math.min(0,j),z,u+Math.max(0,i),t+Math.max(0,j),z+d-1,material);
    }
    if (home) {
      // Four copper furnaces feed the running lights in the throat.
      piece(9,-3,-1,6,7,3,'ink');
      piece(8,-1,0,4,3,2,'steel');
      piece(8,-1,2,1,3,1,light);
      piece(10,-3,1,4,7,2,'copper');
      piece(14,-2,1,2,5,1,'slate');
      piece(10,-2,3,4,5,1,'copper');
      piece(11,-1,3,3,3,1,'ink');
      for (const y of [-1,1]) piece(11,y,3,2,1,1,online ? 'fire' : 'slate');
      piece(15,-1,2,1,3,1,'gold');
      // Diagonal radiator stacks nest in the corners of the octagon.
      piece(7,7,-1,5,5,3,'slate');
      piece(7,7,2,4,4,1,'steel');
      piece(8,8,2,3,3,1,'ink');
      piece(9,9,3,2,2,1,'slate');
      piece(7,7,2,1,1,1,light);
    } else {
      // Relays have wide gaps between the four forked antennae.
      piece(10,-2,-1,4,5,3,'slate');
      piece(10,-2,2,3,5,1,plate);
      for (const y of [-2,2]) {
        piece(13,y,0,3,1,2,'steel');
        piece(15,y,1,1,1,1,light);
      }
      piece(11,-1,2,2,3,1,'ink');
      piece(11,0,3,2,1,1,light);
      piece(7,7,0,4,4,2,'slate');
      piece(7,7,2,3,3,1,online ? 'blue' : 'slate');
      piece(8,8,2,1,1,1,light);
    }
  }
}

// Haven's short copper vanes and Farwatch's tall blue sails are visible
// even before the beacon comes back online.
export function outpost(v, level, haven) {
  const paint = haven ? 'copper' : 'blue';
  const plate = level ? 'hull' : 'steel';
  for (const sign of [-1,1]) {
    function part(x,y,z,w,h,d,material) {
      const left = sign > 0 ? x : 1-x-w;
      v.box(left,y,z,left+w-1,y+h-1,z+d-1,material);
    }
    if (!level && sign === 1) {
      // A snapped boom with the broken hinge drifting below it.
      part(3,-3,-1,3,3,2,'slate');
      part(5,-3,1,2,1,1,'copper');
      part(7,2,-1,4,2,2,'steel');
      part(9,2,1,2,1,1,paint);
      for (const [x,y] of [[13,1],[8,-4],[11,6],[6,4],[9,-7],[4,9]]) part(x,y,0,1,1,1,'slate');
      continue;
    }
    for (let i = 0; i < 5; i++) {
      part(2+i,-2-i,-1,2,3,2,'slate');
      part(2+i,-2-i,1,2,1,1,i%2 ? 'steel' : plate);
    }
    const rows = haven ? 3 : 4;
    const width = haven ? 7 : 5;
    part(7,-3*rows,-1,width,3*rows-1,1,'ink');
    for (let i = 1; i <= rows; i++) {
      part(7,-3*i,0,width,2,1,paint);
      part(7,-3*i,1,1,2,1,plate);
    }
    part(8+Math.floor(width/2),-3*rows,1,1,3*rows-1,1,'steel');

    if (level >= 2) {
      // The lower jaws frame the live repair scan between their tips.
      part(2,1,-1,6,3,3,'slate');
      part(5,3,-2,5,6,4,'steel');
      part(4,8,-1,5,3,3,plate);
      part(4,9,2,4,2,1,paint);
      part(5,5,2,1,4,1,'mint');
      part(6,3,2,3,5,1,'ink');
      part(7,4,3,1,3,1,'mint');
      part(6,5,3,3,1,1,'mint');
    }
    if (level === 3) {
      // The elevated market runs over the lower ends of the solar arrays.
      part(3,-1,0,11,3,2,'slate');
      part(4,0,2,6,1,1,'gold');
      part(11,-3,1,2,7,2,'steel');
      for (const y of [-3,0,3]) {
        part(12,y,2,3,2,1,'ink');
        part(12,y,3,3,1,1,paint);
        part(13,y+1,3,2,1,1,'fire');
      }
    }
  }
  if (level) {
    // Curved dish and feed horn, with the tip at the animated beacon.
    v.box(-1,-8,-1,1,-2,0,'slate');
    v.box(0,-11,1,0,-4,1,'steel');
    for (let x = -5; x <= 5; x++) {
      const y = -6-Math.floor(x*x/10);
      v.box(x,y,0,x,y+1,1,plate);
      v.set(x,y,2,'teal');
    }
    v.box(-1,-11,2,0,-11,2,'mint');
  }
  // The original socket remains at the core of every construction stage.
  for (let x = -3; x <= 3; x++) for (let y = -3; y <= 3; y++) {
    const d = Math.hypot(x,y);
    if (d > 3.65) continue;
    v.box(x,y,-2,x,y,1,'slate');
    v.set(x,y,2,d < 2 ? 'ink' : d < 3 ? paint : plate);
  }
}
