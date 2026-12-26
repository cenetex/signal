// The constructor loads above the frame press. Keep the approach between
// the tool cradles clear for pilots and the first ferrite seam.
import { stamp } from './assembly.mjs'
import { mineralColor } from './geology.mjs'

const ink='#061224', mint='#88ffdf', ice='#97eaff', amber='#ffbd60'
const clamp=p=>Math.max(0,Math.min(1,p))
const ease=p=>p*p*(3-2*p)

function lane(origin,site,id){
  const x=origin.x+36, y=origin.y-127
  const a=Math.atan2(site.y-y,site.x-x)
  // The last hop arches past Cinder instead of flying through its dock.
  const bend=id===3?-185:0
  return {x,y,dx:site.x-x-72*Math.cos(a),dy:site.y-y-72*Math.sin(a),bend}
}

function point(path,p){
  const {x,y,dx,dy,bend}=path
  const h=4*p*(1-p)
  return {x:x+p*dx,y:y+p*dy+bend*h*h,angle:Math.atan2(dy+8*bend*h*(1-2*p),dx)}
}

// Follow the same route on the way home. The simulation's phase is the
// only motion clock, so loading a save never sends the ship back to base.
export function lineShip(world){
  const l=world.line
  const site=l && world.stations[l.target]
  if(!site || l.phase==='waiting') return null
  const p=clamp(l.progress)
  const back=l.phase==='return'
  const u=l.phase==='assembly'?0:l.phase==='install'?1:ease(back?1-p:p)
  const ship=point(lane(l.origin,site,l.target),u)
  if(back) ship.angle+=Math.PI*(ease(clamp(p*10))+ease(clamp((p-.9)*10)))
  return {...ship,r:19}
}

function box(c,x,y,w,h,tone){
  c.fillStyle=tone
  c.fillRect(x-w*.5,y-h*.5,w,h)
}

function beacon(c,d,t,live){
  c.save()
  c.translate(d.x,d.y)
  c.rotate(d.angle)
  const light=live?mint:amber
  // The double block sweeps home only once a receiver is commissioned.
  c.globalAlpha*=.45+.2*Math.sin(t*3-d.x*.014)
  box(c,0,0,13,1,light)
  box(c,0,0,4,4,ink)
  box(c,0,0,2,2,light)
  box(c,((t*13)%16-8)*(live?-1:1),0,3,1.6,'#ecffff')
  c.restore()
}

function dock(c,o,active){
  const color=active?amber:mint
  c.save()
  c.translate(o.x+36,o.y-127)
  box(c,0,16,50,6,ink)
  box(c,0,15,48,2,'#59728b')
  for(const d of [-1,1]){
    box(c,d*19,19,7,12,ink)
    box(c,d*19,19,4,11,'#536782')
    box(c,d*19,13,7,3,color)
    box(c,d*24,5,4,18,ink)
    box(c,d*24,1,1.4,9,color)
    box(c,d*24,-3,3,2,'#eafffe')
  }
  c.restore()
}

function weld(c,x,y,t){
  for(let i=0;i<8;i++){
    const p=(t*4+i*.37)%1
    const a=i*2.4+Math.floor(t*4+i*.37)
    box(c,x+11*p*Math.cos(a),y+11*p*Math.sin(a),2-p,1.8-p,i%2?amber:ice)
  }
  box(c,x,y,6,4,'#61d8ff91')
  box(c,x,y,2,2,'#ffffff')
}

function moduleAt(c,kind,x,y){
  c.drawImage(stamp(kind),x-8,y-8,16,16)
}

function freighter(c,ship,l,t,empty){
  const p=clamp(l.progress)
  const back=l.phase==='return', install=l.phase==='install', building=l.phase==='assembly'
  c.save()
  c.translate(ship.x,ship.y)
  c.rotate(ship.angle)
  for(const side of [-1,1]){
    if(!install && !building){
      const len=(5+Math.sin(35*t))*Math.sin(Math.PI*p)
      box(c,-15-len,side*6.2,2*len,3,'#66e2ff7a')
      box(c,-15-len/2,side*6.2,len,1.4,ice)
    }
    moduleAt(c,'drive',-9,side*6.2)
  }
  moduleAt(c,'bridge',12,0)
  moduleAt(c,back || empty?'cargo':'frame',-2,0)
  if(back){
    for(const [x,y] of [[-5,1],[0,2],[-2,-2]]){
      box(c,x,y,5,5,ink)
      box(c,x,y,4,4,mineralColor({mineral:l.freight}))
      box(c,x-1,y-1,2,1,'#ffffd9')
    }
  }else if(!empty){
    // A folding mast is bolted to the deck, then extended into the
    // relay's nearest outer socket by the ship's forward work arm.
    const reach=install?ease(p)*16:0
    const y=building?-12*(1-ease(p)):0
    if(install) box(c,14,0,11,2,ice)
    const x=-2+reach
    box(c,x,y,6,11,ink)
    box(c,x,y,3,10,amber)
    for(const side of [-1,1]){
      box(c,x+1,y+side*3,9,1.6,ice)
      box(c,x+5,y+side*3,2,2,'#fcffed')
    }
    if(building) weld(c,x+2,y+3,t)
    if(install) weld(c,x+5,y,t)
  }
  c.restore()
}

export function drawLine(c,world,t){
  const l=world.line
  if(!l) return
  const ship=lineShip(world)
  if(!ship && !world.stage) return
  dock(c,l.origin,l.phase==='assembly')
  for(let i=1;i<world.stations.length;i++){
    const site=world.stations[i]
    if(!site.online && !(ship && i===l.target)) continue
    const path=lane(l.origin,site,i)
    if(site.online){
      const socket=point(path,1)
      c.save()
      c.translate(socket.x,socket.y)
      c.rotate(socket.angle)
      moduleAt(c,'drill',16,0)
      box(c,12,0,2,2,Math.sin(t*4)>0?mint:ice)
      c.restore()
    }
    const n=Math.ceil(Math.hypot(path.dx,path.dy)/150)
    for(let j=1;j<n;j++) beacon(c,point(path,j/n),t,site.online)
  }
  if(ship) freighter(c,ship,l,t,l.target<=world.stage && l.phase!=='install')
}
