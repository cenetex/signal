// Draw in assembly coordinates. The same freight clock drives the arm,
// rollers, conveyor and die in both the tug and refinery views.
import { mineralColor } from './geology.mjs'
import { voxel } from './voxel.mjs'
import { adjacent } from './hex.mjs'
import { filterOrder as ores } from './factory.mjs'

const ink='#061327', shade='#31435e', steel='#849cb6', light='#deedf1'
const brass='#eda33a', hot='#ff6329', white='#fff9c5', sides=[-1,1]
const clamp=n=>Math.max(0,Math.min(n,1))
const phase=(t,a,b)=>clamp((t-a)/Math.max(1e-6,b-a))
const ease=n=>n*n*(3-2*n)
const mix=(a,b,k)=>a+(b-a)*k

function box(c,x,y,w,h,color){
  c.fillStyle=color
  c.fillRect(x-w/2,y-h/2,w,h)
}
function at(c,p,angle=0){
  c.save()
  c.translate(p.x,p.y)
  c.rotate(angle)
}
function rail(c,a,b,progress){
  at(c,a,Math.atan2(b.y-a.y,b.x-a.x))
  const len=Math.hypot(b.y-a.y,b.x-a.x)
  box(c,len/2,0,len,7.5,ink)
  for(const d of sides) box(c,len/2,d*3,len,.6,steel)
  for(let x=progress*len%4;x<len;x+=4){
    box(c,x,0,2.8,4.4,shade)
    box(c,x+.9,0,.55,4,progress?steel:'#526580')
  }
  c.restore()
}

function beam(c,a,b){
  at(c,a,Math.atan2(b.y-a.y,b.x-a.x))
  const len=Math.hypot(b.y-a.y,b.x-a.x)
  box(c,len/2,.6,len,4.2,ink)
  box(c,len/2,0,len,2.1,steel)
  box(c,len/2,-.65,len,.55,light)
  box(c,len*.29,0,len*.58,3.1,brass)
  box(c,len*.29,-1,len*.58,.75,white)
  for(let x=2;x<len*.55;x+=4) box(c,x,0,1.2,2.6,shade)
  c.restore()
  box(c,a.x,a.y,5,5,ink)
  box(c,a.x,a.y,3.6,3.6,steel)
  box(c,a.x,a.y,1.9,1.9,ink)
}

function rock(c,src,r,input,angle){
  const id=src.id??'hopper-'+input
  let seed=0
  for(const ch of String(id)) seed=Math.imul(seed,31)+ch.charCodeAt(0)
  voxel(c,id,seed>>>0,r,angle,true,0,0,0,input)
}

// A fixed pivot drives a telescoping boom. Keep the cargo at the release
// point until the pincers close, then carry it all the way into the jaws.
function crane(c,head,flow,k){
  const src=flow.source??{x:head.x-20,y:head.y+8,r:4}
  const base={x:head.x-7,y:head.y+5}
  const reach=ease(phase(k,0,.36)), lift=ease(phase(k,.45,1))
  const closed=ease(phase(k,.33,.46))*(1-ease(phase(k,.9,1)))
  const ore={x:mix(src.x,head.x,lift),y:mix(src.y,head.y,lift)}
  const grip={x:mix(head.x,ore.x,reach),y:mix(head.y,ore.y,reach)}
  const elbow={x:(base.x+grip.x)/2-4,y:(base.y+grip.y)/2+9}
  const r=mix(src.r||4,4,lift)
  const angle=Math.atan2(grip.y-elbow.y,grip.x-elbow.x)
  const span=mix(4,r,reach)
  const wrist={x:grip.x-span*Math.cos(angle),y:grip.y-span*Math.sin(angle)}
  beam(c,base,elbow)
  beam(c,elbow,wrist)
  at(c,ore)
  rock(c,src,r,flow.input,(src.angle||0)+lift*.45)
  c.restore()
  at(c,grip,angle)
  const gap=span*.85+2.5-closed*2.1
  box(c,-span,0,3,gap*2+2,ink)
  box(c,-span,0,1.6,gap*2,steel)
  for(const d of sides){
    box(c,-span*.24,d*gap,span*1.95,2.5,ink)
    box(c,-span*.24,d*gap,span*1.75,1.3,brass)
    box(c,span*.54,d*(gap-.7),1.4,2.5,light)
  }
  c.restore()
}

function sparks(c,k,color){
  for(let i=0;i<10;i++){
    const f=(k*2+i*.31)%1, angle=i*2.4
    const r=2+f*9, size=1.4-f
    box(c,Math.sin(angle)*r,Math.cos(angle)*r-2*f,size,size,i%3?color:white)
  }
}
function crusher(c,head,k,flow,color){
  at(c,head)
  box(c,0,.8,18,14,ink)
  box(c,0,-.2,17,13,shade)
  box(c,0,0,16,11,ink)
  for(const d of sides){
    box(c,0,4.5*d,15,1,shade)
    for(let i=-6;i<=6;i+=2) box(c,i,4.5*d,.7,1,steel)
  }
  const biting=k>0 && k<1
  if(biting){
    if(flow) rock(c,flow.source||{},4*(1-k),flow.input,(flow.source?.angle||0)+.45+k)
    else for(const d of sides) box(c,0,d*2,4*(1-k),4*(1-k),d<0?color:brass)
    for(let i=-1;i<=1;i++) box(c,i*1.6*k,2*k,k*1.5,k*1.9,color)
  }
  for(const d of sides){
    const x=d*(5.2-1.75*k)
    c.save()
    c.translate(x,0)
    c.rotate(-d*k*3.6)
    for(let i=0;i<8;i++){
      box(c,3.35,0,2.4,1.7,i%2?light:steel)
      c.rotate(Math.PI/4)
    }
    box(c,0,0,6.5,6.5,steel)
    box(c,0,0,5.8,5.8,shade)
    for(const d of sides){
      box(c,d*2.45,0,.7,3,ink)
      box(c,0,d*2.4,2.8,.5,light)
    }
    box(c,0,0,3.8,3.8,steel)
    box(c,0,0,2,2,ink)
    box(c,-.35,-.35,.9,.9,light)
    c.restore()
    box(c,0,d*6,14,1.3,brass)
    for(let i=-6;i<=6;i+=3) box(c,i,d*6,1.3,1.3,ink)
  }
  if(biting) sparks(c,k,color)
  c.restore()
}

function product(c,x,y,kind){
  const tone=kind==='wafer'?'#6adfff':kind==='coil'?'#ff9e4c':light
  box(c,x,y,6.2,4.8,ink)
  box(c,x,y,5,3.6,tone)
  box(c,x,y-1,4.6,.8,'#fff')
  if(kind==='coil') box(c,x,y,2,1.5,ink)
  if(kind==='wafer') box(c,x-1,y,.7,3,'#2377a8')
}
function furnace(c,p,k,out,color){
  at(c,p)
  const lit=k>0 && out<1
  const flicker=lit?Math.sin(28*k+18*out):0
  if(lit){
    for(let i=0;i<5;i++) box(c,0,0,19+i*3,17+i*3,'#ff870914')
  }
  box(c,0,.6,16,15.2,ink)
  box(c,0,0,13,12,lit?'#bf3b17':'#672e29')
  box(c,0,0,10,9,lit?hot:'#b54b29')
  for(const d of sides){
    box(c,0,d*4.4,10,1,lit?'#ffbd5c':'#e47239')
    box(c,0,d*3.3,9,.7,lit?'#ff9218':'#672e29')
    if(!lit) for(let i=-3;i<=3;i+=2) box(c,i,d*1.4,1.1,2.4,'#7e3728')
    box(c,d*7.9,0,.7,11,steel)
    for(const e of sides){
      box(c,d*6.7,e*6.5,2.1,2,steel)
      box(c,d*6.7,e*6.5,1,1,ink)
    }
  }
  if(lit){
    box(c,0,0,8+flicker,7+flicker,brass)
    box(c,0,0,6+flicker,5+flicker,white)
    if(k<.42) for(let i=-1;i<=1;i++) box(c,2.2*i,0,2,1.8,color)
    if(k<1) sparks(c,k,brass)
  }
  for(const d of sides){
    box(c,d*6.7,0,2.5,13,shade)
    for(let i=-5;i<=5;i+=2.5) box(c,d*6.7,i,2.5,1.1,steel)
    box(c,0,d*6.2,11,1.3,lit?white:brass)
  }
  c.restore()
}

function press(c,p,k){
  at(c,p)
  const strike=Math.sin(Math.PI*k)**2
  box(c,0,0,15,14,ink)
  box(c,0,0,13,12,shade)
  box(c,0,0,10,7,ink)
  for(let x=-4;x<=4;x+=2){
    box(c,x,0,1.4,6.5,shade)
    box(c,x-.5,0,.35,6,steel)
  }
  for(const d of sides) for(const e of sides){
    box(c,e*5.6,d*2.7,1.4,4.6,steel)
    box(c,e*5.6-.4,d*2.7,.45,4.6,light)
  }
  if(k>0 && k<.5) for(const d of sides) product(c,d*3,0,'plate')
  if(k>=.5 && k<1){
    box(c,0,0,10,7,light)
    box(c,0,0,7,4,ink)
    sparks(c,k,brass)
  }
  for(const d of sides){
    const y=d*(6-strike*4)
    box(c,0,y,14,3.5,ink)
    box(c,0,y,12,2.3,steel)
    box(c,0,y-d*.75,11,.8,light)
    for(let i=-4;i<=4;i+=2) box(c,i,y,.85,1.2,shade)
    for(const j of sides){
      box(c,j*5,y,1.5,2.3,brass)
      box(c,j*5,y,.7,1,ink)
    }
  }
  c.restore()
}

function transfer(c,path,k,plates,color){
  // Move each fragment through every joint even on bent, extended belts.
  const count=plates?2:5
  for(let n=0;n<count;n++){
    const t=clamp(k*1.34-.34*n/(count-1))*(path.length-1)
    const i=Math.min(path.length-2,Math.floor(t))
    const a=path[i], b=path[i+1]
    const x=mix(a.x,b.x,t-i), y=mix(a.y,b.y,t-i)
    if(plates) product(c,x+3.2*(2*n-1)*(1-k),y+6*(1-k)**3,'plate')
    else{
      const dy=n%2?1:-1
      box(c,x,y+dy,3.4,3.4,ink)
      box(c,x,y+dy,2.4,2.4,color)
      box(c,x-.5,y+dy-.6,1.3,.8,white)
    }
  }
}

// The starter tool lines feed pairs of mineral lots from split hoppers.
// Their first shift is 120 ticks. Returning offcuts bypass this shift.
export function drawBayMill(c,ticks,color){
  const jaws={x:0,y:0}, oven={x:30,y:0}
  const feed=phase(ticks,52,87)
  rail(c,jaws,oven,feed)
  crusher(c,jaws,phase(ticks,31,52),null,color)
  furnace(c,oven,phase(ticks,87,101),phase(ticks,101,120),color)
  if(feed>0 && feed<1){
    for(const d of sides){
      for(let i=0;i<4;i++){
        const x=30*clamp(feed*1.4-i*.13)
        box(c,x,d*1.6,3.4,3.1,ink)
        box(c,x,d*1.6,2.6,2.3,d<0?color:brass)
        box(c,x-.5,d*1.6-.6,1.2,.7,white)
      }
    }
  }
}

// The lower rail carries the mixed stream away from the crusher.
// Selected grains reverse along the narrow, illuminated return rail.
const colors=ores.map(mineral=>mineralColor({mineral}))
const digits=['010110010010111','111001111100111','111001111001111']

function gate(c,p,index,stroke,stored){
  at(c,p)
  const color=colors[index]
  box(c,0,.6,15,14,ink)
  box(c,0,0,14,12,shade)
  box(c,0,0,14,6,ink)
  for(const d of sides){
    box(c,d*6,0,1.6,11,steel)
    box(c,d*6,-4.5,.9,.9,ink)
    box(c,d*6,4.5,.9,.9,ink)
    box(c,0,d*5.4,10,1.2,color)
    for(let x=-4;x<=4;x+=2) box(c,x,d*3.8,1,1,steel)
  }
  // A sprung gate and a backlit stencil stay legible when the ship rotates.
  c.save()
  c.rotate(stroke*.88)
  box(c,0,0,9,2,steel)
  box(c,0,-.45,8,.8,stroke>.5?white:color)
  box(c,0,0,2.8,2.8,ink)
  box(c,0,0,1.6,1.6,brass)
  c.restore()
  box(c,0,7,7,7.8,ink)
  if(stored) chip(c,-5,6.5,index)
  for(let j=0;j<15;j++) if(digits[index][j]==='1')
    box(c,(j%3-1)*1.3,4.4+Math.floor(j/3)*1.3,1.35,1.35,color)
  c.restore()
}

function chip(c,x,y,index,size=1){
  box(c,x,y,3.8*size,3.8*size,ink)
  box(c,x,y,2.8*size,2.8*size,colors[index]||'#837b91')
  box(c,x-.56*size,y-.75*size,1.5*size,.8*size,index<0?steel:white)
}

function conveyorPoint(path,position){
  const n=Math.min(path.length-2,Math.floor(position))
  const a=path[n],b=path[n+1],k=position-n
  return {x:mix(a.x,b.x,k), y:mix(a.y,b.y,k)}
}

function sortTrain(c,chain,intake,job,t,grit){
  const count=chain.length-1
  const step=job?(job.sortEnd-job.crushEnd)/(count+1):1
  const elapsed=job?(t-job.crushEnd)/step:-1
  const sorting=elapsed>=0 && t<job.sortEnd
  const feeding=job && t>=job.sortEnd && t<job.feedEnd
  const back=[chain[0]]
  for(let i=1;i<=count;i++){
    const a=chain[i-1],b=chain[i]
    const angle=Math.atan2(b.y-a.y,b.x-a.x)
    const p={x:b.x+6*Math.sin(angle),y:b.y-6*Math.cos(angle)}
    back.push(p)
    const q=back[i-1]
    // The return rail shares the same collar, even around a bend.
    at(c,q,Math.atan2(p.y-q.y,p.x-q.x))
    const len=Math.hypot(p.x-q.x,p.y-q.y)
    box(c,len/2,0,len,4.7,ink)
    box(c,len/2,0,len,3.2,shade)
    for(let x=3;x<len;x+=5) box(c,x,0,2,.85,'#73d4c4')
    c.restore()
    rail(c,a,b,sorting?elapsed:0)
  }
  for(let i=1;i<=count;i++){
    const stroke=Math.sin(Math.PI*phase(elapsed,i-.45,i+.45))**2
    gate(c,chain[i],i-1,stroke,(feeding?job.rest:grit)?.[ores[i-1]])
  }
  if(!sorting && !feeding) return
  const end=chain[count]
  const outward=Math.atan2(end.y,end.x)
  const norm=Math.max(1,job.mix.length-1)
  for(const [i,key] of job.mix.entries()){
    const index=ores.indexOf(key), caught=index>=0 && index<count
    const stagger=i/norm, pos=elapsed+Math.min(1,elapsed*2)*(.37-.74*stagger)
    if(pos<0) continue
    if(pos<(caught?index+1:count)){
      const p=conveyorPoint(chain,pos)
      chip(c,p.x,p.y+(i%2?1:-1),index)
    }else if(caught){
      // Peel selected grains onto the return lane, then join the
      // original intake path through all of its freight connectors.
      const turn=index+1
      const span=count+1-turn
      const progress=phase(elapsed,turn-.37+.74*stagger,count+1)
      let p
      if(feeding){
        if(job.rest?.[key] && job.mix.lastIndexOf(key)===i) continue
        const k=phase(t,job.sortEnd,job.feedEnd)
        p=conveyorPoint(intake,clamp(1.42*k-.42*stagger)*(intake.length-1))
      }else if(progress<.2/span){
        const a=chain[turn],b=back[turn],u=ease(progress*span*5)
        p={x:mix(a.x,b.x,u),y:mix(a.y,b.y,u)}
      }else p=conveyorPoint(back,turn*(1-phase(progress,.2/span,1)))
      chip(c,p.x,p.y+(i%2?1:-1),index)
    }else if(sorting){
      const k=phase(elapsed,count-.37+.74*stagger,count+1)
      const angle=outward+(stagger-.5)*1.45
      const r=k*(28+i*1.5)
      chip(c,end.x+r*Math.cos(angle),end.y+r*Math.sin(angle),index,1-k*k)
    }
  }
}

export function drawMachines(c,plan,layout,camera){
  if(!camera) return
  const {clock:t,line,flow}=camera
  const active=flow?.input && t>=flow.start && t<flow.end
  if(!line && !active) return
  const forming=active && flow.input==='plate'
  function cells(coords){
    if(!coords || coords.length<2) return
    const result=[]
    for(const p of coords){
      const cell=plan.cells[layout.findIndex(q=>q.x===p.x && q.y===p.y)]
      if(!cell || (result.length && !adjacent(coords[result.length-1],p))) return
      result.push(cell)
    }
    return result
  }
  const intake=cells(active && !forming?flow.path:line?.intake)
  const output=cells(forming?flow.path:line?.press)
  const moving=active && (forming?output:intake)
  const filtered=moving && !forming && flow.mix && flow.filters
  const k=moving?phase(t,forming?flow.start:filtered?flow.sortEnd:flow.crushEnd,flow.feedEnd):0
  for(const path of [intake,output]){
    if(!path) continue
    for(let i=1;i<path.length;i++)
      rail(c,path[i-1],path[i],path===moving?k*(path.length-1):0)
  }
  const color=mineralColor({mineral:flow?.input})
  if(intake){
    const raw=moving && !forming
    const head=intake[0], oven=intake.at(-1)
    const filters=filtered || line?.filters
    if(filters){
      const chain=filters.length?cells([filtered?flow.path[0]:line.intake[0],...filters]):[head]
      if(chain) sortTrain(c,chain,intake,filtered?flow:null,t,camera.grit)
    }
    // A legacy hub doubles as the intake. Leave its open ring uncovered.
    if(head.kind!=='hub') crusher(c,head,raw?phase(t,flow.grabEnd,flow.crushEnd):0,flow,color)
    furnace(c,oven,raw?phase(t,flow.feedEnd,flow.heatEnd):0,raw?phase(t,flow.heatEnd,flow.end):0,color)
    if(raw && t<flow.grabEnd) crane(c,head,flow,phase(t,flow.start,flow.grabEnd))
    if(raw && t>=flow.heatEnd){
      const f=ease(phase(t,flow.heatEnd,flow.end))
      const products=flow.outputs?Object.entries(flow.outputs).flatMap(([kind,n])=>Array(n).fill(kind)):[flow.kind,flow.kind]
      for(const [i,kind] of products.entries())
        product(c,oven.x+(i%2?3.2:-3.2),oven.y+6*f-Math.floor(i/2)*5,kind)
    }
  }
  if(output) press(c,output.at(-1),forming?phase(t,flow.feedEnd,flow.end):0)
  if(moving && !filtered && k<1 && (forming || t>=flow.crushEnd)) transfer(c,moving,k,forming,color)
}
