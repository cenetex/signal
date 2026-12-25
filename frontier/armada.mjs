// Every deck is drawn in its own flight frame. For a passenger small
// enough to dock, the next set of berths is smaller than a pixel. Bake
// that ship's silhouette once, without walking the rest of the hierarchy.
import { drawAssembly } from './assembly.mjs'
import { convoy } from './leviathan.mjs'

const sides=[-1,1], tau=Math.PI*2
const dark='#070f22', basalt='#17253e', iron='#3d5471', steel='#8aa4b9'
const shell='#eee9d9', sky='#98ecff', gold='#ffbd56', coral='#ff5271'
const flags=[[0,14,14,14,0],[4,4,14,14,31],[14,17,21,17,14],[4,14,31,14,4],[17,10,4,10,17]]

function sheet(w,h,scale){
  const canvas=document.createElement('canvas')
  canvas.width=w*scale
  canvas.height=h*scale
  const c=canvas.getContext('2d')
  c.translate(canvas.width/2,canvas.height/2)
  c.scale(scale,scale)
  return c
}
function rect(c,x,y,w,h,color){
  c.fillStyle=color
  c.fillRect(x-w/2,y-h/2,w,h)
}
// Consecutive deck cells share a single sunward bevel and shadow.
function armor(c,x,y,w,h,color,z=5){
  rect(c,x-z*.5,y+z*.5,w+z,h+z,dark)
  rect(c,x-z*.5,y+z*.5,w+z-3,h+z-3,'#283652')
  rect(c,x,y,w,h,color)
  rect(c,x,y-h/2+1,w,2,'#fff9dc70')
  rect(c,x-w/2+1,y,2,h,'#fff8e940')
  rect(c,x,y+h/2-2,w,4,'#0c194855')
}
function light(c,x,y,r,color){
  const g=c.createRadialGradient(x,y,0,x,y,r)
  g.addColorStop(0,color)
  g.addColorStop(1,'transparent')
  rect(c,x,y,r*2,r*2,g)
  rect(c,x,y,r*.48,r*.25,'#eaffff')
}
function badge(c,x,y,v){
  armor(c,x,y,69,54,dark)
  rect(c,x,y,59,45,v.color)
  const pattern=flags[v.flag]||flags[0]
  for(let i=0;i<5;i++) for(let j=0;j<5;j++)
    if(pattern[i]&(1<<j)) rect(c,x+(j-2)*7,y+(i-2)*7,7,7,dark)
}

// Capacity affects the beam of the hull. A scale's keels, batteries,
// livery bands and drive colour are stable even as flights come and go.
function plan(v){
  const n=Math.imul(v.level,0x9e3779b9)>>>0
  const cols=v.capacity===192?16:v.capacity===96?12:8
  const rows=v.capacity/(cols*2)
  return {
    cols,rows,span:cols*25+42,beam:rows*30+64,
    drive:[sky,'#ffaf62','#b39fff','#7affca'][(v.level-2)%4],
    body:v.level===2?0:1+(n>>>22)%3,
    shell:[shell,'#acbdd4','#cec2a4','#c7e1e8'][n>>>30],
    bands:1+(n>>>18)%3
  }
}
function battery(c,x,y,side,flank,length,color){
  c.save()
  c.translate(x,y)
  c.scale(side,flank)
  armor(c,0,0,86,62,basalt,12)
  for(const k of [-17,0,17]){
    armor(c,length*.5+9,k,length,13,dark,3)
    armor(c,length*.5+8,k,length-6,8,steel,1)
    armor(c,length,k,17,13,iron,2)
    rect(c,length+10,k,5,9,sky)
  }
  armor(c,-14,0,52,54,steel)
  armor(c,-14,0,44,38,iron)
  rect(c,-22,0,15,28,color)
  rect(c,-4,0,9,27,dark)
  c.restore()
}
function engine(c,x,y,r,a){
  armor(c,x+72,y,156,r+14,iron,12)
  armor(c,x+87,y,75,r+5,steel)
  for(let i=0;i<5;i++) armor(c,x+12+i*12,y,8,r+4,basalt,2)
  armor(c,x,y,22,r+6,dark)
  rect(c,x-3,y,9,r-5,a.drive)
  rect(c,x-6,y,5,r*.6,'#fdfff3')
}

function framing(c,a,v){
  const {span,beam,body}=a
  // Tapered prow with a recessed spinal accelerator. The stern flares
  // into separate thrust blocks. The central decks are slung between.
  armor(c,-40,0,1270,272,iron,20)
  armor(c,-60,0,1080,2*beam+54,basalt,20)
  for(let j=0;j<5;j++){
    armor(c,-622+j*43,0,83,286+j*39,j%2?iron:steel,10)
    armor(c,526+j*50,0,91,396-j*62,j%2?a.shell:steel,10)
  }
  for(const sign of sides){
    // Different orders of ship have different planforms. The extended
    // second hull carries side batteries. The third has a split bow.
    const lift=body===1?40:0
    const y=Math.max(beam-24,136)+lift
    armor(c,-574,sign*y,267,112,iron,14)
    armor(c,-551,sign*y,190,92,a.shell)
    armor(c,-543,sign*y,25,92,v.color)
    engine(c,-696,sign*y,69,a)
    for(let i=0;i<4;i++){
      const u=body===1?i*45:i*22
      armor(c,-478+u,sign*(194+34*i),body===3?260:145-i*18,54,i%2?steel:iron,7)
    }
    if(body===1) armor(c,62,sign*295,860,65,iron,10)
    if(body===3) armor(c,-512,sign*313,437,38,a.shell)
    const extension=body===2?115:0
    armor(c,514+extension/2,sign*199,167+extension,70,iron,10)
    armor(c,535+extension/2,sign*206,134+extension,34,a.shell)
    for(let j=0;j<3;j++) armor(c,540+j*18,sign*206,9,25,basalt,2)
    armor(c,583,sign*107,157,77,basalt)
    armor(c,614,sign*105,174,49,a.shell)
    armor(c,622,sign*105,39,49,v.color)
    armor(c,682,sign*43,238,47,steel,10)
    armor(c,668,sign*37,158,24,a.shell)
    for(let i=0;i<a.bands;i++) rect(c,718-17*i,sign*38,10,26,v.color)
    armor(c,785,sign*40,66,36,iron)
    rect(c,790,sign*40,39,8,a.drive)
    armor(c,433,sign*270,148,64,steel,12)
    battery(c,447,sign*265,1,sign,112+extension,v.color)
    battery(c,-455,sign*294,-1,sign,98,v.color)
  }
  // Waste-heat radiators fan out behind the magazines. Each hull
  // branches here, preserving a legible silhouette at a distance.
  for(const sign of sides){
    const step=body===0?39:body===2?33:30
    const cells=body===0?6:body===1?9:body===2?4:7
    for(let j=0;j<cells;j++){
      const x=-395-j*step
      const y=sign*(body===1?315:288)
      const length=body===1?82:132-j*9
      armor(c,x,y,step-5,length,basalt)
      rect(c,x,y,step-13,length-11,iron)
      for(let k=-2;k<=2;k++) rect(c,x+3*k,y,2,length-17,a.drive)
    }
    for(let i=0;i<6;i++){
      const x=438-i*31
      const y=sign*(208+7*i)
      armor(c,x,y,27,38,iron,6)
      rect(c,x,y,12,26,basalt)
    }
    // Exposed service channels and windows illuminate the engine yard.
    for(let i=0;i<8;i++){
      rect(c,-601+i*11,sign*108,7,13,basalt)
      rect(c,-601+i*11,sign*108,5,4,i%3?gold:sky)
    }
    for(let i=0;i<7;i++) rect(c,546+i*12,sign*145,8,7,i%3?sky:gold)
  }
  armor(c,637,0,321,43,dark)
  rect(c,643,0,308,11,a.drive)
  for(let i=0;i<7;i++) armor(c,557+i*24,0,12,45,iron)
  for(const k of [-1,0,1]) engine(c,-786,k*62,52,a)

  // Outer armor belts continue around both flight decks. Each quad
  // bears two triple guns. Rear and forward guns cover opposite drops.
  armor(c,0,0,2*span+36,2*beam+61,iron,14)
  for(const sign of sides){
    const y=sign*(beam+32)
    armor(c,0,y,2*span+126,63,a.shell,8)
    armor(c,0,y,2*span+108,34,basalt)
    for(let i=-9;i<=9;i++){
      const x=i*(span+30)/10
      armor(c,x,y,29,24,i%5?iron:v.color,3)
      rect(c,x,y,18,5,i%3?dark:sky)
    }
    for(const side of sides){
      const u=side*(span*.62)
      armor(c,u,y+sign*15,140,71,steel)
      battery(c,u,y+sign*19,side,sign,97,v.color)
      armor(c,side*128,sign*42,134,26,steel)
      for(let j=0;j<7;j++) rect(c,side*(80+j*16),sign*42,8,11,dark)
    }
    armor(c,0,sign*(beam+47),130,70,iron,9)
    badge(c,0,sign*(beam+45),v)
    for(let j=0;j<4;j++){
      armor(c,sign*(span+36+j*22),0,20,251-36*j,j%2?basalt:steel)
      rect(c,sign*(span+36+j*22),0,13,61,v.color)
    }
  }
  // Three nested induction chambers aft of the central hatch.
  for(let j=0;j<3;j++){
    const x=-660+j*53
    armor(c,x,0,45,157,iron,7)
    armor(c,x,0,36,136,basalt)
    for(let k=-4;k<=4;k++) rect(c,x,14*k,26,8,k%2?a.drive:steel)
  }
  armor(c,0,0,span*2+24,76,basalt)
  for(const side of sides){
    for(let i=0;i<6;i++){
      const x=side*(78+i*20)
      for(let k=-2;k<=2;k++) rect(c,x+side*Math.abs(k)*4,k*5,6,6,'#77dcda')
    }
    for(const sign of sides){
      armor(c,side*(span/2+20),sign*33,span-45,8,steel)
      rect(c,side*41,sign*25,18,5,gold)
      rect(c,side*48,sign*18,5,15,gold)
    }
  }
  if(v.owned) for(const sign of sides){
    // Copper racing bands wrap the private batteries and spinal cannon.
    for(const side of sides){
      const x=side*span*.62-18*side, y=sign*(beam+51)
      armor(c,x,y,31,43,'#ff812d')
      rect(c,x+6*side,y,8,43,shell)
    }
    for(let i=0;i<4;i++)
      armor(c,708-i*18,sign*(53+i*7),24,20,i===2?shell:'#ff812d')
    armor(c,-621,sign*111,82,33,'#ff812d')
    rect(c,-595,sign*111,13,33,shell)
  }
  // Quarterdeck. Lit windows are grouped into unbroken city blocks,
  // tiny alongside the launch wells.
  for(const side of sides){
    const x=side*(span/2+14)
    badge(c,side*(span-41),0,v)
    for(const sign of sides){
      const y=sign*(47+15*a.rows)
      armor(c,x,y,span-20,a.rows*30+12,dark,6)
      for(let j=0;j<18;j++) rect(c,x+(j-8.5)*(span-28)/18,sign*(beam-10),7,4,j%3?sky:gold)
      for(let i=0;i<a.cols/2;i++) for(let j=0;j<a.rows;j++){
        const bx=side*(60+50*i), by=sign*(62+30*j)
        armor(c,bx,by,47,28,basalt,1)
        rect(c,bx-21,by,2,20,iron)
        rect(c,bx+21,by,2,20,iron)
      }
    }
  }
}

// One previous hull at reduced scale, regardless of the order of the
// present ship. The smallest visible detail is a bank of cargo lights.
function passenger(v){
  const lower={...v,level:v.level-1,x:0,y:0,phase:'aboard',patrol:0,raiders:[]}
  const c=sheet(1920,840,.2)
  if(lower.level===1){
    convoy(c,lower,0)
    // Emphasize the two foreshortened coils even at 40 pixels across.
    const radius=171+30*(v.capacity===192?6:v.capacity===96?4:3)
    const ring=189+21*(v.capacity===192?16:v.capacity===96?12:8)
    for(const sign of sides){
      c.beginPath()
      c.ellipse(sign*ring,0,radius*.34,radius,-.13,0,tau)
      c.lineWidth=39
      c.strokeStyle=sky
      c.stroke()
    }
    rect(c,-710,0,226,57,sky)
  }else{
    const a=plan(lower)
    framing(c,a,lower)
    for(const sign of sides){
      for(let j=0;j<a.rows;j++)
        rect(c,0,sign*(62+30*j),a.span*2-30,11,j%2?steel:a.drive)
    }
    rect(c,-839,0,147,58,a.drive)
  }
  return c.canvas
}

// A zoom can have both parent and child on screen. Keep only two distinct
// scales in memory. Passenger count is deliberately not part of the key.
const cache=[]
function blueprint(v,snapped=false){
  const key=[v.level,v.capacity,v.color,v.flag,!!v.owned,snapped].join(':')
  const hit=cache.find(a=>a.key===key)
  if(hit) return hit
  const a=plan(v)
  a.key=key
  if(cache.length===2) cache.shift()
  cache.push(a)
  if(snapped) return a
  const c=sheet(1700,760,1.5)
  framing(c,a,v)
  a.image=c.canvas
  a.bays=[]
  for(let j=0;j<a.rows;j++) for(let i=0;i<a.cols/2;i++)
    for(const side of sides) for(const sign of sides)
      a.bays.push([side*(60+50*i),sign*(62+30*j)])
  return a
}
function plume(c,x,y,t,a,warp){
  const size=(warp?430:116)*(1+.09*Math.sin(13*t+y))
  for(let i=0;i<6;i++){
    const u=x-size*(i+.5)/6, h=(6-i)*(warp?10:6)
    rect(c,u,y,size/6+1,h,a.drive+'85')
    rect(c,u,y,size/6+1,h*.6,i<3?'#e5ffff':a.drive)
  }
  light(c,x,y,57,a.drive+'84')
}
function screenShip(c,x,y,angle,a,enemy,hit=0){
  c.save()
  c.translate(x,y)
  c.rotate(angle)
  const color=enemy?coral:sky
  light(c,-28,0,40,color+'92')
  rect(c,-39,0,27,6,color)
  c.drawImage(a.ship,-34,-15,68,30)
  if(enemy){
    for(const side of sides){
      rect(c,2,side*9,54,5,color)
      light(c,22,side*9,11,color)
    }
    if(hit>0){
      c.globalAlpha=Math.min(1,hit)
      light(c,0,0,54,gold)
    }
  }
  c.restore()
}

export function warshipImage(yard){
  return blueprint({...yard,owned:true}).image
}

export function armada(c,v,t){
  const snapped=!!v.layout?.length
  const a=blueprint(v,snapped), warp=v.phase==='warp'
  if(!a.ship && (!snapped || v.patrol || v.raiders?.length)) a.ship=passenger({...v,layout:null})
  c.save()
  c.translate(v.x,v.y)
  if(warp){
    for(let i=0;i<84;i++){
      const p=(i*.371+t*(1+i%9*.08))%1
      const y=(i%2?1:-1)*(155+i*3)*(1+p*.9)
      rect(c,1120-2400*p,y,60+i%7*25,i%4+1,a.drive+'80')
    }
    for(let i=0;i<3;i++){
      const p=(i/3+t*.85)%1
      c.beginPath()
      c.ellipse(0,0,882+240*p,384+171*p,0,0,tau)
      c.strokeStyle=a.drive+'57'
      c.lineWidth=12*(1-p)
      c.stroke()
    }
  }
  if(snapped){
    drawAssembly(c,v.layout,1480,v.color,v,t)
  }else{
    for(const k of [-1,0,1]) plume(c,-790,k*62,t,a,warp)
    for(const sign of sides)
      plume(c,-700,sign*(Math.max(a.beam-24,136)+(a.body===1?40:0)),t,a,warp)
    c.drawImage(a.image,-850,-380,1700,760)
    const occupied=Math.min(a.bays.length,Math.max(0,v.loaded-(v.phase==='waiting'?0:1)))
    for(let i=0;i<occupied;i++){
      const [x,y]=a.bays[i]
      c.drawImage(a.ship,x-23,y-10,46,20)
    }
    // The host can animate the actual last frame into these clamps.
    if(!v.overlay) c.drawImage(a.ship,-32,-14,64,28)
    for(const side of sides){
      for(const sign of sides){
        light(c,side*48,sign*25,13+4*Math.sin(5*t),gold)
        light(c,side*a.span*.62+side*107,sign*(a.beam+51),14,a.drive)
      }
    }
    light(c,792,0,25+9*Math.sin(4*t),a.drive)
  }
  const count=Math.min(v.patrol,12)
  for(let i=0;i<count;i++){
    const angle=t*.18+i*tau/count
    const x=903*Math.cos(angle),y=405*Math.sin(angle)
    screenShip(c,x,y,warp?0:Math.atan2(x,-y*4),a,false)
  }
  c.restore()
  for(const r of v.raiders||[])
    screenShip(c,r.x,r.y,Math.atan2(v.y-r.y,v.x-r.x),a,true,r.hit)
}
