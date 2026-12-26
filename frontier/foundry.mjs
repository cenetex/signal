// Twin assembly lines flank the open launch lane. The second line turns
// through 180° but the part stamps and stock lettering stay upright.
import { drawBayMill } from './machines.mjs'
import { stamp } from './assembly.mjs'

const ink='#061123',steel='#677e96',light='#b3cadd',slate='#253955',gold='#ffbf53'
const silica=['#185679','#329fce','#6adfff','#c1f9ff']
const ferrite=['#702b3e','#c14a39','#ff7b64','#ffbaa0']
const copper=['#794126','#cc6a26','#ffbc47','#ffe999']
const lines={
  laser:{input:'silica',product:'wafer',turn:0,color:'#ffb34c',ore:silica},
  tractor:{input:'ferrite',product:'plate',turn:Math.PI,color:'#5affdc',ore:ferrite}
}
const belts=[[-111,-76,-42,-76],[-42,-76,36,-76],[36,-76,111,-76],[111,-76,28,-31]]
function box(c,x,y,w,h,tone){
  c.fillStyle=tone
  c.fillRect(x-w/2,y-h/2,w,h)
}
function segment(c,x,y,toX,toY,size,tone){
  c.strokeStyle=tone
  c.lineWidth=size
  c.beginPath()
  c.moveTo(x,y)
  c.lineTo(toX,toY)
  c.stroke()
}
function hex(c,x,y,r,tone){
  c.fillStyle=tone
  c.beginPath()
  for(let i=0;i<6;i++) c.lineTo(x+Math.sin(i*Math.PI/3)*r,y+Math.cos(i*Math.PI/3)*r)
  c.closePath()
  c.fill()
}
function glow(c,x,y,r,tone){
  const g=c.createRadialGradient(x,y,0,x,y,r)
  g.addColorStop(0,tone)
  g.addColorStop(.35,tone+'55')
  g.addColorStop(1,tone+'00')
  box(c,x,y,2*r,2*r,g)
}
function warning(c,x,y){
  box(c,x,y,18,3.4,ink)
  for(let i=-7;i<8;i+=4) segment(c,x+i-1,y+1.4,x+i+1,y-1.4,1.9,gold)
}

// Chunky bevels on the bins, raw ore and freight. Different heights
// expose the shaded sides of stacked mineral cubes.
function block(c,x,y,w,h,z,tones){
  box(c,x,y+z/2,w,h+z,tones[0])
  box(c,x-w*.14,y+z/2,w*.72,h+z,tones[1])
  box(c,x,y,w,h,tones[2])
  box(c,x,y-h*.39,w,.22*h,tones[3])
}
function hopper(c,ore){
  for(const i of [-1,1]){
    const y=-76+i*10, material=i<0?ore:copper
    box(c,-111,y,44,20,ink)
    box(c,-111,y,41,18,steel)
    box(c,-111,y,37,16,slate)
    for(let x=-126;x<=-96;x+=5) box(c,x,y,2,13,ink)
    box(c,-112,y+8,39,2.3,ink)
    box(c,-112,y+7,39,.8,light)
    box(c,-92,y,3,13,steel)
    box(c,-92,y,1,9,material[2])
  }
}
function lot(c,x,y,tones){
  for(let i=-1;i<=1;i++) block(c,x+i*4,y,3.9,7,2,tones)
  block(c,x-1,y-2,5,4,2,tones)
}
function arm(c,d,x,y,closed){
  // Twin arms fold out of the top and bottom trusses. Their pincer
  // distance follows the lot until both minerals reach the rollers.
  const elbow=x+10, ey=y+d*9
  for(const [size,tone] of [[5,ink],[3,gold],[1,light]]){
    segment(c,-81,-76+20*d,elbow,ey,size,tone)
    segment(c,elbow,ey,x,y+d*6,size,tone)
  }
  for(const [px,py] of [[-81,-76+20*d],[elbow,ey]]){
    box(c,px,py,6,6,ink)
    box(c,px,py,4,4,steel)
    box(c,px,py,2,2,ink)
  }
  box(c,x,y+d*6,18,4,ink)
  box(c,x,y+d*6,16,2,steel)
  for(const side of [-1,1]){
    const dx=x+side*(9-2*closed)
    box(c,dx,y+d*2,3.6,10,ink)
    box(c,dx,y+d*2,1.8,9,light)
  }
}
function mill(c,line,ticks){
  c.save()
  c.translate(-79,-76)
  c.scale(37/30,37/30)
  drawBayMill(c,ticks,line.ore[2])
  c.restore()
}
const ease=f=>f<0?0:f>1?1:f*f*(3-2*f)
function feed(c,line,bin,ticks){
  const receiving=ticks!==null
  if(receiving) mill(c,line,ticks)
  else c.drawImage(line.image,272*4,0,88*4,64*4,-110,-110,88,64)
  for(const d of [-1,1]){
    const tones=d<0?line.ore:copper, y=-76+d*10
    const n=bin?.[d<0?line.input:'copper']||0
    for(let i=0;i<Math.min(2,n);i++) lot(c,-119+16*i,y,tones)
    // The simulation reserves this lot at tick zero. The remaining
    // bin counts above are loose material only, never the reserved pair.
    if(receiving && ticks<31){
      const lift=ease((ticks-11)/20)
      const x=-119+16*n
      lot(c,x+(-79-x)*lift,y-d*7*lift,tones)
    }
    if(receiving && ticks<52){
      const reach=ease(ticks/9), lift=ease((ticks-11)/20)
      const pull=ease((ticks-30)/22)
      const x=-96+(-119+16*n+96)*reach
      arm(c,d,x+(-79-x)*lift-17*pull,y+d*(4*(1-reach)-7*lift+11*pull),
        ease((ticks-8)/4)*(1-ease((ticks-27)/5)))
    }else if(receiving) arm(c,d,-96,y+4*d,0)
  }
}
function belt(c,index,time){
  const [x,y,u,v]=belts[index]
  const length=Math.hypot(u-x,v-y)
  c.save()
  c.translate(x,y)
  c.rotate(Math.atan2(v-y,u-x))
  if(time===undefined){
    box(c,length/2,0,length,16,ink)
    box(c,length/2,0,length,12,slate)
    for(const d of [-1,1]){
      box(c,length/2,d*6.5,length,1,steel)
      for(let i=0;i<length;i+=8) box(c,i,d*6.5,2,1.3,light)
    }
  }else{
    const end=index===3?15:21
    for(let i=22+time*24%8;i<length-end-4;i+=8){
      box(c,i,0,1.2,10,'#132338')
      for(const d of [-1,1]) segment(c,i+2,4*d,i+4,0,1,'#758aa3')
    }
  }
  c.restore()
}
function machine(c,x,kind,turn){
  c.save()
  c.translate(x,-76)
  c.rotate(turn)
  hex(c,0,0,24,ink)
  hex(c,0,0,22.5,steel)
  hex(c,0,0,21,slate)
  if(kind) c.drawImage(stamp(kind),-20,-20,40,40)
  else {
    hex(c,0,0,17,ink)
    hex(c,0,0,12,steel)
    hex(c,0,0,11,slate)
    hex(c,0,0,7.5,ink)
    hex(c,0,0,6,steel)
    hex(c,0,0,4,ink)
    for(let i=0;i<6;i++){
      box(c,15,0,10,4,'#0d1d32')
      box(c,16,0,7,3,light)
      box(c,11,0,2,2,gold)
      c.rotate(Math.PI/3)
    }
  }
  c.restore()
}

// Trusses and open space behind the line, with paired docking jaws
// bracketing the stock hex. Keep the central 24 units completely clear.
function frame(c,{color}){
  for(let x=-120;x<120;x+=24){
    segment(c,x,-99,x+12,-80,4,slate)
    segment(c,x+12,-80,x+24,-99,4,steel)
  }
  box(c,0,-99,258,9,ink)
  box(c,0,-100,258,5,slate)
  box(c,0,-102,258,1,light)
  for(let x=-120;x<=120;x+=24){
    box(c,x,-100,13,1.2,color)
    box(c,x+9,-100,2,3.5,steel)
  }
  for(const x of [-111,-42,36,111]){
    box(c,x,-102,28,8,ink)
    box(c,x,-103,27,4,steel)
    warning(c,x,-103)
  }
  for(const x of [-80,-4,73]){
    box(c,x,-89,17,8,ink)
    for(let j=-6;j<=6;j+=3) box(c,x+j,-89,1,6,steel)
  }
  segment(c,-42,-64,-47,-42,12,slate)
  segment(c,36,-64,28,-31,12,slate)
  segment(c,-47,-42,28,-42,10,ink)
  segment(c,-47,-42,28,-42,4,steel)
  segment(c,-47,-42,28,-42,1,color)
  segment(c,-29,-42,-29,-22,7,ink)
  segment(c,-29,-42,-29,-22,4,steel)
  segment(c,-29,-42,-29,-22,2,slate)
  for(const s of [-1,1]){
    segment(c,s*16,-29,s*32,-20,4,slate)
    segment(c,s*16,-29,s*32,-20,.75,color)
    box(c,s*32,-20,3,3,light)
  }
}
function tray(c,kind,stock,t){
  const {color,turn}=lines[kind]
  c.save()
  c.translate(28,-31)
  c.rotate(turn)
  hex(c,0,0,16.6,ink)
  hex(c,0,0,15.5,stock?color:steel)
  hex(c,0,0,14.4,ink)
  if(stock){
    glow(c,0,0,22+2*Math.sin(4*t),color)
    c.drawImage(stamp(kind),-13,-13,26,26)
  }else{
    hex(c,0,0,9,slate)
    hex(c,0,0,8,ink)
  }
  c.restore()
  c.save()
  c.translate(-40,-42)
  c.rotate(turn)
  box(c,0,0,63,15,ink)
  box(c,0,-7,63,.7,steel)
  box(c,0,7,63,.7,slate)
  box(c,-31,0,1.3,13,color)
  c.fillStyle=stock?color:light
  c.font='bold 8px monospace'
  c.textAlign='center'
  c.textBaseline='middle'
  c.fillText(kind.toUpperCase()+' ×'+stock,0,.3)
  c.restore()
}

// Only two static canvases, independent of the clock and current order.
// Leave the centre and negative space between the trusses transparent.
function deck(line){
  if(line.image) return line.image
  const image=document.createElement('canvas')
  image.width=(272+88)*4
  image.height=96*4
  const c=image.getContext('2d')
  c.scale(4,4)
  c.translate(136,110)
  frame(c,line)
  for(let i=0;i<belts.length;i++) belt(c,i)
  hopper(c,line.ore)
  machine(c,-42,'refinery',line.turn)
  machine(c,36,'workshop',line.turn)
  machine(c,111,null,line.turn)
  // Keep the resting arms and rollers on the same sheet, off to the
  // right. Active rollers never draw over baked-in teeth.
  c.translate(246,0)
  mill(c,line,0)
  for(const d of [-1,1]) arm(c,d,-96,-76+d*14,0)
  line.image=image
  return image
}

function freight(c,line,i,x,y){
  if(i===1){
    block(c,x,y-3,8,3.6,1,line.ore)
    block(c,x,y+2.3,7,3.7,1,copper)
    for(const j of [-2,0,2]) box(c,x+j,y+2.3,.8,3.7,copper[0])
  }else{
    box(c,x,y,10,9,ink)
    if(line.ore===silica){
      box(c,x,y,8,7,'#209387')
      box(c,x,y,4,4,ink)
      for(const d of [-1,1]) for(const j of [-2,0,2]) box(c,x+j,y+3*d,1,2,gold)
    }else{
      block(c,x,y-1,6,6,2,copper)
      box(c,x,y,3,3,slate)
      for(const d of [-1,1]) box(c,x+3.5*d,y,1.5,7,light)
    }
  }
}
function weld(c,x,y,t){
  const flicker=Math.sin(t*61)
  glow(c,x,y,13+flicker*3,'#82ebff')
  box(c,x,y,4,2,'#ffffff')
  for(let i=0;i<9;i++){
    const a=2.4*i+Math.floor(t*5+i*.41)
    const age=(i*.41+t*5)%1
    const d=age*(12+i)
    segment(c,x+d*Math.cos(a),y+d*Math.sin(a),x+(d+3)*Math.cos(a),
      y+(d+3)*Math.sin(a),1-age*.75,i%2?gold:'#f3ffff')
  }
}
export function drawFoundry(c,t,production){
  for(const {kind,active,stock,progress,ticks=progress*360,bin} of production){
    const line=lines[kind]
    c.save()
    c.rotate(line.turn)
    c.drawImage(deck(line),0,0,272*4,96*4,-136,-110,272,96)
    const p=ticks<=240?ticks/120:ticks/60-2
    const melting=active && ticks<120
    feed(c,line,bin,melting?ticks:null)
    for(let i=1;i<belts.length;i++){
      const working=active && p>=i && p<i+1
      belt(c,i,working?t:0)
      if(i===1){
        // A spare pair stays on the short output rack until the next
        // order. A run using these offcuts starts at the rack itself.
        const reserved=working?1:0
        const pairs=Math.min(bin?.[line.product]||0,bin?.coil||0)
        for(let n=0;n<Math.min(2,pairs-reserved);n++) freight(c,line,i,-17+n*10,-89)
        if(working) freight(c,line,i,-23+59*(p-1),-76)
      }else if(i===2 && working) freight(c,line,i,36+75*(p-2),-76)
    }
    // Four legs in six seconds. The final leg carries the actual tool
    // into its socket. Only the simulation can mark it as available.
    if(active){
      if(p>=3){
        const f=Math.min(1,p-3)
        c.save()
        c.translate(111-83*f,-76+45*f)
        c.rotate(line.turn)
        c.drawImage(stamp(kind),-10,-10,20,20)
        c.restore()
      }
      if(melting && ticks>102) freight(c,line,1,-42+19*ease((ticks-102)/18),-76)
      if(p>1.85 && p<2.15) weld(c,36,-76,t)
      if(p>2.65 && p<3.05) weld(c,111,-76,t)
    }
    const pulse=Math.sin(3*t+line.turn)
    if(melting && ticks>=87) glow(c,-42,-76,19+pulse*2,'#ff9322')
    glow(c,111,-76,9+pulse*2,line.color)
    box(c,111,-76,3,2,'#f2ffff')
    for(const x of [-80,-4,73]){
      const y=-100
      glow(c,x,y,7+pulse,line.color)
      box(c,x,y,3,1.3,'#f5fff7')
    }
    tray(c,kind,stock,t)
    c.restore()
  }
}
