// Offset rows preserve every old east/west and north/south joint. Odd
// rows sit half a cell to the right, including rows above the origin.
export function hexPoint(x,y){
  return {x:x+.5*(y&1),y:y*Math.sqrt(3)/2}
}
export function adjacent(a,b){
  const dx=b.x-a.x,dy=Math.abs(b.y-a.y)
  if(!dy) return Math.abs(dx)===1
  return dy===1 && (dx===0 || dx===((a.y&1)?1:-1))
}
