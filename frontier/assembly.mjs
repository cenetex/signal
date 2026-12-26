// A deck is a set of edge-connected units. Project each solid once, then
// stamp it into the same plan in the editor, the slipway and free flight.
import { factoryLine } from './factory.mjs'
import { drawMachines } from './machines.mjs'
import { model, project } from './cel.mjs'
import { hexPoint, adjacent } from './hex.mjs'

const sides=[-1,1]
// Every skin uses the same six planar facets. Step the cubic walls inward
// towards the vertices. Limit raised details at the deck edge so the
// camera tilt never projects a loose voxel into an adjacent module.
export const pitch=24
export const vesselWidth=ship=>ship.level===1?200:224
const root3=Math.sqrt(3), radius=pitch/root3

export function shadeField(c,view){
  const w=view.width/view.zoom,h=view.height/view.zoom
  c.save()
  c.fillStyle='#020b1ac4'
  c.fillRect(view.x-w/2,view.y-h/2,w,h)
  c.restore()
}
const facets=[0,1,2,3,4,5]
const inset=(x,y)=>Math.max(Math.abs(x),Math.abs(x)/2+Math.abs(y)*root3/2)
function unit(raw,kind){
  const v={
    set(x,y,z,tone){
      if(inset(x+.34*z,.94*y-.36*z)<9.5) raw.set(x,y,z,tone)
    },
    box(x1,y1,z1,x2,y2,z2,tone){
      for(let z=z1;z<=z2;z++) for(let y=y1;y<=y2;y++)
        for(let x=x1;x<=x2;x++) this.set(x,y,z,tone)
    }
  }
  for(let x=-9;x<=9;x++) for(let y=-11;y<=11;y++){
    const d=inset(x,.94*y)
    if(d>9.5 || (kind==='hub' && d<4)) continue
    v.box(x,y,-2,x,y,0,d>8?'slate':'ink')
    if(kind==='hub'){
      v.box(x,y,1,x,y,2,d<5?'teal':d<7?'hull':'steel')
      if((Math.abs(y)<=1||Math.abs(Math.abs(x)*root3-Math.abs(y))<1.7) && d>5){
        v.box(x,y,3,x,y,4,'blue')
        if(d<7) v.set(x,y,5,'mint')
      }
    }
  }
  if(kind==='hub') return
  if(kind==='bridge'){
    for(let y=-7;y<=7;y++){
      const x=8-Math.floor(Math.abs(y)*.68)
      v.box(-7,y,1,x,y,2,'hull')
      v.set(x-2,y,3,'copper')
      if(Math.abs(y)<6){
        v.box(-5,y,3,x-3,y,3,'slate')
        v.box(x-5,y,4,x-4,y,4,y%3?'mint':'teal')
      }
    }
    v.box(-7,-3,3,-2,3,5,'steel')
    v.box(-6,-2,6,-3,2,6,'hull')
    v.box(-6,-1,7,-5,1,7,'gold')
    for(const d of sides){
      v.box(-7,d*7,3,-3,d*7,4,'slate')
      v.set(-6,d*7,5,'ice')
    }
  }else if(kind==='drive'||kind==='drive+'){
    const crystal=kind==='drive+'
    for(let i=-7;i<=7;i++){
      const h=i<1?6:7-Math.floor(i/2)
      v.box(i,-h,0,i,h,3,i%2?'steel':'slate')
    }
    for(const d of sides){
      const y=d*4
      v.box(-9,y-2,0,-7,y+2,3,'ink')
      v.box(-9,y-1,2,-9,y+1,3,crystal?'violet':'mint')
      v.box(-5,y-1,4,2,y+1,4,'hull')
      v.box(-3,y-1,5,-2,y+1,5,crystal?'violet':'copper')
    }
    for(let x=-7;x<=6;x++){
      const h=crystal?6-Math.abs(x)%4:4
      v.box(x,-1,3,x,1,h,crystal?'violet':'blue')
      v.set(x,0,h+1,'ice')
    }
  }else if(kind==='hangar'||kind==='hangar+'){
    v.box(-8,-8,0,8,8,1,'steel')
    v.box(-8,-5,2,8,5,2,'ink')
    for(const d of sides){
      v.box(-8,d*7,2,7,d*7,4,'hull')
      for(let x=-7;x<=7;x+=3){
        v.set(x,d*7,5,kind==='hangar+'?'blue':'gold')
        v.set(x,d*5,3,'mint')
      }
    }
    for(let x=-8;x<=8;x+=2) v.set(x,0,3,'steel')
  }else if(kind==='cargo'){
    for(const x of [-6,0,6]) for(const d of sides){
      const y=d*4
      v.box(x-2,y-3,1,x+2,y+3,3,x*d>0?'copper':'gold')
      for(const i of sides) v.box(x-2,y+2*i,4,x+2,y+2*i,4,'steel')
    }
  }else if(kind==='laser'){
    // A hot cutting rail between two tapered banks of cooling fins.
    v.box(-8,-5,1,4,7,2,'slate')
    for(const d of sides){
      for(let x=-8;x<=3;x++){
        const y=1+d*(x<0?6:5-Math.floor(x/2))
        v.box(x,Math.min(y,1+3*d),3,x,Math.max(y,1+3*d),4,'copper')
        if(x<0 && x%2) v.set(x,1+4*d,5,'gold')
      }
      v.box(-8,1+2*d,4,3,1+2*d,5,'ink')
      v.box(-6,1+2*d,6,-4,1+2*d,6,'hull')
    }
    v.box(-8,0,3,7,2,5,'copper')
    v.box(-6,1,6,7,1,6,'fire')
    v.box(3,-2,2,5,4,5,'steel')
    v.box(4,-2,6,4,4,6,'ink')
    v.box(6,0,6,7,2,6,'fire')
    v.set(7,1,7,'ice')
  }else if(kind==='tractor'){
    // A horseshoe of induction coils cradles a bright suspended core.
    for(let x=-9;x<=5;x++) for(let y=-7;y<=9;y++){
      const d=Math.hypot(x+1,y-1)
      if(d<4.5 || d>8.5 || (x>0 && Math.abs(y-1)<4)) continue
      v.box(x,y,1,x,y,3,'blue')
      v.set(x,y,4,x>=3?'hull':d<6?'mint':'teal')
      if(x>=4) v.set(x,y,5,'mint')
    }
    for(let x=-2;x<=2;x++) for(let y=-2;y<=2;y++){
      const d=Math.abs(x)+Math.abs(y)
      if(d>3) continue
      v.box(x,y+1,1,x,y+1,4,'blue')
      v.set(x,y+1,5,d>1?'mint':'ice')
    }
  }else if(kind==='mining'){
    for(const d of sides){
      const y=d*5
      v.box(-8,y-2,1,3,y+2,3,'teal')
      v.box(-6,y-1,4,-2,y+1,4,'ink')
      v.box(-5,y,5,-3,y,5,'mint')
      for(const i of sides){
        v.box(2,y+2*i,2,8,y+2*i,3,'hull')
        v.set(8,y+i,3,'gold')
      }
    }
    v.box(-6,-1,1,6,1,4,'steel')
    v.box(-3,-1,5,1,1,5,'teal')
  }else if(kind==='sorter'){
    // Three feed indicators and a forked diverter, also visible on
    // the part stamp before it is assigned to a particular stage.
    v.box(-8,-6,1,7,7,2,'steel')
    v.box(-7,-5,3,6,6,3,'ink')
    for(const d of sides){
      v.box(-6,1+5*d,4,4,1+5*d,4,'slate')
      for(let i=0;i<5;i++){
        v.box(i-1,1+d*i,4,i,1+d*i,5,'hull')
        v.set(i,1+d*i,6,'ice')
      }
    }
    for(const [i,tone] of ['rose','mint','gold'].entries())
      v.box(-7,-3+3*i,4,-5,-2+3*i,6,tone)
    v.box(-3,0,4,0,2,5,'steel')
    v.set(-1,1,6,'gold')
  }else if(kind==='refinery'){
    v.box(-7,-7,1,7,7,2,'copper')
    for(const d of sides) for(const i of sides){
      const x=4*d,y=4*i
      v.box(x-3,y-3,3,x+3,y+3,4,'slate')
      v.box(x-2,y-2,5,x+2,y+2,5,'copper')
      v.box(x-1,y-1,6,x+1,y+1,6,'fire')
    }
  }else if(kind==='drill'){
    for(const d of sides){
      v.box(-7,d*7,0,6,d*7,2,'steel')
      v.box(-6,d*7,3,-2,d*7,3,'gold')
      v.box(6,d*6,0,7,d*6,2,'copper')
      v.set(7,d*5,2,'fire')
    }
    v.box(-8,-5,1,-3,5,3,'slate')
    v.box(-7,-4,4,-5,4,4,'gold')
    for(let x=-3;x<=9;x++){
      const radius=Math.ceil((9-x)*.4)
      v.box(x,-radius,1,x,radius,4,x%2?'steel':'copper')
      v.set(x,radius,5,'gold')
    }
  }else if(kind==='workshop'){
    v.box(-8,-7,0,8,7,1,'steel')
    for(const d of sides){
      const y=d*4
      v.box(-8,y-2,2,7,y+2,3,'hull')
      v.box(-6,y-1,4,-4,y+1,6,'teal')
      v.set(-5,y,7,'ice')
      for(let x=-1;x<=7;x+=2) v.box(x,y-2,4,x,y+2,5,'slate')
    }
    v.box(-8,-1,2,8,1,3,'ink')
    for(let i=-6;i<=6;i+=3) v.set(i,0,4,'mint')
  }else if(kind==='slipway'){
    // Twin crane trusses supporting an unfinished keel.
    for(const d of sides){
      const y=d*7
      v.box(-9,y-1,0,8,y+1,2,'steel')
      for(let x=-8;x<=8;x++) v.set(x,y,3,x%2?'ink':'gold')
      v.box(-5,y-1,4,-3,y+1,4,'copper')
      v.box(-4,Math.min(0,y),5,-4,Math.max(0,y),5,'gold')
      v.set(8,y,4,'mint')
    }
    v.box(-7,-1,1,5,1,2,'slate')
    for(let x=-7;x<=6;x+=3) v.box(x,-4,2,x,4,3,'hull')
    v.set(-4,0,6,'ice')
  }else if(kind==='reactor'){
    // Shielding fins surround a recessed violet plasma chamber.
    for(let x=-8;x<=8;x++) for(let y=-9;y<=9;y++){
      const d=inset(x,y)
      if(d>8) continue
      v.box(x,y,1,x,y,3,d>6?'steel':'violet')
      if(d>6 && (x+y)%3) v.set(x,y,4,'hull')
      if(d<5) v.set(x,y,4,d>3?'ink':d>2?'mint':'ice')
    }
  }else if(kind==='anchor'){
    // Paired toothed jaws, with a high visibility cable drum between.
    for(const d of sides){
      const y=d*5
      v.box(-6,y-1,1,6,y+1,3,'steel')
      for(let x=-6;x<7;x++) v.set(x,y,4,(x+6)%4<2?'gold':'ink')
      for(const i of sides) v.box(i*6-1,Math.min(y,3*d),3,i*6+1,Math.max(y,3*d),5,'hull')
    }
    v.box(-3,-6,2,3,6,4,'slate')
    v.box(-2,-4,5,2,4,5,'copper')
    for(let y=-3;y<=3;y+=2) v.box(-2,y,6,2,y,6,'gold')
  }else if(kind==='battery'){
    v.box(-7,-7,1,0,7,3,'steel')
    for(const d of sides){
      const y=d*4
      v.box(-6,y-2,3,3,y+2,4,'slate')
      v.box(1,y-1,4,8,y+1,5,'hull')
      v.box(7,y-1,6,8,y+1,6,'rose')
      v.box(-6,y-1,5,-3,y+1,5,'rose')
    }
  }else{
    for(const d of sides){
      v.box(-8,d*6,0,8,d*6,3,'steel')
      for(let x=-7;x<=7;x++){
        const y=d*(6-Math.abs(x))
        v.box(x,y,1,x,y,3,'hull')
      }
      for(const x of [-6,6]) v.set(x,d*6,4,'gold')
    }
    v.box(-3,-2,1,3,2,3,'slate')
    v.box(-1,-1,4,1,1,4,'steel')
  }
}

const stamps=new Map(), plans=new Map()
function sheet(w,h){
  const image=document.createElement('canvas')
  image.width=w
  image.height=h
  const c=image.getContext('2d')
  c.translate(w/2,h/2)
  return c
}
// Raked side plates meet at the pointed vertices. Each edge has a dark
// hatch until a matching neighbour supplies the lock and its power line.
const rim=['#7b92ad','#465b74','#344765','#576c89','#d5e7ec','#a8bcd1']
const stripe={drive:'#41cfff','drive+':'#bd83ff',hangar:'#ffbb3b',cargo:'#ffe077',
  laser:'#ff8d26',tractor:'#64fff1',
  bridge:'#74ffdf',mining:'#4dd3be',battery:'#ff5775',refinery:'#ff8139',sorter:'#68e3ef',
  reactor:'#c48cff',anchor:'#ffc15c',hub:'#7ff6ff',workshop:'#f77746',drill:'#ffaa43',slipway:'#54a9ff'}
function hex(c,a,tone){
  c.fillStyle=tone
  c.beginPath()
  for(const i of facets){
    const t=Math.PI/3*i
    c.lineTo(Math.sin(t)*a*2/root3,Math.cos(t)*a*2/root3)
  }
  c.closePath()
  c.fill()
}
function bezel(c,kind){
  hex(c,11.91,'#050c1a')
  hex(c,11.52,'#192840')
  for(const i of facets){
    c.save()
    c.rotate(i*Math.PI/3)
    c.fillStyle=rim[i]
    c.beginPath()
    c.moveTo(11.32,-6.36)
    c.lineTo(11.32,6.36)
    c.lineTo(9.57,5.39)
    c.lineTo(9.57,-5.39)
    c.closePath()
    c.fill()
    bar(c,10.6,0,1.9,5.6,'#0b162b')
    bar(c,10.65,0,.68,4.05,stripe[kind]||'#a2b4cb')
    for(const d of sides){
      bar(c,10.34,4.8*d,.63,1.3,'#202941')
      bar(c,10.34,4.65*d,.54,.45,'#e5e6db')
    }
    c.restore()
  }
}
export function stamp(kind){
  if(!stamps.has(kind)){
    const c=sheet(224,224)
    c.scale(112/radius,112/radius)
    bezel(c,kind)
    project(c,model(v=>unit(v,kind)),0,1)
    stamps.set(kind,c.canvas)
  }
  return stamps.get(kind)
}
function bar(c,x,y,w,h,tone){
  c.fillStyle=tone
  c.fillRect(x-w/2,y-h/2,w,h)
}
function collar(c,x,y,angle,color){
  c.save()
  c.translate(x,y)
  c.rotate(angle)
  bar(c,0,0,6.1,7.4,'#061327')
  bar(c,0,0,5.8,6,'#364665')
  for(const d of sides){
    bar(c,1.95*d,0,1.12,7,'#9eb5c6')
    bar(c,0,2.1*d,3,1.18,color)
    bar(c,0,2.1*d,1.3,.55,'#fffdf8')
  }
  bar(c,0,0,5.4,2,'#0f213a')
  bar(c,0,0,5.4,.74,color)
  c.restore()
}

// Store only the current capital ships, nearby stations and editor plans.
// Each stamp is shared across liveries. The large public decks have a
// lower sampling rate so the fleet atlas stays small on mobile.
export function assembly(layout,color='#83eee3'){
  const key=color+layout.map(p=>p.kind+':'+p.x+','+p.y).join('|')
  const hit=plans.get(key)
  if(hit){
    plans.delete(key)
    plans.set(key,hit)
    return hit
  }
  const offsets=layout.map(p=>hexPoint(p.x,p.y))
  const xs=offsets.map(p=>p.x), ys=offsets.map(p=>p.y)
  const left=Math.min(...xs), right=Math.max(...xs)
  const top=Math.min(...ys), bottom=Math.max(...ys)
  const w=(right-left+1)*pitch, h=(bottom-top)*pitch+2*radius
  const scale=w>200||h>160?4:8
  const c=sheet(Math.ceil(w*scale),Math.ceil(h*scale))
  c.scale(c.canvas.width/w,c.canvas.height/h)
  const cells=offsets.map((p,i)=>({
    x:(p.x-(left+right)/2)*pitch,y:(p.y-(top+bottom)/2)*pitch,kind:layout[i].kind
  }))
  const drives=[], decks=[], links=[], lights=[]
  for(const p of cells){
    const {x,y,kind}=p
    c.drawImage(stamp(kind),x-radius,y-radius,2*radius,2*radius)
    if(kind==='bridge'||kind==='hub'){
      c.save()
      c.translate(x,y)
      for(const i of facets){
        bar(c,10.6,0,1.27,5.45,color)
        c.rotate(Math.PI/3)
      }
      c.restore()
    }
    if(kind==='drive'||kind==='drive+') drives.push(p)
    if(kind==='hangar'||kind==='hangar+') decks.push(p)
    if(stripe[kind]) lights.push(p)
  }
  // A pair can be joined along any of the six edges. Draw a shared collar
  // exactly once, never across a diagonal that only looks close.
  for(let i=0;i<cells.length;i++) for(let j=0;j<i;j++){
    if(!adjacent(layout[i],layout[j])) continue
    const a=cells[i], b=cells[j]
    const x=(a.x+b.x)/2, y=(a.y+b.y)/2
    collar(c,x,y,Math.atan2(b.y-a.y,b.x-a.x),color)
    links.push({x,y})
  }
  const result={image:c.canvas,w,h,drives,decks,lights,links,cells,line:layout.some(p=>p.kind==='refinery')?factoryLine(layout):null,hub:cells.find(p=>p.kind==='hub')}
  if(plans.size>=9) plans.delete(plans.keys().next().value)
  plans.set(key,result)
  return result
}

// Use the same centred plan, rotation and clearance as the flight sprite.
// Unmodified tugs and NPCs still emit from the middle of the ship.
export function toolOrigin(ship,kind){
  if(!ship.layout?.length) return ship
  const plan=assembly(ship.layout,'#ffb45f')
  const cell=plan.cells.find(p=>p.kind===kind)
  if(!cell) return ship
  const scale=29*ship.r/13/Math.max(plan.w,plan.h)
  const ca=Math.cos(ship.angle),sa=Math.sin(ship.angle)
  return {x:ship.x+(cell.x*ca-cell.y*sa)*scale,y:ship.y+(cell.x*sa+cell.y*ca)*scale}
}

// Local lights follow the cell they belong to. No animation allocates a
// new plan or changes the sprite cache.
function runningLights(c,plan,t){
  for(const {kind,x,y} of plan.lights){
    const phase=t*4+x*.15+y*.41
    const tone=stripe[kind]
    const size=.72+.25*Math.sin(phase)
    if(kind==='refinery'||kind==='workshop'){
      bar(c,x+4*Math.cos(phase),y,2.5,.7,'#fff7b5')
    }else if(kind==='reactor'){
      bar(c,x+1,y-1,4*size,4*size,'#dcffff')
    }else if(kind==='slipway'){
      bar(c,x-2.3,y-2+Math.sin(phase)*5,1.5,1.5,'#ceffff')
    }else if(kind==='drill'){
      bar(c,x+4*Math.sin(phase),y-1,.95,4,tone)
    }else{
      bar(c,x,y-11.9,size*2,size,tone)
    }
  }
  for(const {x,y} of plan.links){
    if(Math.sin(t*4+x*.1+y*.05)>.6) bar(c,x,y,.8,.8,'#deffff')
  }
}

// Match the position and radius at tractor release in world coordinates.
// At captain scale the ship has its own local hopper, not a tug-scale pose.
function machinery(c,plan,layout,camera,scale){
  if(!camera) return
  let flow=camera.flow
  if(flow?.source){
    const a=flow.source
    const drill=a.drill && plan.cells.find(p=>p.kind==='drill')
    let source
    if(drill) source={x:drill.x+7,y:drill.y+4,r:4}
    else if(scale && a.id) source={...a,x:a.x/scale+(plan.hub?.x||0),y:a.y/scale+(plan.hub?.y||0),r:a.r/scale}
    flow={...flow,source}
  }
  drawMachines(c,plan,layout,{flow,clock:camera.clock,line:plan.line,grit:camera.star?.grit})
  if(flow && !flow.input) freight(c,plan,layout,camera)
}

// Old saves contain an already-credited shipment in transit.
function freight(c,plan,layout,{flow,clock}){
  if(!(clock>=flow.start && clock<flow.end)) return
  const path=flow.path || [flow.from,flow.to]
  const progress=(clock-flow.start)/(flow.end-flow.start)*(path.length-1)
  const i=Math.floor(progress), f=progress-i
  const find=p=>plan.cells[layout.findIndex(cell=>cell.x===p.x && cell.y===p.y)]
  if(!path[i+1] || !adjacent(path[i],path[i+1])) return
  const a=find(path[i]), b=find(path[i+1])
  if(!a || !b) return
  const tone=flow.kind==='wafer'?'#6adaff':flow.kind==='coil'?'#ff8e39':'#ffe080'
  c.save()
  c.translate(a.x+(b.x-a.x)*f,a.y+(b.y-a.y)*f)
  c.rotate(Math.atan2(b.y-a.y,b.x-a.x))
  bar(c,0,0,8,6,'#09122b')
  bar(c,0,0,6.5,4.5,tone)
  bar(c,0,-1.6,6,.9,'#fffce6')
  if(flow.kind==='frame') bar(c,0,0,4,2,'#172039')
  c.restore()
}

export function drawAssembly(c,layout,width,color,ship,t=0,camera){
  if(!layout?.length) return
  const plan=assembly(layout,color)
  const {image,w,h,drives,decks}=plan
  const size=width/Math.max(w,h/.72)
  c.save()
  c.scale(size,size)
  if(ship && !(ship.rig && ship.anchored)){
    const boost=ship.boost || ship.phase==='warp'
    const reverse=ship.braking || ship.reverse
    for(const {x,y,kind} of drives) for(const d of sides){
      const power=boost?30:ship.thrust||reverse?15:4
      const len=power*(1+.1*Math.sin(t*24+y+d))
      for(let i=0;i<6;i++){
        const at=x+(reverse?6:-9)+(reverse?1:-1)*(i+.5)*len/6
        const span=(6-i)*(boost?.89:.65)
        bar(c,at,y+4*d,len/6+.15,span,kind==='drive+'?'#bc80ffbd':'#36bcffbd')
        bar(c,at,y+4*d,len/6+.15,span*.45,i<3?'#fdffff':'#87e5ff')
      }
    }
  }
  c.drawImage(image,-w/2,-h/2,w,h)
  if(ship) runningLights(c,plan,t)
  machinery(c,plan,layout,camera)
  if(ship && decks.length){
    const cols=Math.ceil(Math.sqrt(ship.capacity*2/decks.length))
    const rows=Math.ceil(ship.capacity/cols/decks.length)
    for(let i=0;i<Math.min(ship.loaded,ship.capacity);i++){
      const deck=decks[i%decks.length]
      const n=Math.floor(i/decks.length)
      const x=deck.x+1+((n%cols+.5)/cols-.5)*15
      const y=deck.y-1+((Math.floor(n/cols)+.5)/rows-.5)*7
      bar(c,x,y,11/cols,3.6/rows,i%6?'#e9e4d3':'#ffb942')
    }
  }
  c.restore()
}

// The intake, rather than the centre of the bounding box, is the point a
// pilot flies through. Even a one-sided arm leaves the beacon on the hub.
export function drawStation(c,layout,span,color,t=0,camera){
  const plan=assembly(layout,color)
  const {image,w,h,hub}=plan
  const x=hub?.x??0, y=hub?.y??0
  const scale=span/Math.max(w+2*Math.abs(x),h+2*Math.abs(y))
  c.save()
  c.scale(scale,scale)
  c.translate(-x,-y)
  c.drawImage(image,-w/2,-h/2,w,h)
  runningLights(c,plan,t)
  machinery(c,plan,layout,camera,scale)
  c.restore()
}
