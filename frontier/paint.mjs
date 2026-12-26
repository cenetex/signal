import { drawLine } from './lineart.mjs';
import { drawFoundry } from './foundry.mjs';
import { toolOrigin, assembly, drawStation, stamp, shadeField } from './assembly.mjs';
import { mineralColor } from './geology.mjs';
import { depth } from './depth.mjs';
import { capital, dockHull } from './capital.mjs';
import { convoy, carrierImage } from './leviathan.mjs';
import { armada, warshipImage } from './armada.mjs';
// World art is generated once in a bounded set of atlas tiles. Camera and
// sim coordinates never enter a cache key. No simulation state is modified.
import { model, project } from './cel.mjs';
import { tug as hull, cargo as load } from './hulls.mjs';
import { globe, rings } from './orbit.mjs';
import { ring, outpost } from './harbours.mjs';
import { voxel } from './voxel.mjs';
import { cutting, fracture } from './ejecta.mjs';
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
      // Band the nebula into low-contrast, stepped banks.
      const grainY = grain()*1.8;
      const bank = Math.round(dust*10)/10;
      pixels.data[p] = 4 + bank*(20-cold*17) + grainY;
      pixels.data[p+1] = 9 + bank*(11+cold*26) + grainY;
      pixels.data[p+2] = 20 + bank*(43+cold*5) + grainY;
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

function planet(c, size, moon) {
  c.translate(size/2,size/2);
  const radius=size/(moon ? 2.5 : 3.6);
  c.scale(radius,radius);
  aura(c,-0.37,-0.58,1.04,moon ? '#bd5947' : '#4a9bff',0.48);
  if (!moon) rings(c,false);
  project(c,model(v=>globe(v,moon)),0.22,moon ? 1/9.5 : 1/19.5);
  if (!moon) rings(c,true);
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
  const size = Math.min(w*1.06,h*0.95,1050);
  const small = Math.min(146,w*0.19,h*0.17);
  c.save();
  c.globalAlpha=0.76;
  c.drawImage(tile('moon',192,(g,n)=>planet(g,n,true)),
    w*0.19-small/2-x*0.023,h*0.21-small/2-y*0.023,small,small);
  c.drawImage(tile('giant',880,(g,n)=>planet(g,n,false)),
    w*0.91-size/2-x*0.066,h*0.845-size/2-y*0.066,size,size);
  c.restore();
  layer(tile('outerBelt',960,(g,n)=>belt(g,n,false)),940,0.24);
  layer(tile('innerBelt',1024,(g,n)=>belt(g,n,true)),1150,0.46);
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

// A distant belt passes behind the stations. Two layers move at different
// rates. The blue tint separates distant silhouettes from solid, warm ore.
function belt(c, size, near) {
  const rand=random(near?9127:43056)
  const tilt=near?-0.53:-0.45
  for(let i=0;i< (near?34:80);i++) {
    const x=rand()*size
    const y=(size*1.88+x*tilt+size*(rand()+rand()-1)*0.30)%size
    const r=near?4+23*rand()**3:2+9*rand()**3
    for (const ox of [0,x<size/2?size:-size]) for (const oy of [0,y<size/2?size:-size]) {
      if(x+ox < -r || x+ox >size+r || y+oy < -r || y+oy >size+r) continue
      c.save()
      c.translate(x+ox,y+oy)
      c.globalAlpha=near?0.72:0.48
      const variant=i%8
      voxel(c,'distant'+variant,variant,r,variant*0.4)
      for(let j=0;j<8;j++) {
        const d=r*(1.4+j*0.3)
        const a=i+j*2.37
        c.fillStyle=j%2?'#435774':'#8bb3e3'
        const width=r*(0.05+0.17*(j%3)/3)
        c.fillRect(Math.cos(a)*d,Math.sin(a)*d,width,width)
      }
      c.restore()
    }
  }
  c.globalCompositeOperation='source-atop'
  c.fillStyle=near?'#14264096':'#162841b8'
  c.fillRect(0,0,size,size)
  c.globalCompositeOperation='source-over'
}

const lilac = '#cabaff', rose = '#ff90ac';

// Atlas keys consist solely of model variants and a finite set of yaw
// frames. Apply the sub-frame turn on canvas for precise nose alignment.
const meshes = new Map();
function miniature(c, key, build, span, unit, yaw = 0, frames = 1) {
  if (!meshes.has(key)) meshes.set(key,model(build));
  const turn = Math.round(yaw*frames/TAU);
  const phase = (turn%frames+frames)%frames;
  const image = tile(key+':'+phase,span*3,(g,n)=>{
    g.translate(n/2,n/2);
    project(g,meshes.get(key),TAU*phase/frames,3*unit);
  });
  c.save();
  c.rotate(yaw-turn*TAU/frames);
  c.drawImage(image,-span/2,-span/2,span,span);
  c.restore();
}

const freight = Object.fromEntries(['mail','frame','buoy'].map(k=>[k,v=>load(v,k)]));

// A skimmable cloud has no solid surface. Square wisps spiral in as
// the hold fills. Its faint outer band marks the collector range.
function gasCloud(c,a,now){
  const reach=a.r+28, size=reach*(.5+.5*a.hp/a.maxHp);
  aura(c,0,0,size*1.6,'#a473ff',.85);
  for(let i=0;i<36;i++){
    const phase=i*2.4+now*.35*(i%2?1:-1);
    const radius=Math.sqrt(i/36)*size*.9;
    const r=2+size*(.14-.09*i/36);
    const x=radius*Math.cos(phase), y=radius*Math.sin(phase);
    c.fillStyle=['#905cf580','#dec6ff9c','#7742d585'][i%3];
    c.fillRect(x-r,y-r,r*2,r*2);
    c.fillStyle='#edd4ff70';
    c.fillRect(x-r,y-r,r*2,2);
  }
  for(let i=0;i<6;i++) arc(c,'#c3aeff80',1,reach,i*TAU/6,i*TAU/6+.53);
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
    miniature(c,'mail',freight.mail,36,2);
    for (const sign of [-1,1]) lamp(c,sign*15,0,1.5,rose);
    c.globalAlpha *= (1-beat)**2;
    for (const angle of [0,Math.PI]) arc(c,rose,1.7,19+beat*20,angle-0.43,angle+0.43);
  } else if (a.kind === 'frame') {
    c.scale(r/15,r/15);
    aura(c,0,0,43,lilac,0.67);
    miniature(c,'frame',freight.frame,40,2,a.angle,24);
    c.rotate(a.angle);
    lamp(c,-14,-7,1.75,lilac);
    lamp(c,14,7,1.75,lilac);
  } else if (a.kind==='rock' && a.mineral==='gas') {
    gasCloud(c,a,now);
  } else {
    const ore=a.kind==='ore', tint=a.mineral?mineralColor(a):amber;
    if (a.origin) {
      aura(c,0,0,2.9*r,rose,0.5);
      for (const t of [0,Math.PI]) arc(c,rose,1.3,r+5,t-0.47,t+0.47);
    } else if (ore) aura(c,0,0,2.7*r,tint,0.64);
    const heat=1-a.hp/a.maxHp;
    if (heat>0) aura(c,0,0,1.65*r,tint,heat*0.7);
    voxel(c,a.id,hash(a.id),r,a.angle,ore,heat,a.cut,a.cutPose,a.mineral);
  }
  c.restore();
}

function station(c, s, home, now, camera) {
  const rig=home && camera.dock?.rig;
  const layout=camera.station;
  c.save();
  c.translate(s.x,s.y);
  const color = s.online ? mint : amber;
  const intake = 92;
  aura(c,0,0,intake*1.35,color,s.online ? 0.22 : 0.08);
  c.setLineDash([2,5]);
  arc(c,color+'77',0.75,intake);
  c.setLineDash([]);
  c.scale(s.r/60,s.r/60);
  if(home && layout?.length) drawStation(c,layout,rig?336:176,color,now,camera);
  else {
    miniature(c,'ring'+home+s.online,v=>ring(v,home,s.online),152,4,home?-0.28:0.32,24);
    // Leave the throat clear for a tow. Relays light up six outer pods.
    for(let i=0;i<6;i++){
      const a=i*TAU/6;
      const kind=s.online?(i%2?'workshop':'hangar'):'frame';
      c.drawImage(stamp(kind),55*Math.cos(a)-16,55*Math.sin(a)-16,32,32);
    }
  }
  if (s.online) {
    c.rotate(-now*0.35);
    arc(c, '#082330', 3, 24);
    for (let i = 0; i < 3; i++) {
      c.rotate(TAU/3);
      arc(c,color,1.2,24,0,1.36);
      arc(c,color+'67',0.7,21,0,1.18);
      lamp(c,24,0,1.8,color);
    }
    const phase = (now*0.68)%1;
    arc(c, color+'55',0.8,6+(1-phase)*14);
  } else {
    c.rotate(Math.PI/4);
    line(c,amber,2,-7,0,7,0);
    line(c,amber,2,0,-7,0,7);
  }
  c.restore();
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
  miniature(c,'gantry'+level+haven,v=>outpost(v,level,haven),144,4);
  if(level) {
    // The founder's beacon, repair dock and market come online in order.
    const side=haven?-1:1;
    c.drawImage(stamp('hub'),-16,-16,32,32);
    if(level>=2) c.drawImage(stamp('slipway'),side*28-16,-16,32,32);
    if(level>=3) c.drawImage(stamp('cargo'),-side*28-16,-16,32,32);
  }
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
    c.save();
    c.translate(x,0);
    miniature(c,'buoy',freight.buoy,16,2.25);
    c.restore();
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

// Pulsed, stepped exhaust. The last blocks shed from the nozzle as
// discrete sparks, leaving the very end of the jet transparent.
function jet(c,x,y,angle,length,color,now) {
  if (length<0.5) return;
  c.save();
  c.translate(x,y);
  c.rotate(angle);
  const width = Math.min(5,length*0.25+1.2);
  aura(c,length*0.3,0,length*0.79,color,0.5);
  for(let i=0;i<5;i++){
    const edge=width*(1-i*0.15);
    const start=i*length/5;
    c.fillStyle=color+(i===4?'66':'dc');
    c.fillRect(start,-edge/2,length/5+0.1,edge);
    if (i<3) {
      c.fillStyle='#fffdea';
      c.fillRect(start,-edge*0.26,length/5+0.1,edge*0.52);
    }
  }
  const t=now*6%1;
  c.fillStyle=color+'99';
  c.fillRect(length*(1+0.3*t),-width*0.15,width*0.3,width*0.3);
  c.restore();
}

// Tug modules are small enough to read as a single dart. The two aft
// engine pods flank the working head and leave the tow line clear.
const tugPlans=new Map();
function tugSprite(fit){
  const key=fit||'cutter';
  if(!tugPlans.has(key)){
    const layout=[{kind:'bridge',x:0,y:0},{kind:'drive',x:-1,y:-1},
      {kind:'drive',x:-1,y:1},{kind:fit==='shield'?'frame':fit==='winch'?'cargo':'mining',x:1,y:0}];
    tugPlans.set(key,assembly(layout,amber).image);
  }
  return tugPlans.get(key);
}
function tug(c, ship, local, now, fitting=false) {
  const kind = local ? 'pilot' : ship.id==='npc1' ? 'gull' : ship.id==='npc2' ? 'finch' : 'crew';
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
  const plan=local && ship.layout?.length ? assembly(ship.layout,amber) : null;
  const scale=plan ? 29/Math.max(plan.w,plan.h) : 1;
  if (!fitting && !ship.distress) for (const sign of [-1,1]) {
    if(plan?.drives.length) {
      for(const drive of plan.drives)
        jet(c,(drive.x-10)*scale,(drive.y+4*sign)*scale,Math.PI,main,plume,now);
    } else jet(c,-12,6*sign,Math.PI,main,plume,now);
    jet(c,10,6*sign,0,retro,'#86dcff',now);
    // Opposing jets turn the tug. Matched jets cancel lateral velocity.
    const power = 10*(1+pulse*0.12);
    jet(c,8,6*sign,sign*Math.PI/2,power*Math.min(1,sign*(across-turn)),'#86dcff',now);
    jet(c,-8,9*sign,sign*Math.PI/2,power*Math.min(1,sign*(across+turn)),'#86dcff',now);
  }
  if(local){
    const image=plan?.image ?? tugSprite(ship.fit);
    const w=plan ? plan.w*scale : 26, h=plan ? plan.h*scale : w*image.height/image.width;
    // Dark clearance keeps a small pod visible against a bright port.
    if(plan){
      c.fillStyle='#031020bc';
      c.beginPath();
      c.arc(0,0,17,0,TAU);
      c.fill();
    }
    c.shadowColor='#010818';
    c.shadowBlur=7;
    c.drawImage(image,-w/2,-h/2,w,h);
    c.shadowBlur=0;
    if(!fitting) line(c,amber,plan?2:1.3,Math.min(w/2,9),0,14,0);
    if(!fitting) for(const side of [-1,1]) lamp(c,plan?-w*.4:-12,side*(plan?Math.min(h*.34,8):9),1.1,amber);
  }else{
    c.rotate(-ship.angle);
    miniature(c,kind,v=>hull(v,kind),40,2,ship.angle,48);
    c.rotate(ship.angle);
  }
  if (!fitting && !ship.distress) lamp(c,14,0,1.2,mint);
  c.restore();
}

function cable(c, ship, cargo, now) {
  c.save();
  const origin=toolOrigin(ship,ship.beam?'laser':'tractor');
  c.translate(origin.x,origin.y);
  const x = cargo.x-origin.x, y = cargo.y-origin.y;
  c.rotate(Math.atan2(y,x));
  const d = Math.max(0, Math.hypot(x,y)-cargo.r*0.86);
  if (ship.beam) {
    line(c,'#ff7c2433',7,0,0,d,0);
    line(c,amber,2.3,0,0,d,0);
    line(c,'#fffae1',0.95,0,0,d,0);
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
  if (e.type==='break') return fracture(c,e,age);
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
      if (i%3===0 && (impact || e.type==='death')) {
        const side=(1-t)*(2+rand()*3);
        c.fillStyle=color;
        c.fillRect(distance,0,side,side);
        c.fillStyle='#fffdea';
        c.fillRect(distance,0,side,side*0.3);
      } else line(c,i%3 ? color : '#fffdf1',rand()+0.45,distance,0,distance+6*(1-t),0);
      c.restore();
    }
  } else {
    arc(c,color,1.25,16+t*14);
  }
  c.restore();
}

// The closest two hulls are all the eye can resolve. Every larger jump
// changes the unit of length, keeping the canvas and coordinates bounded.
function flotilla(c,v,player,t,clock) {
  const jump=v.phase==='warp', held=v.phase!=='waiting';
  const age=(clock-v.boarded)/60;
  const f=held?Math.min(1,age/Math.max(2,Math.min(5,v.level+1))):0;
  const layers=Math.max(0,v.level-1);
  // Travel through a few visible bays, then skip subpixel tiers.
  const depth=(v.commandDepth?1:f)*Math.min(3,layers);
  const current=1+Math.floor(depth);
  const blend=depth%1;
  const below=v.level>4 && current>2?current+v.level-4:current;
  const ship=(level,overlay=false)=>{
    const manifest=level===v.level?v:{...v,layout:null,level,patrol:0,raiders:[],capacity:96,loaded:76};
    if(level===1){
      convoy(c,manifest,t);
      if(held) tug(c,{...player,x:0,y:0,angle:0,grace:0,thrust:false,boost:false},true,t);
    } else armada(c,{...manifest,overlay},t);
  };
  if(jump){
    for(let i=0;i<104;i++){
      const y=((i*2477)%1700)-850;
      const x=1300-((t*(1200+i*13)+i*947)%2700);
      line(c,i%6?'#7cafff7a':'#e0fff8',1+i%3,x,y,x+90+i%180,y);
    }
  }
  if(blend>0){
    const next=v.level>4&&current===2?v.level-1:below+1;
    c.save();
    const zoom=1+4*(1-blend)**2;
    c.scale(zoom,zoom);
    c.globalAlpha=Math.min(1,blend*2.3);
    ship(next,true);
    c.restore();
  }
  c.save();
  const z=0.035+0.965*(1-blend)**2;
  c.scale(z,z);
  ship(below);
  c.restore();
  if(v.raiders.length){
    // Illuminate the selected battery and its actual nearest target.
    const side=v.side, target=v.raiders.find(r=>r.side===side);
    const x=side*490;
    lamp(c,x,0,16,amber);
    if(target){
      c.save(); c.translate(target.x,target.y);
      arc(c,amber,5,46,0,TAU*target.hp/48);
      c.restore();
    }
    if(v.shot){
      const s=v.shot;
      line(c,'#ff753870',14,490*s.side,0,s.x,s.y);
      line(c,'#fff3ad',4,490*s.side,0,s.x,s.y);
    }
  }
}

// The yard hangs behind the flight plane. Its keel is anchored to the
// refinery, so the ring remains the only physical docking target.
function gantry(v) {
  for(const s of [-1,1]){
    v.box(-6,4*s,0,6,4*s,1,'slate');
    v.box(-5,4*s,2,5,4*s,2,'steel');
    v.box(-5,4*s,3,-3,4*s,3,'copper');
    v.box(3,4*s,3,5,4*s,3,'copper');
    v.set(0,4*s,3,'mint');
    for(let i=0;i<5;i++){
      v.set((i+1)*s,i-2,0,'steel');
      v.set((i+1)*s,2-i,0,'steel');
    }
  }
  v.box(-1,-3,1,1,3,1,'ink');
  v.box(0,-3,2,0,3,2,'gold');
}
function welder(v){
  v.box(-2,-1,0,2,1,0,'steel');
  v.box(-1,-1,1,1,1,1,'gold');
  v.set(0,0,2,'ice');
  for(const s of [-1,1]){
    v.box(-1,2*s,0,2,2*s,0,'slate');
    v.set(2,2*s,1,'fire');
  }
}

// Reuse the same full-scale sprites as the passage. Progress only moves
// the travelling crane and its cut line, never the sprite cache key.
export function slipway(c,yard,t){
  const ready=yard.stage==='moored', dread=yard.level>=2;
  const plan=yard.layout?.length?assembly(yard.layout,yard.color):null;
  const image=plan?.image ?? (dread?warshipImage(yard):carrierImage(yard));
  const span=dread?420:320+(yard.capacity===192?42:yard.capacity===96?22:0);
  const w=plan?span*Math.min(1,.72*plan.w/plan.h):span;
  const h=w*image.height/image.width, r=w/2;
  const p=ready?1:Math.max(0,Math.min(1,yard.progress));
  const front=-r+w*(.1+.9*p);
  const x=90,y=-153;
  const signal=ready?mint:amber;
  c.save();
  // Floodlit service spine descends from the slipway to the active ring.
  line(c,ink,12,0,y,0,-28);
  for(const side of [-1,1]) line(c,'#40556d',2,side*5,y,side*5,-28);
  for(let i=0;i<6;i++) {
    const at=-108+((t*25+i*11)%66);
    line(c,signal+'ae',2,-2,at,2,at);
  }
  c.translate(x,y);
  c.scale(1,.72);
  // Skeletal ribs are still visible ahead of the armoured sections.
  if(!ready){
    c.save();
    c.globalAlpha*=.23;
    c.drawImage(image,-r,-h/2,w,h);
    c.restore();
    for(let i=0;i<17;i++){
      const u=-r+(i+.5)*w/17;
      const span=h*(i%2 ? .23 : .32);
      line(c,'#4c779b',3,u,-span,u,span);
      line(c,'#213f5a',5,u-7,-span,u+7,-span);
      line(c,'#213f5a',5,u-7,span,u+7,span);
    }
    for(const side of [-1,1]) line(c,'#8bbed3',3,-r,side*8,r,side*8);
  }
  // The copper trusses are in two identical rows. Draw from a single
  // voxel stamp to keep the number of projected faces independent of time.
  const count=dread?16:13;
  for(const side of [-1,1]){
    const at=side*(h*.5+7);
    line(c,'#213f5a',4,-r,at,r,at);
    for(let i=0;i<=count;i++){
      c.save();
      c.translate(-r+w*i/count,at);
      miniature(c,'gantry',gantry,44,2);
      c.restore();
    }
    for(const end of [-1,1]) lamp(c,end*r,at,3.5,signal);
  }
  c.save();
  if(!ready){
    c.beginPath();
    // A stepped leading edge keeps the cut legible across large jumps
    // in delivered material. The spine reaches the nose first.
    for(let i=-4;i<=4;i++)
      c.rect(-r,(i-.5)*h/9,front+r+12-4*Math.abs(i),h/9+.5);
    c.clip();
  }
  c.drawImage(image,-r,-h/2,w,h);
  c.restore();
  if(ready){
    // The sign is painted on the gantry, away from any flight labels.
    c.fillStyle=ink;
    c.fillRect(-53,h*.5-2,106,19);
    c.fillStyle=mint;
    c.font='bold 13px ui-monospace,monospace';
    c.textAlign='center';
    c.fillText((yard.name || (dread?'Warship':'Carrier')).toUpperCase(),0,h*.5+12,98);
    for(const side of [-1,1]) lamp(c,side*r*.86,0,3+Math.sin(3*t),mint);
  }else{
    line(c,ink,10,front,-h/2,front,h/2);
    line(c,'#ff9239',5,front,-h/2,front,h/2);
    for(const side of [-1,1]){
      const u=front+17+5*Math.cos(t*2), v=side*h*(.31+.11*Math.sin(t*2.5));
      const hit=side*h*(.18+.12*Math.sin(t*3));
      c.save();
      c.translate(u,v);
      miniature(c,'welder',welder,20,2.4);
      c.restore();
      line(c,'#abf4ff',1.4,u,v,front,hit);
      lamp(c,front,hit,4+1.4*Math.sin(t*27),'#75e9ff');
      for(let i=0;i<8;i++){
        const f=(t*1.8+i*.37)%1, a=i*2.4;
        c.fillStyle=i%2?amber:'#fdffd5';
        c.fillRect(front+Math.cos(a)*f*25,hit+Math.sin(a)*f*25,3*(1-f),3*(1-f));
      }
    }
  }
  c.restore();
}

function neighbours(c,camera,t,player){
  const s=camera.star, house=camera.house;
  if(!s) return;
  // Local flag flies above the anchorage. Green cutters range further from
  // their nest while tribute is unpaid. Gold is carried towards the hoard.
  const tone=house.color;
  line(c,'#9ab6ce',1.6,-26,-53,-26,-90);
  c.fillStyle=tone;
  c.fillRect(-26,-90,25,15);
  c.fillStyle=ink;
  c.font='bold 12px monospace';
  c.fillText(house.symbol,-18,-78);
  for(let i=0;i<s.goblins;i++){
    const a=i*2.4+t*.35;
    const d=120+Math.cos(t*.53+i)*(s.paid?18:62);
    c.save();
    c.translate(d*Math.cos(a),d*Math.sin(a));
    c.rotate(a+Math.PI/2);
    for(const side of [-1,1]){
      c.fillStyle='#36483e';c.fillRect(-10,side*5-2,14,5);
      c.fillStyle='#a2e478';c.fillRect(1,side*5-1,6,3);
    }
    c.fillStyle='#79b769';c.fillRect(-6,-4,10,8);
    lamp(c,5,0,1.7,s.paid?amber:'#b0ff97');
    c.restore();
  }
  const raid=camera.raid;
  if(raid) {
    tug(c,{...raid,thrust:true},false,t);
    lamp(c,raid.x,raid.y,4,'#ff475b');
    if(raid.fleet.cut) {
      line(c,amber,2,player.x,player.y,raid.x,raid.y);
      c.save();
      c.translate(raid.x,raid.y);
      arc(c,amber,3,23,0,TAU*raid.fleet.cut/75);
      c.restore();
    }
  }
  for(let i=0;i<s.patrol;i++){
    const a=t*.28+i*2.8;
    const d=215;
    const x=d*Math.cos(a),y=d*Math.sin(a);
    tug(c,{id:'guard',x,y,r:9,angle:a+Math.PI/2,thrust:true},false,t);
    lamp(c,x,y,2.7,tone);
  }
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
  // At first the pilot sees only the ship. Unmask the actual flight
  // scene as the build controls fade, without swapping in a cutscene.
  if(camera.building && !camera.exposure){
    ctx.fillStyle='#020b1aab';
    ctx.fillRect(0,0,width,height);
    ctx.translate(width/2,height/2);
    ctx.scale(zoom,zoom);
    ctx.translate(-x,-y);
    tug(ctx,player,true,now,true);
    ctx.restore();
    return;
  }
  if(camera.building) ctx.globalAlpha=camera.exposure;
  if(camera.star && !camera.voyage) depth(ctx,camera,now,camera.field?.level||0,camera.seed);
  if(world.tint) aura(ctx,width*0.72,height*0.2,width*0.8,world.tint,0.22);
  ctx.translate(width/2,height/2);
  ctx.scale(zoom,zoom);
  ctx.translate(-x,-y);
  const v=camera.voyage;
  const locked=v && v.phase!=='waiting';
  if(camera.field && !locked){
    capital(ctx,camera,now,{...camera.field,parent:camera.dock});
    ctx.restore();
    return;
  }
  if(camera.dock && !camera.dock.rig && !v && !(camera.dock.building && camera.yard?.level===1) && visible(camera.dock,360)){
    const b=camera.dock;
    ctx.save();
    ctx.translate(b.x,b.y);
    const extent=b.building?.46:.64;
    ctx.scale(extent,extent);
    ctx.globalAlpha=b.building?.56:.85;
    dockHull(ctx,{...b,x:0,y:0},now);
    ctx.restore();
  }
  if((locked && v.commandDepth) || v?.phase==='warp' || (locked && v.level>1 && camera.clock-v.boarded>60)){
    flotilla(ctx,v,player,now,camera.clock);
    ctx.restore();
    return;
  }
  if(!v && camera.yard && !(camera.dock?.rig && camera.yard.level===1) && visible({x:90,y:-153},250)) slipway(ctx,camera.yard,now);
  express(ctx,world,now,visible);
  signal(ctx,world,now);
  drawLine(ctx,world,now);
  for (const s of world.stations) if (visible(s,s===home && camera.dock?.rig?175:125)) station(ctx,s,s===home,now,camera);
  for(const lot of camera.star?.infeed||[]){
    if(lot.source?.id && visible(lot.source,40))
      cargo(ctx,{...lot.source,kind:'ore',mineral:lot.input,hp:1,maxHp:1},now);
  }
  for (const s of world.sites ?? []) if (visible(s)) salvage(ctx,s,now);
  if(camera.bay && visible({x:192,y:0},155)){
    ctx.save();
    ctx.translate(192,0);
    drawFoundry(ctx,now,camera.bay.lines);
    ctx.restore();
  }
  // Let the tractor fade as the claw takes the strain. A queued lot
  // belongs to the dock and must never pull a departing ship back.
  const f=camera.flow;
  if(f?.source?.towed && f.source.arrived===f.start && !player.tow && !player.beam &&
      !player.respawn && camera.clock<f.grabEnd && !v){
    const phase=(camera.clock-f.start)/(f.grabEnd-f.start);
    if(phase<.45){
      ctx.save();
      ctx.globalAlpha*=Math.min(1,(.45-phase)*9);
      cable(ctx,player,f.source,now);
      ctx.restore();
    }
  }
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
    if (a.kind==='rock' && a.hp<a.maxHp)
      for (const miner of ships) if (miner.beam===a.id) cutting(ctx,a,miner,world.tick);
  }
  if(v) flotilla(ctx,v,player,now,camera.clock);
  else neighbours(ctx,camera,now,player);
  for (const ship of ships)
    if (!(camera.refit && ship===player) && !locked && !ship.respawn && visible(ship,60)) tug(ctx,ship,ship.id===player?.id,now);
  for (const e of world.events)
    if (visible(e,180)) burst(ctx,e,(world.tick-e.tick)/60,world.sites);
  if(camera.refit){
    if(camera.building){
      ctx.globalAlpha=(1-camera.exposure)*.67;
      ctx.fillStyle='#020b1a';
      ctx.fillRect(x-width/(2*zoom),y-height/(2*zoom),width/zoom,height/zoom);
      ctx.globalAlpha=1;
    }
    else shadeField(ctx,camera);
    tug(ctx,player,true,now,true);
  }
  ctx.restore();

  if(v || camera.refit) return;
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
    const radio=camera.radio;
    if (radio && left-half<radio.right && top>=radio.top-5 && top<=radio.bottom+8) return;
    ctx.fillStyle = color;
    ctx.strokeText(caption,left,top,180);
    ctx.fillText(caption,left,top,180);
  }
  for (const s of world.stations) if(s!==home || !camera.dock?.rig)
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
