// Integer blueprints use the flight plane as their deck. Height rises
// towards the viewer. Only the outer shell survives into the sprite atlas.
const directions = [[1,0,0],[-1,0,0],[0,1,0],[0,-1,0],[0,0,1],[0,0,-1]];
const at = (x,y,z) => x + 256*y + 65536*z;

// Shadow, side, deck, sunlight. Emitters keep their colour in shadow.
const swatches = {
  hull:   ['#43516a','#8395a8','#e9e4d3','#fff9e6'],
  steel:  ['#293852','#5b728d','#9fb6cb','#d5e5ee'],
  slate:  ['#101a31','#293856','#495d7d','#7386a0'],
  ink:    ['#050a16','#0a1123','#142336','#25344a'],
  copper: ['#742e26','#bf5124','#f78730','#ffb34e'],
  gold:   ['#924321','#da7828','#ffb942','#ffe399'],
  blue:   ['#1b2257','#334b95','#547bea','#90baff'],
  teal:   ['#0a3852','#12657a','#39afa9','#83eee3'],
  rose:   ['#671c41','#aa365c','#fa6686','#ffabb5'],
  violet: ['#402969','#6f50ab','#a48be5','#dfccff'],
  ice:    ['#87dae9','#bdffff','#f2fffa','#ffffff'],
  mint:   ['#139bb1','#32d5d9','#76ffdf','#c5fff3'],
  fire:   ['#fb6a20','#ffab31','#ffe879','#ffffce']
};

export function model(build) {
  const cells = new Map();
  function set(x,y,z,material) {
    const id = at(x,y,z);
    if (material == null) cells.delete(id);
    else cells.set(id,{x,y,z,material});
  }
  function box(x1,y1,z1,x2,y2,z2,material) {
    for (let z=z1;z<=z2;z++) for (let y=y1;y<=y2;y++)
      for (let x=x1;x<=x2;x++) set(x,y,z,material);
  }
  build({set,box});
  const faces = [];
  for (const {x,y,z,material} of cells.values()) {
    const ramp = Array.isArray(material) ? material : swatches[material];
    if (!ramp) throw Error('Unknown voxel material '+material);
    for (let f=0;f<6;f++) {
      const [dx,dy,dz] = directions[f];
      if (cells.has(at(x+dx,y+dy,z+dz))) continue;
      // Recessed faces sit one band deeper than exposed plating.
      const shade = dz===1 && (cells.has(at(x-1,y,z+1)) || cells.has(at(x,y-1,z+1)));
      faces.push({x:x+0.5*dx,y:y+0.5*dy,z:z+0.5*dz,f,ramp,shade});
    }
  }
  return faces;
}

// The camera is slightly off vertical. Rotate the hull in the flight plane
// before projecting it so the lit sides always face the same sun.
export function project(c, faces, yaw, unit) {
  const cs=Math.cos(yaw), sn=Math.sin(yaw);
  const axes = [[cs,sn*0.94,-cs*0.34+sn*0.383],
    [-sn,cs*0.94,sn*0.34+cs*0.383],[0.34,-0.36,1]];
  const visible = [];
  for (const face of faces) {
    const {x,y,z,f,ramp,shade} = face;
    const j=f>>1, sign=f%2 ? -1 : 1;
    if (axes[j][2]*sign<=0.008) continue;
    const u=x*cs-y*sn, v=x*sn+y*cs;
    const light=-(axes[j][0]*0.55+axes[j][1]*0.81)*sign;
    const tone=j===2 ? (shade ? 1 : (u+v<0 ? 3 : 2)) : (light>0.15 ? 1 : 0);
    visible.push({x:u+z*0.34,y:v*0.94-z*0.36,depth:z-u*0.34+v*0.383,
      h:axes[(j+1)%3],v:axes[(j+2)%3],color:ramp[tone],top:j===2});
  }
  visible.sort((a,b)=>a.depth-b.depth);
  c.save();
  c.scale(unit,unit);
  c.lineJoin='round';
  for (const {x,y,h,v,color,top} of visible) {
    const hx=h[0]/2, hy=h[1]/2, vx=v[0]/2, vy=v[1]/2;
    c.beginPath();
    c.moveTo(x-hx-vx,y-hy-vy);
    c.lineTo(x+hx-vx,y+hy-vy);
    c.lineTo(x+hx+vx,y+hy+vy);
    c.lineTo(x-hx+vx,y-hy+vy);
    c.closePath();
    c.fillStyle=color;
    c.fill();
    c.lineWidth=0.095;
    c.strokeStyle=top ? '#08142a51' : '#04081789';
    c.stroke();
    if (top) {
      // Sunward bevel. The other two edges keep the dark key line.
      const a=h[0]+h[1]>0 ? -1 : 1, b=v[0]+v[1]>0 ? -1 : 1;
      c.beginPath();
      c.moveTo(x-hx*a+vx*b,y-hy*a+vy*b);
      c.lineTo(x+hx*a+vx*b,y+hy*a+vy*b);
      c.lineTo(x+hx*a-vx*b,y+hy*a-vy*b);
      c.lineWidth=0.06;
      c.strokeStyle='#fff8db70';
      c.stroke();
    }
  }
  c.restore();
}
