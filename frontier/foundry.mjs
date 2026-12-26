// Twin assembly lines flank the open launch lane. The second line turns
// through 180° but the part stamps and stock lettering stay upright.
import { stamp } from './assembly.mjs'

const ink='#061123',steel='#677e96',light='#b3cadd',slate='#253955',gold='#ffbf53'
const silica=['#185679','#329fce','#6adfff','#c1f9ff']
const ferrite=['#702b3e','#c14a39','#ff7b64','#ffbaa0']
const copper=['#794126','#cc6a26','#ffbc47','#ffe999']
const lines={
  laser:{turn:0,color:'#ffb34c',ore:silica},
  tractor:{turn:Math.PI,color:'#5affdc',ore:ferrite}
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
    for(let row=0;row<3;row++) for(let col=0;col<7;col++){
      const h=(col*17+row*7)%5
      block(c,-126+5*col,-5+y+5*row-h*.8,4.8,4,h*.8+1.5,material)
    }
    box(c,-112,y+8,39,2.3,ink)
    box(c,-112,y+7,39,.8,light)
    box(c,-92,y,3,13,steel)
    box(c,-92,y,1,9,material[2])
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
  image.width=272*4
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
  line.image=image
  return image
}

function freight(c,line,i,x,y){
  if(i===0){
    for(const d of [-1,1]){
      const ore=d<0?line.ore:copper
      block(c,x-1.5,y+d*3,4,4,1,ore)
      block(c,x+2,y+d*3,3,3,1,ore)
      block(c,x,y+d*3-1,3,3,1,ore)
    }
  }else if(i===1){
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
  for(const {kind,active,stock,progress} of production){
    const line=lines[kind]
    c.save()
    c.rotate(line.turn)
    c.drawImage(deck(line),-136,-110,272,96)
    // Ore and refined goods each travel for two seconds. The controller
    // or motor takes one more second, followed by the assembled tool.
    const seconds=progress*6
    const p=seconds<=4?seconds/2:seconds-2
    for(let i=0;i<belts.length;i++){
      belt(c,i,active?t:0)
      if(i<3){
        const [x,y,u]=belts[i]
        const f=active?p-i:(i<2?.5:-1)
        if(f>=0 && f<=1) freight(c,line,i,x+22+(u-x-44)*f,y)
      }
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
      if(p>.85 && p<1.15) weld(c,-42,-76,t)
      if(p>1.85 && p<2.15) weld(c,36,-76,t)
      if(p>2.65 && p<3.05) weld(c,111,-76,t)
    }
    const pulse=Math.sin(3*t+line.turn)
    glow(c,-42,-76,17+pulse*2,'#ff9322')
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
