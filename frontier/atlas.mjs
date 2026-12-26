import { hexPoint } from './hex.mjs';
// Sector map. Geometry lives in the generator's 1000 × 660 coordinates.
// The star field is baked once. Neither fog nor fleet positions touch it.
const W=1000, H=660, tau=2*Math.PI;
const ice='#91ffdf', amber='#ffbd71', ink='#060d19';
let backdrop;

function halo(c,x,y,r,color,strength) {
  const glow=c.createRadialGradient(x,y,0,x,y,r);
  glow.addColorStop(0,color);
  glow.addColorStop(1,'transparent');
  c.save();
  c.globalAlpha=strength;
  c.fillStyle=glow;
  c.fillRect(x-r,y-r,2*r,2*r);
  c.restore();
}

function line(c,x1,y1,x2,y2,tone,width=1) {
  c.strokeStyle=tone;
  c.lineWidth=width;
  c.beginPath();
  c.moveTo(x1,y1);
  c.lineTo(x2,y2);
  c.stroke();
}

// Pointy hexes share the shipyard's odd-row projection. Keep the route
// endpoints at their exact chart coordinates so lanes never cross a pin.
const half=Math.sqrt(3)/2;
function hex(c,x,y,r) {
  const w=r*half;
  c.beginPath();
  c.moveTo(x,y-r);
  c.lineTo(x+w,y-r/2);
  c.lineTo(x+w,y+r/2);
  c.lineTo(x,y+r);
  c.lineTo(x-w,y+r/2);
  c.lineTo(x-w,y-r/2);
  c.closePath();
}
function ring(c,x,y,r,tone,width=1) {
  hex(c,x,y,r);
  c.strokeStyle=tone;
  c.lineWidth=width;
  c.stroke();
}

function surface() {
  const el=document.createElement('canvas');
  el.width=2*W;
  el.height=2*H;
  return el;
}

function sky() {
  if (backdrop) return backdrop;
  backdrop=surface();
  const c=backdrop.getContext('2d');
  c.scale(2,2);
  c.fillStyle='#040917';
  c.fillRect(0,0,W,H);
  let seed=603;
  const rnd=()=>((seed=(Math.imul(1664525,seed)+1013904223)>>>0)/4294967296);
  // Torn bands of cool dust behind the unexplored systems.
  for(let i=0;i<200;i++) {
    const x=rnd()*W, y=520-x*0.41+70*Math.sin(x*0.009)+(rnd()-0.5)*190;
    halo(c,x,y,40+rnd()*145,x<580?'#185981':'#535091',0.1);
  }
  for(let i=0;i<1750;i++) {
    const x=rnd()*W, y=rnd()*H, k=rnd()**5;
    const tone=rnd()>0.15?'#acdfff':'#fab885';
    c.globalAlpha=0.1+0.65*k;
    c.fillStyle=tone;
    c.fillRect(x,y,0.7+k,0.7+k);
    if(k>0.96) {
      halo(c,x,y,9,tone,0.28);
      line(c,x-3,y,x+3,y,tone,0.65);
      line(c,x,y-3,x,y+3,tone,0.65);
    }
  }
  c.globalAlpha=1;
  const pitch=56;
  for(let j=-7;j<=7;j++) for(let i=-10;i<=10;i++) {
    const p=hexPoint(i,j);
    const x=W/2+p.x*pitch, y=H/2+p.y*pitch;
    ring(c,x,y,pitch/Math.sqrt(3),'#85c7ec12',.85);
    if((i+2*j)%5===0){
      hex(c,x,y,1.4);
      c.fillStyle='#a5c8df59';
      c.fill();
    }
  }
  return backdrop;
}

function rgb(hex) {
  const value=parseInt(hex.slice(1),16);
  return [value>>16,(value>>8)&255,value&255];
}

// Hex relief globe with latitude bands and a three-tone terminator.
// Features depend only on a surveyed star's ID and class.
function planet(c,s) {
  const gas=s.type==='Gas', base=rgb(s.color);
  const step=gas?3:2.75;
  c.save();
  c.translate(s.x,s.y);
  halo(c,0,0,36,s.color,0.38);
  if(gas) {
    c.beginPath();
    c.ellipse(0,0,23,6,-0.42,Math.PI,tau);
    c.strokeStyle='#ffe3b699';
    c.lineWidth=2;
    c.stroke();
  }
  for(let j=-6;j<=6;j++) for(let i=-6;i<=6;i++) {
    const p=hexPoint(i,j);
    if(p.x*p.x+p.y*p.y>30) continue;
    const x=p.x*step, y=p.y*step;
    const noise=Math.cos(i*1.43+s.id*3+j*0.86)+Math.sin(j*1.17-i*0.35);
    const side=i*0.7+j+noise*0.5;
    const tone=side<-3?1.15:side<1?0.86:side<3?0.53:0.29;
    const polar=Math.abs(j)>=4 && noise>0;
    let rock=base;
    if(s.type==='Terran') rock=polar?[225,254,246]:noise>0?[90,208,142]:[57,144,215];
    if(s.type==='Ocean' && (polar || noise>1.45)) rock=[180,242,247];
    if(s.type==='Forge' && Math.abs(noise)>0.55) rock=[124,83,92];
    if(s.type==='Ice' && noise>0.28) rock=[214,246,255];
    if(gas && Math.cos(j*1.85+i*0.39)>0) rock=[255,207,160];
    const light=side<-4?37:3;
    c.fillStyle='rgb('+rock.map(v=>Math.min(255,Math.round(v*tone+light))).join(',')+')';
    const r=step/Math.sqrt(3);
    hex(c,x,y,r+.12);
    c.fill();
    c.beginPath();
    c.moveTo(x-step/2,y+r/2);
    c.lineTo(x,y+r);
    c.lineTo(x+step/2,y+r/2);
    c.strokeStyle='#06162a5c';
    c.lineWidth=.45;
    c.stroke();
  }
  if(gas) {
    c.beginPath();
    c.ellipse(0,0,23,6,-0.42,0,Math.PI);
    c.strokeStyle='#ffdeb5eb';
    c.stroke();
  }
  c.restore();
}

export function portrait(s) {
  const canvas=document.createElement('canvas');
  canvas.width=canvas.height=168;
  canvas.className='port-globe';
  canvas.setAttribute('aria-hidden','true');
  const c=canvas.getContext('2d');
  c.scale(3,3);
  (s.known===1?echo:planet)(c,{...s,x:28,y:28});
  return canvas;
}

function bearing(c,x,y,angle,color) {
  c.save();
  c.translate(x,y);
  c.rotate(angle);
  c.beginPath();
  c.moveTo(10,0); c.lineTo(-7,-6); c.lineTo(-4,0); c.lineTo(-7,6);
  c.closePath();
  c.strokeStyle=ink;
  c.lineWidth=3;
  c.stroke();
  c.fillStyle=color;
  c.fill();
  c.restore();
}

function frame(c,s,tone,r) {
  c.save();
  c.shadowColor=tone;
  c.shadowBlur=8;
  c.setLineDash([r*.55,r*.45]);
  c.lineDashOffset=r*.275;
  ring(c,s.x,s.y,r,tone,2.8);
  c.restore();
}

function centre(g) {
  const seen=g.stars.filter(s=>s.known);
  const x=seen.map(s=>s.x), y=seen.map(s=>s.y);
  const a=Math.min(...x), b=Math.max(...x), u=Math.min(...y), v=Math.max(...y);
  const z=Math.max(1,Math.min(2.65,730/(b-a),425/(v-u)));
  if(z===1) return {...g,size:1};
  return {...g,size:Math.min(1.75,z),stars:g.stars.map(s=>!s.known?s:
    {...s,x:500+(s.x-(a+b)/2)*z,y:314+(s.y-(u+v)/2)*z})};
}

function echo(c,s) {
  halo(c,s.x,s.y,44,'#85caff',0.64);
  for(const [x,y] of [[0,15],[15,0],[6,6],[6,-6]]) line(c,s.x-x,s.y-y,s.x+x,s.y+y,'#e1f9ff',1.6);
  ring(c,s.x,s.y,4,'white',4);
}

function lanes(c,g,path) {
  for(const s of g.stars) {
    if(s.known===2 && !s.stale) halo(c,s.x,s.y,115,g.empires[s.owner].color,s.owner===0?0.095:0.24);
  }
  for(const a of g.stars) for(const id of a.links) {
    if(!a.known || !g.stars[id].known || id<=a.id) continue;
    const b=g.stars[id];
    const direct=a.id===g.location || b.id===g.location;
    const local=a.owner===b.owner && a.owner>0;
    const color=direct?ice:local?g.empires[a.owner].color:'#6385a6';
    line(c,a.x,a.y,b.x,b.y,ink,5);
    if(a.known<2 || b.known<2 || a.stale || b.stale) c.setLineDash([2,8]);
    else if(!a.patrol || !b.patrol) c.setLineDash([6,6]);
    line(c,a.x,a.y,b.x,b.y,color,direct?2.8:1.55);
    c.setLineDash([]);
  }
  // A raid is already moving before it lands. Its arrow points toward the
  // port that can still call a patrol this watch.
  for(const f of g.fleets) {
    const a=g.stars[f.from], b=g.stars[f.to];
    if(a.known<2 || b.known<2 || a.stale || b.stale) continue;
    const angle=Math.atan2(b.y-a.y,b.x-a.x), color=g.empires[f.owner].color;
    const x=(a.x+b.x)/2-12*Math.sin(angle), y=(a.y+b.y)/2+12*Math.cos(angle);
    halo(c,x,y,22,color,0.5);
    bearing(c,x,y,angle,color);
  }
  for(let i=1;i<path.length;i++) {
    const a=g.stars[path[i-1]], b=g.stars[path[i]];
    if(!a.known || !b.known) continue;
    line(c,a.x,a.y,b.x,b.y,'#ffa53a36',11);
    line(c,a.x,a.y,b.x,b.y,amber,3);
    bearing(c,(a.x+b.x)/2,(a.y+b.y)/2,Math.atan2(b.y-a.y,b.x-a.x),amber);
  }
}

function system(c,g,s,selected) {
  const color=s.known===1?'#b7deff':g.empires[s.owner].color;
  const nearby=g.stars[g.location].links.includes(s.id);
  c.fillStyle=ink;
  hex(c,s.x,s.y,23);
  c.fill();
  if(s.known===1) echo(c,s);
  else planet(c,s);
  if(s.stale || s.known===1) c.setLineDash([3,4]);
  ring(c,s.x,s.y,23,color,s.owner===0?1.4:2.6);
  c.setLineDash([]);
  if(nearby) ring(c,s.x,s.y,28,ice,1.6);
  if(s.id===selected) frame(c,s,amber,34);
  if(s.id===g.location) {
    ring(c,s.x,s.y,28,ice,2.2);
    bearing(c,s.x-38,s.y,0,ice);
  }
  if(s.known===2 && s.relic) {
    c.save();
    c.translate(s.x-22,s.y-22);
    hex(c,0,0,6);
    c.fillStyle=ink;
    c.fill();
    c.strokeStyle=amber;
    c.lineWidth=2.5;
    c.stroke();
    c.restore();
  }
}

// A native button remains above every detected body. It doubles as the
// caption so text stays crisp on small screens and at arbitrary zoom.
const rules=`
[data-atlas] {
  position:relative;isolation:isolate;min-width:660px;width:100%;aspect-ratio:1000/660;
  container-type:inline-size;touch-action:pan-x pan-y;
}
[data-atlas] canvas {display:block;position:absolute;inset:0;width:100%;height:100%;pointer-events:none}
[data-atlas] button[data-star] {
  position:absolute;display:block;transform:translate(-50%,-50%);width:6.8%;height:10.3%;
  margin:0;padding:0;border:0;min-height:0;background:transparent;box-shadow:none;
  border-radius:50%;color:var(--star);touch-action:pan-x pan-y;overflow:visible;
}
[data-atlas] button[data-star] span {
  display:block;position:absolute;left:50%;top:114%;transform:translate(-50%,-50%);
  font:bold 11px var(--mono,monospace);font-size:clamp(10.5px,1.47cqw,16px);
  text-shadow:0 0 4px #020711,0 1px 2px #020711;letter-spacing:.35px;
  white-space:nowrap;background:#050d19cd;padding:1px 3px;border-radius:2px;
}
[data-atlas] button[data-star] b {
  position:absolute;top:11%;right:3%;width:34%;height:34%;display:grid;place-items:center;
  font:bold clamp(12px,1.8cqw,20px)/1 system-ui;color:var(--flag);clip-path:var(--hex);background:#070e1e;
}
@media(prefers-reduced-motion:no-preference){
  @keyframes whisper{0%,100%{opacity:.4;transform:scale(.65)}50%{opacity:1;transform:scale(1)}}
  [data-atlas] [data-rumour]::before{content:'';position:absolute;inset:20%;background:radial-gradient(white,#93daff55,transparent 70%);animation:whisper 2.8s infinite}
}
[data-atlas] button[data-star]:is(:focus-visible,:hover) {
  z-index:2;outline:none;color:white;
}
[data-atlas] button[data-star]:is(:focus-visible,:hover)::after {
  content:'';position:absolute;inset:0 6%;clip-path:var(--hex);pointer-events:none;
  background:radial-gradient(transparent 45%,#8deaff55 65%,#c6fffd 75%);
}
[data-atlas] button[data-star][aria-pressed=true] span {background:#2c2017}

`;

export function drawAtlas(host,g,selected,path,onPick,shipments=[]) {
  g=centre(g);
  const previous=host.querySelector('[data-atlas]');
  const focused=previous?.contains(document.activeElement) ? document.activeElement.dataset.star : null;
  const plane=document.createElement('div');
  plane.dataset.atlas='';
  plane.style.minWidth=Math.ceil(660/g.size)+'px';
  plane.setAttribute('role','group');
  plane.setAttribute('aria-label','Star systems');
  const style=document.createElement('style');
  style.textContent=rules;
  const chart=surface();
  chart.setAttribute('aria-hidden','true');
  const c=chart.getContext('2d');
  c.drawImage(sky(),0,0);
  c.scale(2,2);
  lanes(c,g,path);
  for(const r of shipments){
    const a=g.stars[r.from], b=g.stars[r.to];
    if(!a?.known || !b?.known) continue;
    const angle=Math.atan2(b.y-a.y,b.x-a.x), color=r.threat || r.failed?'#ff7063':'#86ffca';
    const x=(a.x+b.x)/2+12*Math.sin(angle), y=(a.y+b.y)/2-12*Math.cos(angle);
    halo(c,x,y,22,color,0.5);
    bearing(c,x,y,angle,color);
  }
  plane.append(style,chart);
  const buttons=new Map();
  for(const s of g.stars) {
    if(!s.known) continue;
    c.save();
    c.translate(s.x,s.y);
    c.scale(g.size,g.size);
    c.translate(-s.x,-s.y);
    system(c,g,s,selected);
    c.restore();
    const button=document.createElement('button');
    button.type='button';
    button.dataset.star=String(s.id);
    button.style.left=100*s.x/W+'%';
    button.style.top=100*s.y/H+'%';
    const empire=g.empires[s.owner];
    button.style.width=6.8*g.size+'%';
    button.style.height=10.3*g.size+'%';
    if(s.known===1) button.dataset.rumour='';
    const tone=s.known===1?'#b7deff':empire.color;
    const pennant=document.createElement('b');
    pennant.textContent=s.known===1?'?':s.stale?'◷':empire.symbol;
    button.style.setProperty('--flag',tone);
    button.append(pennant);
    button.style.setProperty('--star',s.id===selected?amber:tone);
    const label=document.createElement('span');
    label.textContent=g.level>1?s.name.split(' ')[0]:s.name;
    button.append(label);
    const detail=s.known===1?[s.name,'Rumour']:[s.name,empire.name,s.type];
    if(s.known===2 && s.relic) detail.push('Relic');
    if(s.known===2 && s.ships) detail.push(s.ships+' ships');
    if(s.id===g.location) detail.push('Your location');
    if(s.stale) detail.push('Stale report');
    else if(s.known===2) detail.push(s.patrol?'Patrolled':'Unpatrolled',s.danger+'% ambush risk');
    for(const r of shipments) if(r.from===s.id || r.to===s.id) detail.push(r.captain+' · '+r.status);
    button.title=detail.join(' · ');
    button.setAttribute('aria-label',detail.join(', '));
    button.setAttribute('aria-pressed',String(selected===s.id));
    button.onclick=()=>onPick(s.id);
    buttons.set(s.id,button);
    plane.append(button);
  }
  const moved=previous?.querySelector('[aria-pressed=true]')?.dataset.star!==String(selected);
  host.replaceChildren(plane);
  if(focused!=null) buttons.get(Number(focused))?.focus({preventScroll:true});
  // Only move the chart when changing targets. Advancing time keeps the
  // player's pan even if the currently selected colony is off-screen.
  const target=g.stars[selected];
  if(moved && target && host.clientHeight && host.scrollHeight>host.clientHeight) {
    const y=host.scrollHeight*target.y/H;
    if(y<host.scrollTop+40 || y>host.scrollTop+host.clientHeight-40)
      host.scrollTop=y-host.clientHeight/2;
  }
  if(moved && target && host.clientWidth && host.scrollWidth>host.clientWidth) {
    const x=host.scrollWidth*target.x/W;
    if(x<host.scrollLeft+38 || x>host.scrollLeft+host.clientWidth-38)
      host.scrollLeft=x-host.clientWidth/2;
  }
}
