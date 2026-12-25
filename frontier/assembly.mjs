// A deck is a set of edge-connected units. Project each solid once, then
// stamp it into the same plan in the editor, the slipway and free flight.
import { model, project } from './cel.mjs'

const sides=[-1,1]
function unit(v,kind){
  if(kind==='hub'){
    // Open pressure ring with four raised docking towers.
    for(let x=-9;x<=9;x++) for(let y=-9;y<=9;y++){
      const r=x*x+y*y
      if(r<16||r>90) continue
      v.box(x,y,-2,x,y,1,'slate')
      v.set(x,y,2,r<29?'teal':r<65?'hull':'steel')
      if(Math.min(Math.abs(x),Math.abs(y))<2){
        v.box(x,y,2,x,y,4,'blue')
        if(r<56) v.set(x,y,5,'mint')
      }
    }
    return
  }
  v.box(-7,-6,-2,7,6,0,'ink')
  v.box(-6,-7,-1,6,7,0,'slate')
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
const pitch=22, scale=8
export function stamp(kind){
  if(!stamps.has(kind)){
    const c=sheet(24*scale,24*scale)
    project(c,model(v=>unit(v,kind)),0,scale)
    stamps.set(kind,c.canvas)
  }
  return stamps.get(kind)
}
function bar(c,x,y,w,h,tone){
  c.fillStyle=tone
  c.fillRect(x-w/2,y-h/2,w,h)
}
function collar(c,x,y,across,color){
  c.save()
  c.translate(x,y)
  if(across) c.rotate(Math.PI/2)
  bar(c,0,0,15,11,'#061327')
  bar(c,0,0,15,8,'#526685')
  bar(c,0,0,15,5,'#293852')
  for(const d of sides){
    bar(c,d*2,0,1.5,9,'#a2b6c6')
    bar(c,0,d*3,2,1,color)
  }
  c.restore()
}

// Cache a handful of complete plans. Editing one cell, including dragging
// an existing unit, reuses every voxel stamp. Manifest changes are live.
export function assembly(layout,color='#83eee3'){
  const key=color+layout.map(p=>p.kind+':'+p.x+','+p.y).join('|')
  if(plans.has(key)) return plans.get(key)
  const xs=layout.map(p=>p.x), ys=layout.map(p=>p.y)
  const left=Math.min(...xs), right=Math.max(...xs)
  const top=Math.min(...ys), bottom=Math.max(...ys)
  const w=(right-left)*pitch+24, h=(bottom-top)*pitch+24
  const c=sheet(w*scale,h*scale)
  c.scale(scale,scale)
  const cells=layout.map(p=>({
    x:(p.x-(left+right)/2)*pitch,y:(p.y-(top+bottom)/2)*pitch,kind:p.kind
  }))
  const drives=[], decks=[]
  for(const p of cells){
    const {x,y,kind}=p
    if(cells.some(q=>q.y===y && q.x===x-pitch)) collar(c,x-pitch/2,y,false,color)
    if(cells.some(q=>q.x===x && q.y===y-pitch)) collar(c,x,y-pitch/2,true,color)
    if(kind==='drive'||kind==='drive+') drives.push(p)
    if(kind==='hangar'||kind==='hangar+') decks.push(p)
  }
  for(const {x,y,kind} of cells){
    c.drawImage(stamp(kind),x-12,y-12,24,24)
    if(kind==='bridge') bar(c,x-2,y-2.5,1.4,5,color)
  }
  const result={image:c.canvas,w,h,drives,decks,hub:cells.find(p=>p.kind==='hub')}
  if(plans.size>=6) plans.delete(plans.keys().next().value)
  plans.set(key,result)
  return result
}

export function drawAssembly(c,layout,width,color,ship,t=0){
  if(!layout?.length) return
  const {image,w,h,drives,decks}=assembly(layout,color)
  const size=width/Math.max(w,h/.72)
  c.save()
  c.scale(size,size)
  if(ship){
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
export function drawStation(c,layout,span,color){
  const {image,w,h,hub}=assembly(layout,color)
  const x=hub?.x??0, y=hub?.y??0
  const scale=span/Math.max(w+2*Math.abs(x),h+2*Math.abs(y))
  c.drawImage(image,(-w/2-x)*scale,(-h/2-y)*scale,w*scale,h*scale)
}
