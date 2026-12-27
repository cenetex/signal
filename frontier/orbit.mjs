// Backdrop worlds are built at atlas resolution and discarded after baking.
// Their bands follow latitude in the 3D volume, including the dark limb.
const ice = ['#080f21','#0e1933','#172651','#1b3966','#215380','#367b9e','#62adbe','#a5dae0'];
const storm = ['#090f20','#151c37','#262952','#364174','#475b91','#6884ae','#92b7d1','#d1e6ea'];
const rust = ['#0c1224','#211932','#39233b','#623444','#8c4d48','#bb7051','#dca875','#fbdea0'];

export function globe(v,moon) {
  const r=moon ? 9 : 19;
  const ramps=[ice,storm,rust].map(palette=>palette.map((color,i)=>
    [palette[Math.max(0,i-3)],palette[Math.max(0,i-1)],color,color]));
  for(let x=-r;x<=r;x++) for(let y=-r;y<=r;y++) {
    const column=r*r-x*x-y*y;
    if (column<0) continue;
    const depth=Math.floor(Math.sqrt(column));
    for(let z=-depth;z<=depth;z++) {
      const lat=y+0.31*x+0.18*z;
      const wave=lat+0.9*Math.sin(x*0.35+z*0.15)+0.4*Math.sin(z+0.8*y);
      const stripe=Math.sin(wave*0.9)+0.5*Math.sin(wave*1.8);
      const sun=(-0.74*x-0.65*y-0.1*z)/r;
      const shelf=moon ? Math.cos(x*1.4+y)*Math.sin(y-z*0.62) : stripe*0.64;
      const tone=Math.min(7,Math.max(0,Math.floor(1.35+5.8*sun+shelf)));
      const rock=moon ? 2 : stripe>0.81 ? 1 : 0;
      v.set(x,y,z,ramps[rock][tone]);
    }
  }
}

// The far side disappears behind the globe. Two fine rings of ice flank
// a thicker, broken band. Each block has a sunlit lip and a shaded underside.
export function rings(c,front) {
  c.save();
  c.rotate(0.37);
  for (const [radius,count,width] of [[1.23,150,0.026],[1.36,155,0.055],[1.44,170,0.063],[1.62,200,0.022]]) {
    for (let i=0;i<count;i++) {
      const grain=Math.sin(i*327+count*53);
      if (grain>0.91 && width<0.04) continue;
      const t=(i+0.5)*Math.PI/count*(front?1:-1);
      const x=Math.cos(t)*radius, y=Math.sin(t)*radius*0.28;
      const w=width*(1+grain*0.21);
      c.fillStyle=x>0.4?'#182844':'#304667';
      c.fillRect(x,y,w,w*0.71);
      c.fillStyle=x>0.4?'#385474':grain>0.45?'#98c7dc':'#628cb2';
      c.fillRect(x,y,w,w*0.28);
    }
  }
  c.restore();
}
