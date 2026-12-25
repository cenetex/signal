// Render one nested deck as a reduced sprite for the patrol screen.
// Never materialize the whole hierarchy, even in very deep campaigns.
import { assembly, drawAssembly } from './assembly.mjs'
import { fleetLayout } from './leviathan.mjs'

const sides=[-1,1], tau=Math.PI*2
const sky='#98ecff', gold='#ffbd56', coral='#ff5271'

function rect(c,x,y,w,h,color){
  c.fillStyle=color
  c.fillRect(x-w/2,y-h/2,w,h)
}
function light(c,x,y,r,color){
  const g=c.createRadialGradient(x,y,0,x,y,r)
  g.addColorStop(0,color)
  g.addColorStop(1,'transparent')
  rect(c,x,y,r*2,r*2,g)
  rect(c,x,y,r*.48,r*.25,'#eaffff')
}
let escort
function passenger(v){
  const layout=fleetLayout({level:v.level-1,capacity:v.capacity,flag:v.flag})
  if(escort?.layout===layout && escort.color===v.color) return escort.image
  const {image}=assembly(layout,v.color)
  const tile=document.createElement('canvas')
  tile.width=136
  tile.height=60
  tile.getContext('2d').drawImage(image,0,0,136,60)
  escort={layout,color:v.color,image:tile}
  return tile
}

function screenShip(c,x,y,angle,ship,enemy,hit=0){
  c.save()
  c.translate(x,y)
  c.rotate(angle)
  const color=enemy?coral:sky
  light(c,-28,0,40,color+'92')
  rect(c,-39,0,27,6,color)
  c.drawImage(ship,-34,-15,68,30)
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
  return assembly(fleetLayout(yard),yard.color).image
}

export function armada(c,v,t){
  const warp=v.phase==='warp'
  const drive=[sky,'#ffaf62','#b39fff','#7affca'][(v.level-2)%4]
  c.save()
  c.translate(v.x,v.y)
  if(warp){
    for(let i=0;i<84;i++){
      const p=(i*.371+t*(1+i%9*.08))%1
      const y=(i%2?1:-1)*(155+i*3)*(1+p*.9)
      rect(c,1120-2400*p,y,60+i%7*25,i%4+1,drive+'80')
    }
    for(let i=0;i<3;i++){
      const p=(i/3+t*.85)%1
      c.beginPath()
      c.ellipse(0,0,882+240*p,384+171*p,0,0,tau)
      c.strokeStyle=drive+'57'
      c.lineWidth=12*(1-p)
      c.stroke()
    }
  }
  drawAssembly(c,fleetLayout(v),v.layout?.length?1480:1700,v.color,v,t)
  const count=Math.min(v.patrol||0,12)
  const ship=count || v.raiders?.length || (!v.overlay && !v.layout?.length) ? passenger(v) : null
  if(!v.layout?.length && !v.overlay){
    c.drawImage(ship,-32,-14,64,28)
    for(const side of sides) light(c,side*43,0,13+4*Math.sin(5*t),gold)
  }
  for(let i=0;i<count;i++){
    const angle=t*.18+i*tau/count
    const x=903*Math.cos(angle),y=405*Math.sin(angle)
    screenShip(c,x,y,warp?0:Math.atan2(x,-y*4),ship,false)
  }
  c.restore()
  for(const r of v.raiders||[])
    screenShip(c,r.x,r.y,Math.atan2(v.y-r.y,v.x-r.x),ship,true,r.hit)
}
