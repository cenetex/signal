import { adjacent, hexPoint } from './hex.mjs'

// Scan the bounded grid once so shared neighbours appear only once.
// Match the centre of the rendered assembly, even on an offset row.
export function sockets(layout,angle=0){
  if(!layout.length) return []
  const points=layout.map(p=>hexPoint(p.x,p.y))
  const xs=points.map(p=>p.x), ys=points.map(p=>p.y)
  const cx=(Math.min(...xs)+Math.max(...xs))/2
  const cy=(Math.min(...ys)+Math.max(...ys))/2
  const cos=Math.cos(angle), sin=Math.sin(angle)
  const open=[]
  for(let y=-2;y<=2;y++) for(let x=-3;x<=3;x++){
    if(layout.some(p=>p.x===x && p.y===y)) continue
    if(!layout.some(p=>adjacent(p,{x,y}))) continue
    const point=hexPoint(x,y)
    const u=point.x-cx, v=point.y-cy
    open.push({x,y,dx:u*cos-v*sin,dy:u*sin+v*cos})
  }
  return open
}
