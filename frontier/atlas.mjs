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

function circle(c,x,y,r,color,width=1) {
  c.beginPath();
  c.arc(x,y,r,0,tau);
  c.strokeStyle=color;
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
  for(let x=0;x<=W;x+=100) {
    line(c,x,0,x,H,'#729cce11');
    for(let y=30;y<H;y+=100) {
      line(c,x-3,y,x+3,y,'#91c8fc33');
      line(c,x,y-3,x,y+3,'#91c8fc33');
    }
  }
  for(let y=30;y<H;y+=100) line(c,0,y,W,y,'#729cce11');
  return backdrop;
}

function rgb(hex) {
  const value=parseInt(hex.slice(1),16);
  return [value>>16,(value>>8)&255,value&255];
}

// Small stepped globe with latitude bands and a three-tone terminator.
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
  for(let j=-5;j<=5;j++) for(let i=-5;i<=5;i++) {
    if(i*i+j*j>30) continue;
    const x=(i-0.5)*step, y=(j-0.5)*step;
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
    c.fillRect(x,y,step+0.1,step+0.1);
    c.fillStyle='#06162a46';
    c.fillRect(x,y+step-0.65,step,0.65);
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
  canvas.className='xportrait';
  canvas.setAttribute('aria-hidden','true');
  const c=canvas.getContext('2d');
  c.scale(3,3);
  planet(c,{...s,x:28,y:28});
  return canvas;
}

function bearing(c,x,y,angle,color,count) {
  c.save();
  c.translate(x,y);
  c.rotate(angle);
  c.beginPath();
  c.moveTo(9,0); c.lineTo(-7,-6); c.lineTo(-4,0); c.lineTo(-7,6);
  c.closePath();
  c.strokeStyle=ink;
  c.lineWidth=3;
  c.stroke();
  c.fillStyle=color;
  c.fill();
  c.restore();
  if(count) {
    c.font='bold 15px ui-monospace, monospace';
    c.textAlign='left';
    c.strokeStyle=ink;
    c.lineWidth=4;
    c.strokeText(count,x+9,y+5);
    c.fillStyle=color;
    c.fillText(count,x+9,y+5);
  }
}

function frame(c,s,tone,r) {
  for(const i of [-1,1]) for(const j of [-1,1]) {
    const x=s.x+i*r, y=s.y+j*r;
    line(c,x,y,x-i*9,y,tone,2.4);
    line(c,x,y,x,y-j*9,tone,2.4);
  }
}

function lanes(c,g,selected,source) {
  for(const s of g.stars) {
    if(!s.known || s.owner<0) continue;
    halo(c,s.x,s.y,111,g.empires[s.owner].color,0.25);
  }
  for(const a of g.stars) {
    if(!a.known) continue;
    for(const id of a.links) {
      const b=g.stars[id];
      if(id<=a.id || !b.known) continue;
      const active=a.id===source || b.id===source;
      const focus=a.id===selected || b.id===selected;
      const mine=a.owner>=0 && a.owner===b.owner;
      const color=active?ice:focus?'#b2dbee':mine?g.empires[a.owner].color:'#648ab2';
      line(c,a.x,a.y,b.x,b.y,ink,4);
      if(!active && (a.known<2 || b.known<2)) c.setLineDash([5,6]);
      line(c,a.x,a.y,b.x,b.y,color,active?2.2:1.45);
      c.setLineDash([]);
    }
  }
  for(const fleet of g.fleets) {
    const a=g.stars[fleet.from], b=g.stars[fleet.to];
    if(!a.known || !b.known || (fleet.owner!==0 && (a.known<2 || b.known<2))) continue;
    const t=1-(fleet.eta-0.5)/Math.max(1,fleet.total);
    const f=Math.max(0.32,Math.min(0.68,t));
    const color=g.empires[fleet.owner].color;
    const dx=b.x-a.x, dy=b.y-a.y, angle=Math.atan2(dy,dx);
    line(c,a.x,a.y,b.x,b.y,color,2.5);
    bearing(c,a.x+f*dx-7*Math.sin(angle),a.y+f*dy+7*Math.cos(angle),angle,color,fleet.ships);
  }
}

function system(c,g,s,selected,source) {
  if(!s.known) {
    halo(c,s.x,s.y,19,'#619bdc',0.26);
    circle(c,s.x,s.y,8,'#86a8d389');
    c.fillStyle='#98bbdd99';
    c.fillRect(s.x-1.75,s.y-1.75,3.5,3.5);
    return;
  }
  const empire=g.empires[s.owner], color=empire?.color ?? '#b8c9db';
  const target=g.stars[source]?.links.includes(s.id);
  c.fillStyle=ink;
  c.beginPath();
  c.arc(s.x,s.y,21,0,tau);
  c.fill();
  if(s.known<2) {
    halo(c,s.x,s.y,20,'#7ecbff',0.57);
    line(c,s.x-8,s.y,s.x+8,s.y,'#e0fbff',2);
    line(c,s.x,s.y-8,s.x,s.y+8,'#e0fbff',2);
    c.setLineDash([3,4]);
  } else {
    planet(c,s);
  }
  circle(c,s.x,s.y,21,color,empire?2.4:1);
  c.setLineDash([]);
  if(target) circle(c,s.x,s.y,25,ice,1.7);
  if(s.id===selected) frame(c,s,amber,29);
  if(s.id===source) frame(c,s,ice,25);
  if(s.id===g.location) bearing(c,s.x-36,s.y,0,'#ffffff');
  if(s.known===2 && s.ships>0) bearing(c,s.x+9,s.y-29,-Math.PI/2,color,s.ships);
  if(s.known===2 && s.relic) {
    c.save();
    c.translate(s.x-15,s.y-27);
    c.rotate(Math.PI/4);
    c.fillStyle=amber;
    c.fillRect(-5,-5,10,10);
    c.fillStyle=ink;
    c.fillRect(-2,-2,4,4);
    c.restore();
  }
}

// A native button remains above every detected body. It doubles as the
// caption so text stays crisp on small screens and at arbitrary zoom.
const rules=`
[data-atlas] {
  position:relative;isolation:isolate;min-width:640px;width:100%;aspect-ratio:1000/660;
  container-type:inline-size;touch-action:pan-x pan-y;
}
[data-atlas] canvas {display:block;position:absolute;inset:0;width:100%;height:100%;pointer-events:none}
[data-atlas] button[data-star] {
  position:absolute;display:block;transform:translate(-50%,-50%);width:6.8%;height:10.3%;
  margin:0;padding:0;border:0;min-height:0;background:transparent;box-shadow:none;
  border-radius:50%;color:var(--star);touch-action:pan-x pan-y;overflow:visible;
}
[data-atlas] button[data-star] span {
  display:block;position:absolute;left:50%;top:104%;transform:translate(-50%,-50%);
  font:bold 11px var(--mono,monospace);font-size:clamp(10.5px,1.51cqw,16px);
  text-shadow:0 0 4px #020711,0 1px 2px #020711;letter-spacing:.35px;
  white-space:nowrap;background:#050d19cd;padding:1px 3px;border-radius:2px;
}
[data-atlas] button[data-star]:is(:focus-visible,:hover) {
  z-index:2;outline:1px solid #d4fffaad;outline-offset:-1px;
  box-shadow:inset 0 0 16px #a1fbff36,0 0 14px #9fe7ff31;color:white;
}
`;

export function drawAtlas(host,g,selected,source,onPick) {
  const previous=host.querySelector('[data-atlas]');
  const focused=previous?.contains(document.activeElement) ? document.activeElement.dataset.star : null;
  const plane=document.createElement('div');
  plane.dataset.atlas='';
  plane.setAttribute('role','group');
  plane.setAttribute('aria-label','Star systems');
  const style=document.createElement('style');
  style.textContent=rules;
  const chart=surface();
  chart.setAttribute('aria-hidden','true');
  const c=chart.getContext('2d');
  c.drawImage(sky(),0,0);
  c.scale(2,2);
  lanes(c,g,selected,source);
  plane.append(style,chart);
  const buttons=new Map();
  for(const s of g.stars) {
    system(c,g,s,selected,source);
    if(!s.known) continue;
    const button=document.createElement('button');
    button.type='button';
    button.dataset.star=String(s.id);
    button.style.left=100*s.x/W+'%';
    button.style.top=100*s.y/H+'%';
    const empire=g.empires[s.owner];
    const tone=empire?.color ?? (s.known===2?'#e6effc':'#a7bdd1');
    button.style.setProperty('--star',s.id===selected?amber:tone);
    const label=document.createElement('span');
    label.textContent=s.name;
    button.append(label);
    const detail=[s.name,empire?.name ?? 'Unclaimed',s.known===2?s.type:'Unsurveyed'];
    if(s.known===2 && s.relic) detail.push('Relic');
    if(s.known===2 && s.ships) detail.push(s.ships+' ships');
    if(s.id===g.location) detail.push('Your tug');
    if(s.id===source) detail.push('Origin');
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
