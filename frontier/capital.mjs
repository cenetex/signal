// Free flight at capital scale. Everything is in the active ship's metres.
// The little mining ports, berths and shuttles on a deck are scenery.
import { carrierImage } from './leviathan.mjs'
import { warshipImage } from './armada.mjs'
import { model, project } from './cel.mjs'
import { ring } from './harbours.mjs'
import { tug } from './hulls.mjs'
import { voxel } from './voxel.mjs'
import { sockets, utility } from './modules.mjs'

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

// Only the three station floor plans and the constituent modules go into
// this atlas. Flag colours, traffic, cargo and animation stay off the key.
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
function portRing(c,x,y,d){
  const image=tile('ring',132,g=>project(g,model(v=>ring(v,true,true)),-.28,3.6))
  c.drawImage(image,x-d/2,y-d/2,d,d)
}

// The industrial wedges are separate pressurized blocks. Each has a
// peripheral mining port and two terraced habitation towers.
function wedge(v){
  for(const sign of sides){
    for(let j=0;j<5;j++){
      const y=(j+2)*sign, top=5-Math.abs(j-2)
      v.box(-6,y,-1,5,y,1,'slate')
      v.box(-4,y,2,2,y,top,'steel')
      v.set(-3,y,top+1,'hull')
      v.set(2,y,top+1,'ink')
      v.set(4,y,2,j%2?'gold':'copper')
    }
    v.box(-7,sign*5,0,-6,sign*5,4,'blue')
    v.set(-6,sign*5,5,'mint')
  }
  v.box(-7,-1,0,7,1,2,'ink')
  v.box(-6,0,3,4,0,3,'teal')
  v.box(5,-2,-1,7,2,1,'slate')
}

function wheel(c){
  circle(c,132,54,ink)
  circle(c,132,45,steel)
  circle(c,131,37,slate)
  circle(c,152,2,ice)
  const tower=tile('district',76,g=>project(g,model(wedge),0,3.6))
  for(let i=0;i<16;i++){
    c.save()
    c.rotate(tau*i/16)
    if(i%2===0){
      plate(c,93,0,76,18,steel)
      block(c,93,0,70,7,ink)
      block(c,93,0,70,2,mint)
      c.drawImage(tower,90,-38,76,76)
      portRing(c,167,0,46)
    }else{
      plate(c,127,0,38,33,silver)
      for(let k=-2;k<=2;k++){
        plate(c,133,k*6,42-3*Math.abs(k),5,k===0?amber:slate,1)
        block(c,141,k*6,4,2,ice)
      }
    }
    c.restore()
  }
}

function industrial(c,mine){
  const trim=mine?amber:'#8eafff'
  for(const s of sides){
    plate(c,s*104,0,103,78,steel,10)
    for(const d of sides){
      const x=s*109,y=d*82
      plate(c,x,y,40,118,silver)
      if(mine){
        // Open truss, bucket line and paired ore bins.
        block(c,x,y,31,112,ink)
        for(let i=-3;i<=3;i++){
          plate(c,x+(i%2?6:-6),y+i*14,19,12,i%2?amber:'#cb562c',2)
          block(c,x,y+i*14,38,2,steel)
        }
        portRing(c,x,d*140,65)
      } else {
        // Stacks of square superconducting fins around a narrow hot core.
        for(let i=0;i<7;i++){
          const yy=d*(47+i*13)
          plate(c,x,yy,86-i*4,10,slate)
          block(c,x,yy,76-i*4,3,trim)
        }
        plate(c,x,y,12,114,steel)
        block(c,x,y,5,108,ice)
        light(c,x,d*146,7,ice)
      }
    }
    portRing(c,s*131,0,76)
    for(let j=-3;j<=3;j++) plate(c,j*15,s*88,11,44-j*j*2,j%2?steel:trim,3)
  }
}
function stationTile(kind){
  return tile(kind,400,c=>{
    if(kind==='station') wheel(c)
    else industrial(c,kind==='mine')
    circle(c,69,32,ink)
    circle(c,69,26,steel)
    for(let i=0;i<12;i++){
      const a=i*tau/12
      circle(c,68,20,i%3?shell:'#cb6a38',a+.025,a+.48)
      circle(c,69,8,slate,a+.07,a+.45)
      circle(c,69,2,ice,a+.09,a+.36)
    }
    circle(c,53,7,ink)
    circle(c,50,2,mint)
  })
}
function port(c,p,t,level,tick){
  const color=p.color||mint
  c.save()
  c.translate(p.x,p.y)
  c.scale(p.r/200,p.r/200)
  c.drawImage(stationTile(p.kind),-200,-200,400,400)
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
// Symmetric mounts share one small voxel sprite per fitting. The collars
// straddle the outer armour belts without hiding the ship's landing bay.
function kit(v,kind){
  v.box(-10,-3,-1,9,3,0,'ink')
  v.box(-9,-3,1,8,3,1,'slate')
  if(kind==='refinery'){
    for(const x of [-6,0,6]){
      v.box(x-2,-4,1,x+2,4,2,'copper')
      v.box(x-2,-3,3,x+2,3,3,'ink')
      for(let j=-2;j<=2;j+=2) v.box(x-1,j,4,x+1,j,4,'fire')
    }
  }else if(kind==='hangar+'){
    v.box(-9,-5,1,9,5,1,'steel')
    v.box(-8,-4,2,8,4,2,'ink')
    for(let j=-2;j<=2;j++){
      const x=j*3
      v.box(x,-2,3,x,2,3,'blue')
      v.set(x,2,4,'mint')
    }
    for(const y of sides) v.box(-8,y*4,3,8,y*4,3,'hull')
  }else if(kind==='cargo'){
    for(let i=-2;i<=2;i++){
      const x=i*4
      v.box(x-1,-4,1,x+1,4,3,i%2?'hull':'gold')
      for(const y of sides) v.box(x-1,2*y,4,x+1,2*y,4,'steel')
    }
  }else if(kind==='battery'){
    v.box(-8,-4,1,-1,4,3,'steel')
    for(const sign of sides){
      const y=sign*2
      v.box(-7,y-1,3,4,y+1,4,'slate')
      v.box(3,y,4,10,y,4,'hull')
      v.set(10,y,4,'rose')
      v.box(-7,y,5,-4,y,5,'rose')
    }
  }else if(kind==='drive+'){
    for(let i=-4;i<=4;i++){
      const length=4-Math.floor(Math.abs(i)/2)
      v.box(i*2,-length,1,i*2,length,3,i%2?'violet':'steel')
    }
    v.box(-10,-1,4,5,1,4,'ice')
    v.box(-9,0,5,7,0,5,'violet')
  }else{
    // Three sockets with pilot lights and two forked grapple arms apiece.
    for(const x of [-7,0,7]){
      v.box(x-2,-3,1,x+2,3,2,'teal')
      v.box(x-1,-2,3,x+1,2,3,'ink')
      v.set(x,0,4,'mint')
      for(const d of sides) v.box(x+d,3,2,x+d,5,3,'hull')
    }
  }
}
function attachments(c,s,width,t){
  const count=sockets(s)
  const step=width*(count===2?.30:count===3?.235:.192)
  const size=step*1.13
  for(let i=0;i<count;i++){
    const k=utility(s,i)
    if(!k) continue
    const image=tile('kit-'+k,96,g=>project(g,model(v=>kit(v,k)),0,3.7))
    const x=(i-(count-1)/2)*step
    for(const side of sides){
      const y=side*width*(s.level===1?.183:.165)
      for(const end of sides) plate(c,x+end*size*.28,y*.78,size*.10,width*.115,steel,width*.009)
      c.save()
      c.translate(x,y)
      c.scale(1,side)
      c.drawImage(image,-size/2,-size/2,size,size)
      if(k==='refinery') light(c,0,0,size*(.058+.017*Math.sin(8*t)),amber)
      if(k==='mining') light(c,size*.27,0,size*.034,mint)
      if(k==='drive+') light(c,-size*.26,0,size*(s.boost?.113:s.thrust?.066:.029),'#a48be5')
      c.restore()
    }
  }
}
// Draw the same hull through an approach, latch and change of frame.
// The passage painters own the large cached images and their palettes.
function vessel(c,s,t,width,docking,cargo=0,refined=false,mineral){
  const carrier=s.level===1
  const image=carrier?carrierImage(s):warshipImage(s)
  const height=width*image.height/image.width
  c.save()
  c.translate(s.x,s.y)
  c.rotate(s.angle||0)
  if(docking && s.building){
    construction(c,image,width,height,Math.max(0,Math.min(1,s.progress||0)),t)
    c.restore()
    return
  }
  const strength=s.boost ? .65 : s.thrust ? .31 : .065
  for(let i=-1;i<=1;i++)
    jet(c,-width*.46,i*width*.036,width*strength,width*(s.boost ? .042 : .03),t)
  if(!docking && (s.braking||s.reverse))
    for(const side of sides) jet(c,width*.44,side*width*.045,-33,5,t)
  c.drawImage(image,-width/2,-height/2,width,height)
  // One dot per occupied berth, in exactly the order used during travel.
  const cols=s.capacity===192?16:s.capacity===96?12:8
  const u=width/(carrier?2*(cols*21+444):1700)
  const occupied=Math.min(s.loaded||0,s.capacity)
  for(let i=0;i<occupied;i++){
    const sign=i%2?1:-1
    const col=Math.floor(i/2)%cols,row=Math.floor(i/(2*cols))
    const x=carrier?(col-(cols-1)/2)*42:(col%2?1:-1)*(60+Math.floor(col/2)*50)
    const y=sign*(carrier?75+row*30:62+row*30)
    block(c,x*u,y*u,25*u,10*u,i%6?silver:amber)
    block(c,(x-10)*u,y*u,4*u,14*u,ice)
  }
  for(const side of sides) light(c,side*width*.34,-height*.17,width*.011,side<0?amber:mint)
  attachments(c,s,width,t)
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

export function capital(ctx,camera,now,field){
  const {ship,parent,level,shot}=field
  const dx=camera.width/(2*camera.zoom),dy=camera.height/(2*camera.zoom)
  const visible=(p,r)=>Math.abs(p.x-camera.x)<=dx+r && Math.abs(p.y-camera.y)<=dy+r
  ctx.save()
  for(const p of field.ports) if(visible(p,p.r)) port(ctx,p,now,level,field.tick)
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
  vessel(ctx,ship,now,ship.level===1?200:224,false,field.cargo,field.refined,field.mineral)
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
