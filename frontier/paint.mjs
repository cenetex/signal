// World art is generated once in a bounded set of atlas tiles. Camera and
// sim coordinates never enter a cache key. No simulation state is modified.
import { LANE_RADIUS } from './sim.mjs';

const TAU = 2 * Math.PI;
const mint = '#89ffe5', amber = '#ffb45f', ink = '#050d18';
const tiles = new Map();

function tile(key, size, draw) {
  if (!tiles.has(key)) {
    const canvas = document.createElement('canvas');
    canvas.width = canvas.height = size;
    draw(canvas.getContext('2d'), size);
    tiles.set(key, canvas);
  }
  return tiles.get(key);
}

function random(seed) {
  return () => ((seed = (Math.imul(1664525, seed) + 1013904223) >>> 0) / 4294967296);
}

function hash(id) {
  let h = 0;
  for (const ch of String(id)) h = Math.imul(h, 31) + ch.charCodeAt(0);
  return h >>> 0;
}

function line(c, color, width, x, y, a, b) {
  c.strokeStyle = color;
  c.lineWidth = width;
  c.beginPath();
  c.moveTo(x, y);
  c.lineTo(a, b);
  c.stroke();
}

function arc(c, color, width, r, from = 0, to = TAU) {
  c.strokeStyle = color;
  c.lineWidth = width;
  c.beginPath();
  c.arc(0, 0, r, from, to);
  c.stroke();
}

function fill(c, color, ...points) {
  c.beginPath();
  for (let i = 0; i < points.length; i += 2) c.lineTo(points[i], points[i+1]);
  c.closePath();
  c.fillStyle = color;
  c.fill();
}

function aura(c, x, y, r, color, strength = 1) {
  const alpha = c.globalAlpha;
  c.globalAlpha = alpha * strength;
  const g = c.createRadialGradient(x, y, 0, x, y, r);
  g.addColorStop(0, color);
  g.addColorStop(0.24, color + '58');
  g.addColorStop(1, color + '00');
  c.fillStyle = g;
  c.fillRect(x-r, y-r, 2*r, 2*r);
  c.globalAlpha = alpha;
}

function lamp(c, x, y, r, color) {
  aura(c, x, y, r*5, color, 0.75);
  c.fillStyle = '#fffde7';
  c.fillRect(x-r, y-r*0.55, r*2, r*1.1);
}

// Periodic value noise. All octaves line up across the background tile.
const rng = random(72);
const field = Float32Array.from({length: 256*256}, rng);
function noise(x, y, n) {
  const i = Math.floor(x), j = Math.floor(y);
  const a = (i & (n-1)), b = ((i+1) & (n-1));
  const u = (j & (n-1)) * 256, v = ((j+1) & (n-1)) * 256;
  let s = x-i, t = y-j;
  s *= s * (3-2*s);
  t *= t * (3-2*t);
  return (field[u+a]*(1-s)+field[u+b]*s)*(1-t) + (field[v+a]*(1-s)+field[v+b]*s)*t;
}

function clouds(c, size) {
  const pixels = c.createImageData(size, size);
  const grain = random(327);
  for (let y = 0, p = 0; y < size; y++) {
    for (let x = 0; x < size; x++, p+=4) {
      const u = x/size, v = y/size;
      let f = 0;
      for (let n = 4; n <= 256; n *= 2) f += (noise(u*n, v*n, n)-0.5) * 4/n;
      const band = Math.sin((u+v-0.5 + f*0.28) * Math.PI);
      const dust = Math.pow(1-band*band, 3) * (0.65+f) + 0.11;
      const cold = noise(u*4, v*4, 4);
      const grainY = grain()*3;
      pixels.data[p] = 4 + dust*(20-cold*17) + grainY;
      pixels.data[p+1] = 9 + dust*(11+cold*26) + grainY;
      pixels.data[p+2] = 20 + dust*(43+cold*5) + grainY;
      pixels.data[p+3] = 255;
    }
  }
  c.putImageData(pixels, 0, 0);
}

function stars(c, size, far) {
  const rand = random(far ? 18 : 91);
  for (let i = 0; i < (far ? 1200 : 250); i++) {
    const x = rand()*size, y = rand()*size;
    const k = rand() ** 5, s = 0.6 + k * (far ? 0.7 : 1.4);
    const color = rand() > 0.22 ? '#c7edff' : '#ffd39a';
    c.globalAlpha = far ? 0.10+k*0.4 : 0.2+k*0.75;
    if (k > 0.89 && !far) {
      aura(c, x, y, 10, color, 0.42);
      line(c, color+'80', 0.6, x-4, y, x+4, y);
      line(c, color+'80', 0.6, x, y-4, x, y+4);
    }
    c.fillStyle = color;
    c.fillRect(x-s/2, y-s/2, s, s);
  }
  c.globalAlpha = 1;
}

function moon(c, size) {
  const pixels = c.createImageData(size, size);
  for (let y = 0, p = 0; y < size; y++) {
    for (let x = 0; x < size; x++, p+=4) {
      const u = (x-size/2)/(size*0.44), v = (y-size/2)/(size*0.44);
      const d = Math.hypot(u,v);
      if (d > 1.12) continue;
      const z = Math.sqrt(Math.max(0, 1-d*d));
      const light = (-u*0.55-v*0.68);
      let highlight = Math.max(0, light-z);
      let cloud = 0;
      for (let n = 8; n <= 128; n *= 2)
        cloud += noise((u+v*0.25+z*0.15)*n, (v-u*0.25+z*0.2)*n, 256) * 8/n;
      highlight *= 0.32 + (cloud ** 3)*0.4;
      const rim = Math.exp(-Math.abs(1-d)*70) * Math.max(0,light);
      pixels.data[p] = 5+highlight*35+rim*83;
      pixels.data[p+1] = 12+highlight*67+rim*147;
      pixels.data[p+2] = 24+highlight*91+rim*185;
      pixels.data[p+3] = d <= 1 ? 255 : rim*245;
    }
  }
  c.putImageData(pixels, 0, 0);
}

function sky(c, {width:w, height:h, x, y, zoom}) {
  function layer(image, size, depth) {
    const left = -(x*depth % size + size) % size;
    const top = -(y*depth % size + size) % size;
    for (let i = left; i < w; i += size)
      for (let j = top; j < h; j += size)
        c.drawImage(image, Math.floor(i), Math.floor(j), size, size);
  }
  layer(tile('cloud', 512, clouds), 1540, 0.02);
  layer(tile('far', 1024, (g,n) => stars(g,n,true)), 800, 0.075);
  layer(tile('stars', 1024, (g,n) => stars(g,n,false)), 960, 0.16);
  const size = Math.min(w*0.7, h*0.62, 670);
  c.drawImage(tile('moon', 512, moon), w*0.88-size*0.5-x*0.066, h*0.92-size*0.5-y*0.066, size, size);
  // Near dust helps a pilot judge drift, even in a sparsely populated lane.
  const rand = random(152);
  const sx = x*zoom, sy = y*zoom;
  c.fillStyle = '#bee7ff4a';
  for (let i = 0; i < 70; i++) {
    const a = ((rand()*w-sx)%w+w)%w;
    const b = ((rand()*h-sy)%h+h)%h;
    c.fillRect(a,b,1.3,1.3);
  }
}

// Uneven concentric ridges. Every triangle shares its neighbours' vertices;
// a few high-contrast inclusions make the ore visible from flight altitude.
function basalt(c, size, seed, ore) {
  c.translate(size/2, size/2);
  const rand = random(seed*197 + 211);
  const count = ore ? 7 : 13;
  const rings = [1, 0.64, 0.31, 0].map((r,j) =>
    Array.from({length:count}, (_,i) => {
      const t = (i+rand()*0.42+(j%2)*0.38)*TAU/count;
      const d = r*(54+rand()*12);
      return [d*Math.cos(t)-8*(1-r), d*Math.sin(t)-10*(1-r)];
    }));
  const tones = ['#192336','#243144','#344358','#495972','#708299','#9ba9b8','#d2d6ca'];
  const metals = ['#58271c','#803922','#ba562a','#d97334','#fc9943','#ffd57b','#ffebac'];
  fill(c, tones[0], ...rings[0].flat());
  for (let j = 0; j < 3; j++) {
    for (let i = 0; i < count; i++) {
      const k = (i+1)%count;
      const a = rings[j][i], b = rings[j][k], d = rings[j+1][i], e = rings[j+1][k];
      const light = -(a[0]*0.55+a[1])/30;
      const vein = ore || (i+j*2+seed)%6 === 0;
      const shade = Math.floor(2.1+light+rand()*1.5);
      const tone = (n, rich) => (rich ? metals : tones)[Math.max(0,Math.min(6,n))];
      fill(c, tone(shade, ore), ...a,...b,...d);
      fill(c, tone(shade-1, vein), ...b,...e,...d);
      line(c, light > 0.8 ? '#c4e5ff96' : '#0d15246b', j === 0 ? 1.9 : 0.75, ...a,...b);
      if (vein) {
        line(c, amber, ore ? 2.8 : 1.8, ...b,...d);
        aura(c, ...d, 13, '#ff7632', 0.6);
      }
    }
  }
  for (let i = 0; i < 72; i++) {
    const x = rand()*100-50, y = rand()*100-50, d = rand()*5;
    if (x*x+y*y < 2250) fill(c, rand() < 0.65 ? '#10132068' : '#ffefbb5a', x,y,x+d,y-d,x+d*2,y);
  }
}

const lilac = '#cabaff', rose = '#ff90ac';

// The same ribs are visible in a towed frame and the deployed beacon.
function lattice(c, edge) {
  c.fillStyle = ink;
  c.fillRect(-16,-9,32,18);
  for (let j = -12; j < 12; j += 6) {
    line(c, '#596982', 2, j,-6,j+6,6);
    line(c, edge, 1.1, j+6,-6,j,6);
  }
  for (const sign of [-1,1]) {
    line(c, edge, 2.6, -15,sign*7,15,sign*7);
    line(c, '#fff2ca', 1.1, -15,sign*6,15,sign*6);
    line(c, '#6a728e', 4, sign*14,-7,sign*14,7);
    line(c, edge, 1.6, sign*14,-5,sign*14,5);
  }
}

// Keep the flap upright at flight scale. The capsule rocks in its gimbal.
function dispatchCase(c, size) {
  c.translate(size/2,size/2);
  c.scale(size/36,size/36);
  fill(c,ink,-17,-6,-12,-12,12,-12,17,-6,17,6,12,12,-12,12,-17,6);
  fill(c,'#7b405e',-16,-5,-11,-11,11,-11,16,-5,16,5,11,11,-11,11,-16,5);
  line(c,rose,1.5,-11,-10,11,-10);
  line(c,'#e88ca6',1,-10,10,10,10);
  c.fillStyle = ink;
  c.fillRect(-13,-9,26,18);
  c.fillStyle = '#ffe0ca';
  c.fillRect(-11,-7,22,14);
  for (const sign of [-1,1]) {
    line(c,'#ba7d80',1.2,sign*11,7,sign*3,0);
    line(c,ink,2,sign*11,-6,0,3);
  }
  fill(c,'#fffbe4',-11,-7,11,-7,0,1.5);
  arc(c,'#9c233e',3,1.5);
  arc(c,'#ff5462',1.5,1.5);
  line(c,'#fff8da',1,-1,0,0,-1);
}

function cargo(c, a, now) {
  const r = a.r;
  c.save();
  c.translate(a.x, a.y);
  if (a.kind === 'mail') {
    const beat = (now*0.76)%1;
    c.scale(r/15,r/15);
    c.rotate(0.14*Math.sin(a.angle));
    aura(c,0,0,49,rose,0.72);
    c.drawImage(tile('mail',144,dispatchCase),-18,-18,36,36);
    for (const sign of [-1,1]) lamp(c,sign*15,0,1.5,rose);
    c.globalAlpha *= (1-beat)**2;
    for (const angle of [0,Math.PI]) arc(c,rose,1.7,19+beat*20,angle-0.43,angle+0.43);
  } else if (a.kind === 'frame') {
    c.rotate(a.angle);
    c.scale(r/15,r/15);
    aura(c,0,0,43,lilac,0.67);
    lattice(c,lilac);
    lamp(c,-14,-7,1.75,lilac);
    lamp(c,14,7,1.75,lilac);
  } else if (a.kind === 'coil') {
    aura(c,0,0,3.8*r,mint,0.55);
    c.rotate(now*0.38);
    arc(c, ink, r*0.76, r*0.65);
    for (let i = 0; i < 8; i++) {
      c.rotate(TAU/8);
      arc(c, '#459d9f', 0.55*r, r*0.67,-0.29,0.29);
      arc(c, mint, 0.18*r, r*0.83,-0.29,0.29);
      arc(c, '#ffffff', 0.10*r, r*0.46,-0.29,0.29);
    }
  } else {
    const ore = a.kind === 'ore', seed = hash(a.id) % 12;
    const image = tile('stone'+seed+ore, 144, (g,s) => basalt(g,s,seed,ore));
    if (a.origin) {
      aura(c,0,0,2.9*r,rose,0.5);
      for (const t of [0,Math.PI]) arc(c,rose,1.3,r+5,t-0.47,t+0.47);
    } else if (ore) aura(c,0,0,2.7*r,amber,0.55);
    c.rotate(a.angle);
    c.drawImage(image,-1.14*r,-1.14*r,2.28*r,2.28*r);
    if (a.hp < a.maxHp) {
      const heat = 1-a.hp/a.maxHp;
      aura(c,0,0,1.5*r,'#ff6a23',heat*0.7);
      for (let i = 0; i < 6*heat; i++) {
        c.rotate(2.4);
        line(c,'#ffdeb2',0.9,0,0,r*0.45,5);
        line(c,amber,0.7,r*0.45,5,r*0.86,0);
      }
    }
  }
  c.restore();
}

// The centre is open for fly-through smelting. Ribbed housings sit on two
// concentric rails. Alternating copper collectors and radiator cassettes.
function foundry(c, size, online, home) {
  c.translate(size/2, size/2);
  c.scale(size/150,size/150);
  const steel = online ? '#8ea4bb' : '#59617a';
  const glass = online ? mint : '#b26347';
  const count = home ? 12 : 8;
  const span = Math.PI/count;
  arc(c, ink, 21, 48);
  arc(c, '#516376', 1.2, 38);
  arc(c, '#2b4050', 3.4, 41);
  arc(c, glass, 0.6, 41);
  arc(c, steel, 1.1, 55);
  for (let i = 0; i < count; i++) {
    c.rotate(span*2);
    const k = (i%3 === 0);
    const copper = home && k;
    const shell = copper ? '#e68743' : steel;
    arc(c, '#15283a', 13, 51, -span*0.92, span*0.92);
    arc(c, shell, 6.3, 53, -span*0.81, span*0.81);
    arc(c, '#35485b', 2, 49, -span*0.81, span*0.81);
    arc(c, '#deebff', 0.7, 56, -span*0.68, span*0.68);
    for (let j = -2; j <= 2; j++) {
      const angle = j*span*0.29;
      arc(c, ink, 2.4, 46, angle-0.028,angle+0.028);
      arc(c, glass, 0.7, 46, angle-0.017,angle+0.017);
    }
    c.fillStyle = ink;
    c.fillRect(47,-6,14,12);
    c.fillStyle = shell;
    c.fillRect(48,-5,11,10);
    c.fillStyle = '#455769';
    c.fillRect(49,-4,9,8);
    for (let j = 0; j < 4; j++) line(c, ink, 1,50,-3+j*2,57,-3+j*2);
    if (k || (!home && i%2 === 0)) {
      line(c, ink, 4,60,0,68,0);
      line(c, steel, 1,60,0,68,0);
      lamp(c,67,0,1.25,glass);
    }
    if (i%2 === 0) {
      fill(c,ink,45,-7,45,7,31,5,31,-5);
      fill(c,shell,44,-5,44,5,33,3,33,-3);
      line(c,'#172639',2,35,0,43,0);
      lamp(c,33,0,1.4,glass);
    }
  }
}

function station(c, s, home, now) {
  c.save();
  c.translate(s.x,s.y);
  const color = s.online ? mint : amber;
  const intake = 92;
  aura(c,0,0,intake*1.35,color,s.online ? 0.22 : 0.08);
  c.setLineDash([2,5]);
  arc(c,color+'77',0.75,intake);
  c.setLineDash([]);
  c.scale(s.r/60,s.r/60);
  c.rotate(s.online ? now*0.055 : 0);
  const image = tile('ring'+home+s.online, 480, (g,n) => foundry(g,n,s.online,home));
  c.drawImage(image,-75,-75,150,150);
  if (s.online) {
    c.rotate(-now*0.4);
    arc(c, '#082330', 4, 29);
    for (let i = 0; i < 3; i++) {
      c.rotate(TAU/3);
      arc(c,color,1.2,29,0,1.36);
      arc(c,color+'67',0.7,26,0,1.18);
      lamp(c,29,0,1.8,color);
    }
    const phase = (now*0.68)%1;
    arc(c, color+'55',0.8,7+(1-phase)*17);
  } else {
    c.rotate(Math.PI/4);
    line(c,amber,2,-7,0,7,0);
    line(c,amber,2,0,-7,0,7);
  }
  c.restore();
}

// A stranded transmission gantry, with its old machinery still visible
// between every subsequent addition. Only the eight structural states bake
// into sprites. The pings, lamps and market inventory change in flight.
function gantry(c, size, level, haven) {
  c.translate(size/2,size/2);
  c.scale(size/136,size/136);
  const plate = haven ? '#dc7851' : '#7699ed';
  const steel = level ? '#a5b6d1' : '#747988';
  const dark = '#2a364d';
  if (!level) {
    const rand = random(haven ? 528 : 833);
    for (let i = 0; i < 34; i++) {
      const x = rand()*110-55, y = rand()*92-46, d = 0.6+rand()*4;
      fill(c, i%3 ? '#73819c98' : '#ad6a48b8',x,y,x-d,y-d*0.43,x+d,y-d);
    }
    c.rotate(haven ? -0.32 : 0.48);
    // The snapped coupler leaves a recognizable edge when surveyed.
    line(c,ink,9,11,-5,19,-11);
    line(c,steel,4,11,-5,19,-11);
    line(c,'#b4764f',1.5,18,-11,24,-9);
    line(c,steel,1,17,-11,22,-17);
  }
  // Broken booms become paired arrays; each founder retains a different
  // radiator profile even once both harbours are complete.
  for (const sign of [-1,1]) {
    c.save();
    c.scale(sign,1);
    if (!level && sign === 1) {
      c.translate(12,18);
      c.rotate(0.5);
    }
    line(c,ink,9,0,6,32,-20);
    line(c,steel,4,0,6,32,-20);
    line(c,dark,2,0,6,32,-20);
    c.translate(22,-11);
    c.rotate(-0.68);
    c.scale(0.77,0.67);
    lattice(c,level ? lilac : steel);
    c.restore();
    c.save();
    c.scale(sign,1);
    if (level || sign < 0) {
      c.translate(31,-21);
      c.rotate(haven ? -0.16 : 0.45);
      const length = haven ? 15 : 20;
      c.fillStyle = ink;
      c.fillRect(-8,-length,16,length*2);
      for (let j = 2-length; j < length-1; j+=5) {
        line(c, level ? plate : '#734434', 3.6,-6,j,6,j);
        line(c, steel, 0.7,-6,j-2,6,j-2);
      }
      line(c,ink,2,0,-length,0,length);
      line(c,steel,0.8,0,-length,0,length);
    }
    c.restore();
    if (level < 2) continue;
    c.save();
    c.scale(sign,1);
    // Physical repair cradle, open along the approach axis.
    if (level === 3) {
      // Reinforce the berth before attaching the three cantilevered stalls.
      line(c,ink,11,9,-1,48,-1);
      line(c,steel,6,9,-1,48,-1);
      line(c,dark,3,10,-1,48,-1);
      line(c,amber,1,10,-1,48,-1);
      line(c,ink,6,32,17,46,2);
      line(c,steel,2,32,17,46,2);
      for (let j = 18; j <= 38; j+=4) line(c,dark,1.5,j,-4,j,2);
    }
    line(c,ink,10,5,5,23,9);
    line(c,steel,6,5,5,23,9);
    line(c,dark,2.5,5,5,23,9);
    fill(c,ink,8,3,25,3,38,23,31,42,14,42,23,24);
    fill(c,steel,13,5,24,5,35,23,29,40,18,40,26,23);
    line(c,dark,4,18,7,28,21);
    line(c,plate,5,31,27,26,38);
    line(c,mint,1.35,25,27,19,38);
    c.fillStyle = ink;
    c.fillRect(24,15,12,12);
    line(c,mint,2.4,26,21,34,21);
    line(c,mint,2.4,30,17,30,25);
    lamp(c,17,39,1.4,mint);
    if (level === 3) {
      line(c,ink,8,46,-12,46,12);
      for (let j = -1; j <= 1; j++) {
        const x = 45-Math.abs(j)*3, y = j*11;
        fill(c,ink,x,y-6,x+13,y-6,x+16,y,x+13,y+6,x,y+6);
        fill(c,plate,x+1,y-5,x+12,y-5,x+14,y,x+12,y+4,x+1,y+4);
        line(c,'#ffebca',1,x+1,y-4,x+11,y-4);
        line(c,dark,5,x+3,y,x+11,y);
        for (let k = 4; k < 12; k+=3) line(c,amber,1.6,x+k,y-1,x+k,y+1);
      }
      lamp(c,60,0,1.5,amber);
    }
    c.restore();
  }
  if (level) {
    line(c,ink,5,0,0,0,-44);
    line(c,steel,2,0,0,0,-44);
    line(c,mint,1,0,0,0,-44);
    arc(c,steel,2.9,24,-2.09,-1.05);
    arc(c,'#d4faff',1,21,-2.09,-1.05);
  }
  arc(c,ink,16,8);
  arc(c,steel,2,14);
  arc(c,dark,5,10);
  for (let j = 0; j < 6; j++) {
    c.rotate(TAU/6);
    arc(c,level ? plate : '#844b43',2.4,10,-0.36,0.36);
  }
}

function salvage(c, site, now) {
  const level = site.built;
  const haven = site.owner === 'npc1';
  const color = level ? mint : lilac;
  c.save();
  c.translate(site.x,site.y);
  if (site.discovered) {
    aura(c,0,0,112,color,level ? 0.19 : 0.08);
    c.setLineDash([2,5]);
    arc(c,color+'77',0.75,92);
    c.setLineDash([]);
  }
  const sprite = tile('gantry'+level+haven, 384, (g,n) => gantry(g,n,level,haven));
  c.drawImage(sprite,-68,-68,136,136);
  const phase = (now*0.8)%1;
  if (!level) {
    lamp(c,0,0,1.5+Math.max(0,Math.cos(now*3))*2,site.discovered ? lilac : '#f25935');
  } else {
    lamp(c,0,-44,2,mint);
    c.globalAlpha = 1-phase;
    arc(c,mint,1.4,49+phase*33,-2.12,-1.02);
    c.globalAlpha = 1;
    aura(c,0,0,19,mint);
    arc(c,mint,1.8,6,now,now+4.8);
    if (level >= 2) line(c,mint+'88',1,22-phase*6,24+phase*14,-22+phase*6,24+phase*14);
    if (level === 3) {
      // Each warm segment represents one available load up to the price break.
      for (let j = 0; j < 4; j++) {
        const x = 6*j-11;
        line(c,ink,6,x,48,x+4,48);
        line(c,site.stock>j ? amber : '#445576',3,x,48,x+4,48);
      }
    }
  }
  c.restore();
}

function link(c, prev, s, now) {
  c.save();
  c.translate(prev.x,prev.y);
  c.rotate(Math.atan2(s.y-prev.y,s.x-prev.x));
  const length = Math.hypot(s.x-prev.x,s.y-prev.y);
  const live = s.online || s.built > 0;
  c.setLineDash([5,10]);
  line(c, live ? '#97eeda80' : '#c7ddff32',0.8,prev.r+15,0,length-s.r-15,0);
  c.setLineDash([]);
  if (live) {
    line(c, '#60eff71e',3.5,prev.r+15,0,length-s.r-15,0);
    for (let d = (now*80)%150; d < length; d+=150) {
      if (d > prev.r+15 && d < length-s.r-15) lamp(c,d,0,2,mint);
    }
  }
  c.restore();
}

function express(c, world, now, visible) {
  const legs = world.post?.length;
  if (!legs) return;
  const [from,to] = world.sites;
  const dx = to.x-from.x, dy = to.y-from.y;
  const length = Math.hypot(dx,dy);
  const end = Math.min(length*legs/4,length-92);
  c.save();
  c.translate(from.x,from.y);
  c.rotate(Math.atan2(dy,dx));
  if (legs >= 4) {
    // Keep the speed boundary clear without washing out ships in the lane.
    line(c,rose+'09',2*LANE_RADIUS,0,0,length,0);
    c.setLineDash([16,20]);
    for (const side of [-LANE_RADIUS,LANE_RADIUS])
      line(c,rose+'50',1.2,0,side,length,side);
    c.setLineDash([]);
    for (let x = 92+(now*125)%320; x < end; x+=320) {
      if (!visible({x:from.x+dx*x/length,y:from.y+dy*x/length},35)) continue;
      line(c,rose+'77',1.5,x-25,0,x,0);
      lamp(c,x,0,2.4,rose);
    }
  }
  line(c,rose+'55',1,92,0,end,0);
  // Four buoys per leg. Leave the final berth clear for the station.
  for (let i = 1; i <= 4*legs && i < 16; i++) {
    const x = length*i/16;
    if (!visible({x:from.x+dx*i/16,y:from.y+dy*i/16},12)) continue;
    fill(c,ink,x-6,0,x,-5,x+6,0,x,5);
    fill(c,rose,x-4,0,x,-3,x+4,0,x,3);
    if (i%4 === 0) lamp(c,x,0,2,rose);
  }
  c.restore();
}

function signal(c, world, now) {
  for (let i = 1; i < world.stations.length; i++) {
    const prev = world.stations[i-1];
    if (!prev.online) break;
    link(c,prev,world.stations[i],now);
  }
  for (const site of world.sites ?? []) {
    const prev = world.stations[site.parent];
    if (prev?.online) link(c,prev,site,now);
  }
}

// A pair of cold-gas ports on each flank handles yaw and sideways braking.
function sideJet(c, x, y, power) {
  const length = 10*power;
  fill(c,'#86dcffb8',x-1.8,y,x,y+length,x+1.8,y);
  line(c,'#edfcff',1.3,x,y,x,y+length*0.6);
}

function tug(c, ship, local, now) {
  const paint = local ? '#ff8835' : '#5cb5c3';
  const color = ship.distress ? '#ff613c' : local ? amber : mint;
  const pulse = Math.sin(now*43);
  // Resolve drift in the hull's frame. The brake fires into the drift even
  // if the pilot turned the nose away after cutting the engines.
  let fore = 0, across = 0;
  if (ship.braking) {
    const x = Math.cos(ship.angle), y = Math.sin(ship.angle);
    const speed = Math.max(35, Math.hypot(ship.vx,ship.vy));
    fore = (x*ship.vx + y*ship.vy)/speed;
    across = (x*ship.vy - y*ship.vx)/speed;
  }
  const turn = ship.turn || 0;
  const main = ship.boost ? 36 + 3*pulse : ship.thrust ? 20 + 2*pulse : -fore*14;
  const retro = (ship.reverse ? 1 : fore)*(14 + 1.6*pulse);
  const plume = ship.boost ? '#60ccff' : color;
  c.save();
  c.translate(ship.x, ship.y);
  c.rotate(ship.angle);
  if (ship.distress) aura(c,0,0,42,color,0.4+Math.sin(now*5)*0.27);
  if (ship.grace > 0) arc(c, mint+'99',1,17);
  c.scale(ship.r/13,ship.r/13);
  // Keel and independent nacelles. The outer fins carry the running lights.
  fill(c, ink,-12,-8,1,-9,15,-4,15,4,1,9,-12,8);
  for (let sign of [-1,1]) {
    c.save();
    c.scale(1,sign);
    if (!ship.distress) {
      if (main > 1) {
        aura(c,-11-main*0.3,6,main*0.8,plume,0.48);
        fill(c,plume+'bb',-10,3.5,-12-main,6,-10,8.5);
        fill(c,'#fffbea',-10,4.6,-12-main*0.66,6,-10,7.4);
      }
      if (retro > 1) {
        aura(c,12,6,retro*0.9,'#8bdcff',0.55);
        fill(c,'#86dcffcc',9,4,11+retro,6,9,8);
        fill(c,'#edfcff',9,5,11+retro*0.62,6,9,7);
      }
      // Opposing jets turn the tug. Matched jets cancel lateral velocity.
      const nose = sign*(across-turn), tail = sign*(across+turn);
      if (nose > 0.05) sideJet(c,8,6,Math.min(1,nose)*(1+pulse*0.12));
      if (tail > 0.05) sideJet(c,-8,11,Math.min(1,tail)*(1+pulse*0.12));
    }
    fill(c, '#1d2c43', -12,3,3,3,7,7,-9,12,-12,9);
    fill(c,paint, -11,4,2,4,6,7,-8,11,-10,9);
    fill(c, '#ffeed3', -7,4,-4,4,-4,10,-7,10);
    fill(c, '#4e5b65', -10,5.5,-8,5.5,-8,9,-10,9);
    fill(c, '#aab8c2', 0,4,11,4,10,7,2,8);
    line(c, ink,0.8,1,7,8,6);
    line(c, '#f7faff',0.75,-10,10,-2,10);
    lamp(c,-8,10,0.86,color);
    c.restore();
  }
  fill(c,'#596677', -11,-3,7,-5,15,-3,15,3,7,5,-11,3);
  fill(c, '#f6f1de', -9,-3,6,-4,14,-2,14,2,6,4,-9,2.5);
  fill(c, paint, -7,-3,-2,-3,-2,3,-7,3);
  fill(c, ink, 1,-3,8,-2,10,0,8,2,1,3);
  fill(c,'#8cecea',2,-2,8,-1.6,8,0,2,0);
  if (!ship.distress) lamp(c,14,0,1.2,mint);
  c.restore();
}

function cable(c, ship, cargo, now) {
  c.save();
  c.translate(ship.x,ship.y);
  const x = cargo.x-ship.x, y = cargo.y-ship.y;
  c.rotate(Math.atan2(y,x));
  const d = Math.max(0, Math.hypot(x,y)-cargo.r*0.86);
  if (ship.beam) {
    line(c,'#ff7c2433',7,0,0,d,0);
    line(c,amber,2.3,0,0,d,0);
    line(c,'#fffae1',0.95,0,0,d,0);
    aura(c,d,0,24+Math.sin(61*now)*5,'#ff973d');
    for (let i = 0; i < 12; i++) {
      const t = (now*3 + i*0.47)%1;
      const dx = t*30*Math.cos(i*3), dy = t*32*Math.sin(i*3);
      line(c,'#fff5bc',0.85*(1-t),d-Math.abs(dx),dy,d-Math.abs(dx)*0.7,dy*0.7);
    }
  } else {
    line(c,'#82ffec57',4,0,0,d,0);
    line(c,mint,1,0,0,d,0);
    c.setLineDash([2,8]);
    c.lineDashOffset = now*30;
    line(c,'#f9fffe',2,0,0,d,0);
  }
  c.restore();
}

function commissioning(c, e, t, sites) {
  c.save();
  c.translate(e.x,e.y);
  c.globalAlpha = 1-t;
  if (e.type === 'mail') {
    // The two signals meet above the dish as the letter arrives.
    const sweep = 1-(1-t)**3;
    const radius = 30+45*sweep;
    aura(c,0,0,94,rose,0.55);
    arc(c,rose+'99',1.5,24+124*sweep);
    for (const sign of [-1,1]) {
      const head = Math.PI/2+sign*Math.PI*sweep;
      const tail = head-sign*Math.min(1.4,Math.PI*sweep);
      arc(c,rose,2,radius,Math.min(head,tail),Math.max(head,tail));
      lamp(c,radius*Math.cos(head),radius*Math.sin(head),3,rose);
    }
  } else if (e.type === 'discovery') {
    // Return sweep over the exposed hull.
    for (let i = 0; i < 3; i++) arc(c,lilac,1.4,180*(1-t)+i*7);
  } else if (e.type === 'fabrication') {
    const site = sites?.find(s => s.id === e.siteId);
    if (site) c.rotate(Math.atan2(site.y-e.y,site.x-e.x));
    line(c,lilac,3,46,0,76,0);
    c.translate(76,0);
    arc(c,lilac,1.6,17+t*34);
    aura(c,0,0,45,lilac);
  } else {
    // Two welding heads travel along opposing arcs, leaving a hot seam.
    c.rotate(Math.PI*t);
    for (let i = 0; i < 2; i++) {
      c.rotate(Math.PI);
      arc(c,amber,1.8,48,-t*Math.PI,0);
      lamp(c,48,0,4,amber);
      for (let k = 0; k < 9; k++) {
        const d = (k*0.36+t*4)%1;
        const dx = Math.sin(k*7)*19, dy = Math.cos(k*7)*19;
        line(c,'#fff5ce',1,48+dx*d,dy*d,48+dx*d*0.6,dy*d*0.6);
      }
    }
  }
  c.restore();
}

function burst(c, e, age, sites) {
  if (e.type === 'discovery' || e.type === 'fabrication' || e.type === 'build' || e.type === 'mail') {
    if (age >= 0 && age < 1.2) commissioning(c,e,age/1.2,sites);
    return;
  }
  const linked = e.type === 'link' || e.type === 'sell' || e.type === 'rescue' ||
                 e.type === 'founded' || e.type === 'trade';
  const t = age/(linked ? 1.25 : e.type === 'death' ? 1.1 : 0.52);
  if (t < 0 || t >= 1) return;
  const impact = e.type === 'hit' || e.type === 'bump';
  const color = linked || e.type === 'tow' ? mint :
    e.type === 'death' || e.type === 'hit' ? '#ff633b' : amber;
  const span = linked ? 137 : e.type === 'death' ? 105 : impact ? 18 + e.power*17 : 49;
  c.save();
  c.translate(e.x,e.y);
  c.rotate(e.angle);
  c.globalAlpha = 1-t;
  if (impact) c.translate(13,0);
  if (impact || linked || e.type === 'death' || e.type === 'break') {
    const r = span*(1-(1-t)**2);
    if (impact) arc(c,color,2,r,-0.85,0.85);
    else arc(c,color,2*(1-t),r);
    aura(c,0,0,span*0.83,color,1-t);
    const rand = random(e.id);
    for (let i = 0; i < 24; i++) {
      c.save();
      c.rotate((rand()-0.5)*(impact ? 3.6 : TAU));
      const distance = (0.5+rand()*0.7)*r;
      line(c,i%3 ? color : '#fffdf1',rand()+0.45,distance,0,distance+6*(1-t),0);
      c.restore();
    }
  } else {
    arc(c,color,1.25,16+t*14);
  }
  c.restore();
}

export function paint(ctx, world, player, camera, now) {
  const {width, height, x, y, zoom} = camera;
  if (!(width > 0 && height > 0 && zoom > 0)) return;
  const visible = (o, pad = 125) =>
    Math.abs(o.x-x) < width/(2*zoom)+pad && Math.abs(o.y-y) < height/(2*zoom)+pad;
  const ships = [...world.npcs,...world.players];
  const home = world.stations[0];
  ctx.save();
  sky(ctx,camera);
  ctx.translate(width/2,height/2);
  ctx.scale(zoom,zoom);
  ctx.translate(-x,-y);
  express(ctx,world,now,visible);
  signal(ctx,world,now);
  for (const s of world.stations) if (visible(s)) station(ctx,s,s===home,now);
  for (const s of world.sites ?? []) if (visible(s)) salvage(ctx,s,now);
  for (const ship of ships) {
    const id = ship.tow || ship.beam;
    if (!id || ship.respawn || !visible(ship,200)) continue;
    const target = world.rocks.find(a => a.id === id);
    if (target) cable(ctx,ship,target,now);
  }
  for (const a of world.rocks) {
    if (!visible(a,a.r+80)) continue;
    if (a.flight && a.kind === 'ore') {
      line(ctx,'#ffac5366',4.2,a.x,a.y,a.x-a.vx*0.09,a.y-a.vy*0.09);
      line(ctx,'#ffc575',1.2,a.x,a.y,a.x-a.vx*0.09,a.y-a.vy*0.09);
    }
    cargo(ctx,a,now);
  }
  for (const ship of ships)
    if (!ship.respawn && visible(ship,60)) tug(ctx,ship,ship.id===player?.id,now);
  for (const e of world.events)
    if (visible(e,180)) burst(ctx,e,(world.tick-e.tick)/60,world.sites);
  ctx.restore();

  // Constant screen-space captions, including at the smallest touch zoom.
  ctx.save();
  ctx.font = '600 ' + (width < 580 ? 10 : 11) + 'px ui-monospace, monospace';
  ctx.textAlign = 'center';
  ctx.lineWidth = 3;
  ctx.strokeStyle = '#060b15db';
  ctx.lineJoin = 'round';
  function label(o, caption, color, offset) {
    if (!visible(o, o.r)) return;
    const at = Math.round(width/2+(o.x-x)*zoom);
    const half = Math.min(90, ctx.measureText(caption).width/2)+7;
    const left = Math.max(half, Math.min(width-half, at));
    const top = Math.round(height/2+(o.y-y+offset)*zoom)+14;
    ctx.fillStyle = color;
    ctx.strokeText(caption,left,top,180);
    ctx.fillText(caption,left,top,180);
  }
  for (const s of world.stations)
    label(s,s.name.toUpperCase(),s.online ? mint : amber,92);
  for (const s of world.sites ?? [])
    if (s.discovered) label(s,s.name.toUpperCase(),s.online ? mint : lilac,92);
  for (const ship of ships) {
    if (ship.id === player?.id || ship.respawn) continue;
    const task = ship.job && width > 920 && !ship.distress ? ' · '+ship.job : '';
    label(ship,ship.name+task,ship.distress ? '#ff966f' : '#b1d4e9',ship.r);
  }
  ctx.restore();
}
