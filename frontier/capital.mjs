// Free flight at capital scale. Everything is in the active ship's metres.
// The little mining ports, berths and shuttles on a deck are scenery.
import { fleetLayout } from './leviathan.mjs'
import { model, project } from './cel.mjs'
import { tug } from './hulls.mjs'
import { voxel } from './voxel.mjs'
import { assembly, drawAssembly, drawStation, vesselWidth, shadeField } from './assembly.mjs'

const tau=Math.PI*2, sides=[-1,1]
const ink='#060d1d', slate='#263651', steel='#647e98', silver='#b1c4cf', shell='#efeada'
const mint='#85ffe0', ice='#8fdcff', amber='#ffaf52', coral='#ff526b'

const cargoTint={ferrite:'#db6547',copper:'#ffaf52',silica:ice,gas:'#b792ff',jewel:mint,
  plate:silver,coil:amber,wafer:ice,frame:steel,motor:coral,controller:mint}

function block(c,x,y,w,h,tone){
  c.fillStyle=tone
  c.fillRect(x-w/2,y-h/2,w,h)
}
function plate(c,x,y,w,h,tone,z=4){
  block(c,x-z/2,y+z/2,w+z+2,h+z+2,ink)
  block(c,x-z/2,y+z/2,w+z,h+z,slate)
  block(c,x,y,w,h,tone)
  block(c,x,y-h/2+1,w,2,'#fffbe773')
  block(c,x,y+h/2-1,w,2,'#02162f63')
}
function circle(c,r,w,color,a=0,b=tau){
  c.strokeStyle=color
  c.lineWidth=w
  c.beginPath()
  c.arc(0,0,r,a,b)
  c.stroke()
}
function light(c,x,y,r,tone){
  const g=c.createRadialGradient(x,y,0,x,y,r*4)
  g.addColorStop(0,tone)
  g.addColorStop(1,'transparent')
  block(c,x,y,8*r,8*r,g)
  block(c,x,y,r*1.4,r,'#fffee2')
}

// Small craft and construction rails use a separate, fixed-size atlas.
const atlas=new Map()
function tile(key,size,build){
  if(atlas.has(key)) return atlas.get(key)
  const image=document.createElement('canvas')
  image.width=image.height=size*2
  const c=image.getContext('2d')
  c.translate(size,size)
  c.scale(2,2)
  build(c)
  atlas.set(key,image)
  return image
}
// Orbital facilities share the same hub, connectors and equipment as
// player designs. Their profiles stay distinct at a distant zoom.
const hub={x:0,y:0,kind:'hub'}
const facilities={
  station:[hub,{x:-1,y:0,kind:'slipway'},{x:1,y:0,kind:'drill'},{x:0,y:1,kind:'workshop'}],
  mine:[hub,{x:-1,y:0,kind:'cargo'},{x:1,y:0,kind:'drill'},
    {x:0,y:-1,kind:'mining'},{x:0,y:1,kind:'mining'}],
  refinery:[hub,{x:-1,y:0,kind:'refinery'},{x:1,y:0,kind:'refinery'},
    {x:0,y:-1,kind:'workshop'},{x:-1,y:1,kind:'workshop'},
    {x:-1,y:-1,kind:'cargo'},{x:0,y:1,kind:'cargo'}]
}
function port(c,p,t,level,tick,camera,rig){
  const color=p.color||mint
  const exchange=p.kind==='station'
  const plan=exchange&&!rig&&camera.station?.length?camera.station:facilities[p.kind]
  c.save()
  c.translate(p.x,p.y)
  c.scale(p.r/200,p.r/200)
  for(let i=0;i<6;i++) circle(c,200,2,color+'70',i*tau/6+.04,(i+1)*tau/6-.04)
  drawStation(c,plan,432,exchange?camera.house?.color||color:color,t)
  for(let i=0;i<4;i++){
    const a=i*tau/4+t*.27
    circle(c,43,3,color,a,a+.98)
    light(c,43*Math.cos(a),43*Math.sin(a),3,color)
  }
  if(p.ready>tick) circle(c,84,5,amber,-tau/4,tau*(.75-(p.ready-tick)/900))
  const count=level===1?8:16
  for(let i=0;i<count;i++){
    const a=i*2.4+t*(.12+.083*(i%3))
    const r=(i%2?101:189)+9*Math.sin(i+t*.7)
    c.save()
    c.rotate(a)
    block(c,r,-4,1.7,7,ice)
    block(c,r,0,4,7,i%3?shell:amber)
    if(level>1) block(c,r,1,9,3,steel)
    c.restore()
  }
  c.restore()
}

// Two amber construction rails bracket an unpowered hull. The forward
// edge of the plate follows the same progress value as the mission.
function truss(v){
  for(const d of sides){
    v.box(-9,3*d,0,9,3*d,1,'steel')
    v.box(-9,3*d,2,9,3*d,2,'slate')
    v.box(8*d,-3,2,8*d,3,3,'copper')
    for(let i=0;i<7;i++) v.set(d*(i+1),i-3,1,'steel')
  }
  v.box(-2,-3,1,2,-2,2,'gold')
  v.set(0,3,3,'fire')
}
function construction(c,image,width,height,progress,t){
  const trussTile=tile('rail',72,g=>project(g,model(truss),0,3.4))
  const half=width/2, beam=height*.48, edge=width*progress-half
  const count=14, step=width/count
  c.save()
  c.globalAlpha*=.21
  c.drawImage(image,-half,-height/2,width,height)
  c.restore()
  // Project the end profile as a sequence of open ribs on the keel.
  for(let i=0;i<count;i++){
    const x=-half+(i+.5)*step
    const span=beam*(.74-.33*Math.pow(x/half,4))
    block(c,x,0,9,2*span,slate)
    block(c,x+3,0,2,2*span,steel)
    for(const side of sides){
      block(c,x,side*span,step-2,7,steel)
      block(c,x+side*18,side*span*.65,6,span*.65,slate)
      block(c,x,side*span*.42,33,5,slate)
    }
  }
  for(const side of sides) plate(c,0,side*12,width,7,steel,3)
  // The clamp is the cut line. Reuse the finished sprite for every stage.
  if(progress>0) c.drawImage(image,0,0,image.width*progress,image.height,
    -half,-height/2,width*progress,height)
  plate(c,edge,0,10,2*beam,steel,3)
  block(c,edge+4,0,3,2*beam,amber)
  for(const side of sides){
    const y=side*beam
    block(c,0,y,width,21,ink)
    for(let i=0;i<count;i++){
      const x=(i+.5)*step-half
      c.drawImage(trussTile,x-step*.55,y-step*.55,step*1.1,step*1.1)
      block(c,x,y+side*16,step-7,3,(i+.5)/count<=progress?amber:slate)
    }
    for(const tip of sides) light(c,tip*half,y,6,amber)
    plate(c,edge,y,70,39,amber)
    plate(c,edge,y,41,25,ink,2)
    for(let i=-2;i<=2;i++) block(c,edge+i*7,y,3,17,silver)
    // Paired welding units sweep in opposite directions along the moving bridge.
    const weld=y*(.44+.28*Math.sin(t*1.72+side))
    const x=edge+23
    plate(c,x,weld,38,21,steel)
    plate(c,x,weld,24,13,amber,2)
    block(c,edge+7,weld,15,4,ice)
    light(c,edge,weld,7+2*Math.sin(t*14),ice)
    for(let i=0;i<7;i++){
      const f=(t*1.8+i/7)%1
      block(c,edge+f*(18+i*4),weld+f*(i-3)*9,4*(1-f),3,amber)
    }
  }
}

function jet(c,x,y,len,w,t){
  len*=1+.08*Math.sin(26*t+y)
  for(let i=0;i<5;i++){
    const h=(5-i)*w/5
    block(c,x-len*(i+.5)/5,y,Math.abs(len)/5+1,h,'#54cbffa1')
    if(i<4) block(c,x-len*(i+.5)/5,y,Math.abs(len)/5+1,h*.43,ice)
  }
}
// Draw the same hull through an approach, latch and change of frame.
// Construction reveals the very same plan the captain takes into flight.
function vessel(c,s,t,width,docking,cargo=0,refined=false,mineral,camera){
  const layout=fleetLayout(s)
  c.save()
  c.translate(s.x,s.y)
  c.rotate(s.angle||0)
  if(docking && s.building){
    const {image,w,h}=assembly(layout,s.color)
    const span=width*Math.min(1,.72*w/h)
    construction(c,image,span,span*h/w,Math.max(0,Math.min(1,s.progress||0)),t)
    c.restore()
    return
  }
  drawAssembly(c,layout,width,s.color,s,t,s.rig||s.modules?.includes('workshop')?camera:null)
  if(!docking){
    for(let i=0;i<cargo;i++){
      const x=(i-(cargo-1)/2)*7
      block(c,x,0,5,6,cargoTint[mineral]||amber)
      if(refined) block(c,x,-2,5,1.5,shell)
    }
    // Forward marker stays distinct from the ship's actual drift.
    c.beginPath()
    c.moveTo(width*.51,-7)
    c.lineTo(width*.56,0)
    c.lineTo(width*.51,7)
    c.strokeStyle=mint
    c.lineWidth=3
    c.stroke()
  }else{
    block(c,0,0,70,65,ink)
    circle(c,29,3,mint)
    for(let i=0;i<4;i++){
      const a=t*.6+i*tau/4
      circle(c,39,3,amber,a,a+.65)
      light(c,39*Math.cos(a),39*Math.sin(a),4,mint)
    }
    for(const side of sides) for(let i=0;i<6;i++){
      const x=side*(52+((i+6-t*2%6)%6)*16)
      for(let j=-3;j<=3;j++) block(c,x+side*Math.abs(j)*2,j*2,3,3,mint)
    }
  }
  c.restore()
}

export function dockHull(ctx,ship,now){
  vessel(ctx,ship,now,850,true)
}

function traffic(c,n,t){
  const hostile=n.kind==='raider', color=hostile?coral:n.color||ice
  const kind=n.kind==='hauler'?'gull':hostile?'pilot':'finch'
  const image=tile(kind,48,g=>project(g,model(v=>tug(v,kind)),0,2.7))
  const r=n.r||21
  c.save()
  c.translate(n.x,n.y)
  c.rotate(n.angle)
  if(n.disabled){
    // A silent drive and two expanding beacon pulses mark a disabled hauler.
    for(const phase of [0,.5]){
      const f=(t*.8+phase)%1
      circle(c,r+7+30*f,4*(1-f),amber)
    }
    light(c,0,0,r*.7,amber)
  }else jet(c,-r*.75,0,r,5,t)
  c.drawImage(image,-r,-r,2*r,2*r)
  if(hostile){
    for(const side of sides) plate(c,-3,side*r*.59,r*1.65,5,coral,1)
    circle(c,r+4,2,coral,-.75,.75)
    if(n.hp<36) circle(c,r+9,3,amber,-tau/4,-tau/4+tau*n.hp/36)
  }
  light(c,-r*.7,0,n.hit>0?10:4,n.hit>0 || n.disabled?amber:color)
  c.restore()
}

// The chain runs from the actual winch, even on an asymmetric hull.
function mooring(c,ship,rock,width){
  const plan=assembly(fleetLayout(ship),ship.color)
  const winch=plan.cells.find(p=>p.kind==='anchor')
  if(!winch) return
  const size=width/Math.max(plan.w,plan.h/.72)
  const a=ship.angle||0
  const x=ship.x+size*(winch.x*Math.cos(a)-winch.y*Math.sin(a))
  const y=ship.y+size*(winch.y*Math.cos(a)+winch.x*Math.sin(a))
  const dx=rock.x-x,dy=rock.y-y
  const length=Math.hypot(dx,dy)-rock.r*.72
  if(length<=0) return
  c.save()
  c.translate(x,y)
  c.rotate(Math.atan2(dy,dx))
  block(c,length/2,0,length,6,ink)
  block(c,length/2,0,length,2,silver)
  for(let i=8;i<length;i+=15) block(c,i,0,6,4,steel)
  plate(c,length,0,8,13,amber,2)
  c.restore()
}

export function capital(ctx,camera,now,field){
  const {ship,parent,level,shot}=field
  const dx=camera.width/(2*camera.zoom),dy=camera.height/(2*camera.zoom)
  const visible=(p,r)=>Math.abs(p.x-camera.x)<=dx+r && Math.abs(p.y-camera.y)<=dy+r
  ctx.save()
  // Distant service lamps pulse along the actual mine-to-exchange routes.
  // They end at the two intake rings so active convoys stay legible.
  const exchange=field.ports[0]
  for(const p of field.ports){
    if(p===exchange || p.kind==='station') continue
    const dx=exchange.x-p.x, dy=exchange.y-p.y
    const dist=Math.hypot(dx,dy)
    const free=dist-exchange.r-p.r
    if(free<=0) continue
    ctx.save()
    ctx.globalAlpha*=.24
    const count=Math.ceil(free/50)
    for(let i=0;i<count;i++){
      const f=(p.r+free*((i+(now*1.2)%1)/count))/dist
      const x=p.x+dx*f,y=p.y+dy*f
      if(visible({x,y},5)) block(ctx,x,y,4,4,p.color||mint)
    }
    ctx.restore()
  }
  for(const p of field.ports) if(visible(p,p.r*1.1)) port(ctx,p,now,level,field.tick,camera,ship.rig)
  if(parent && parent.level===level+1 && visible(parent,510)) dockHull(ctx,parent,now)
  for(let i=0;i<field.rocks.length;i++){
    const a=field.rocks[i]
    if(!visible(a,a.r*1.2)) continue
    ctx.save()
    ctx.translate(a.x,a.y)
    if(a.hit>0){
      const impact=Math.atan2(ship.y-a.y,ship.x-a.x)
      circle(ctx,a.r+4,2+a.hit*.32,amber,impact-.64,impact+.64)
    }
    ctx.rotate(.013*now*(i%2?-1:1))
    // Slowly spinning belt fragments share 12 baked poses.
    const seed=(field.seed+i*7)>>>0
    voxel(ctx,'capital:'+seed%12,seed%12,a.r,0)
    ctx.restore()
  }
  const width=vesselWidth(ship)
  if(ship.anchored && field.anchorRock){
    const anchor=field.anchorRock
    const rock=anchor.id==null?anchor:field.rocks.find(a=>a.id===anchor.id)
    if(rock) mooring(ctx,ship,rock,width)
  }
  for(const n of field.traffic) if(visible(n,60)) traffic(ctx,n,now)
  if(field.convoy) drawShipment(ctx,field,camera,now,visible)
  if(shot && shot.life>0){
    ctx.beginPath()
    ctx.moveTo(ship.x,ship.y)
    ctx.lineTo(shot.x,shot.y)
    ctx.strokeStyle='#ff764797'
    ctx.lineWidth=10
    ctx.stroke()
    ctx.strokeStyle='#fff5be'
    ctx.lineWidth=3
    ctx.stroke()
    light(ctx,shot.x,shot.y,10,amber)
  }
  if(camera.refit) shadeField(ctx,camera)
  vessel(ctx,ship,now,width,false,field.cargo,field.refined,field.mineral,camera)
  if(field.core) light(ctx,ship.x,ship.y,8,amber)
  ctx.restore()
}

// A moving string of lamps follows the current consignment. The slotted
// cargo rack, hull, captain callsign and escort radius use one manifest.
function drawShipment(c,field,camera,t,visible){
  const trip=field.convoy, n=trip.pilot, a=trip.attacker
  const start=field.ports[n.from], end=field.ports[0]
  const color=trip.protected?mint:a||trip.missed?coral:amber
  const open=field.mission==='patrol' && !trip.protected && !trip.missed
  c.save()
  c.globalAlpha=.54
  const lamps=Math.ceil(Math.hypot(end.x-start.x,end.y-start.y)/52)
  for(let i=0;i<lamps;i++){
    const k=(i+t*1.3)%lamps/lamps
    const q=trip.inbound?k:1-k
    block(c,start.x+q*(end.x-start.x),start.y+q*(end.y-start.y),5,5,color)
  }
  c.globalAlpha=1
  if(a && visible(a,50)){
    traffic(c,a,t)
    c.save()
    c.translate(a.x,a.y)
    c.rotate(a.angle)
    for(let i=0;i<3;i++){
      const x=42+i*13+(t*32)%13
      block(c,x,0,7,3,coral)
    }
    c.restore()
  }
  if(visible(n,200)){
    traffic(c,n,t)
    c.translate(n.x,n.y)
    if(open){
      c.globalAlpha=.32
      for(let i=0;i<8;i++) circle(c,190,2.5,color,i*tau/8,i*tau/8+.67)
      c.globalAlpha=1
      if(trip.contact) circle(c,49,4,mint,-tau/4,-tau/4+tau*trip.contact/66)
    }
    c.save()
    c.rotate(n.angle)
    const count=trip.missed?0:Math.min(trip.cargo,8)
    for(let i=0;i<count;i++) plate(c,(i-(count-1)/2)*9,0,8,13,cargoTint[trip.mineral]||amber,1)
    c.restore()
    c.scale(1/camera.zoom,1/camera.zoom)
    const caption=(field.mission==='patrol'?'':n.name.toUpperCase()+'  ')+
      (trip.missed?'LOST':trip.cargo+' '+(trip.mineral||'ore').toUpperCase()+' → '+trip.to.toUpperCase())
    c.font='bold 10px ui-monospace, monospace'
    c.textAlign='center'
    const y=n.r*camera.zoom+27
    block(c,0,y-3,caption.length*6.1+12,16,'#050c1ce0')
    c.fillStyle=color
    c.fillText(caption,0,y)
  }
  c.restore()
}
