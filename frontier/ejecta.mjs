// Particle paths are functions of the simulation clock. No retained particles
// or use of the sector's ore generator during rendering.
function noise(n) {
  n = Math.imul(n ^ (n >>> 16), 0x7feb352d);
  n = Math.imul(n ^ (n >>> 15), 0x846ca68b);
  return ((n ^ (n >>> 16)) >>> 0) / 4294967296;
}

function chip(c,x,y,size,spin,hot) {
  c.save();
  c.translate(x,y);
  c.rotate(spin);
  c.scale(size,size);
  // A square cut face with the upper and right planes still attached.
  c.fillStyle = hot ? '#ff9345' : '#516984';
  c.fillRect(-0.68,-0.32,1,1);
  c.fillStyle = hot ? '#ffe197' : '#9db2c9';
  c.beginPath();
  c.moveTo(-0.68,-0.32); c.lineTo(-0.32,-0.68);
  c.lineTo(0.68,-0.68); c.lineTo(0.32,-0.32);
  c.fill();
  c.fillStyle = hot ? '#a74223' : '#24334a';
  c.beginPath();
  c.moveTo(0.32,-0.32); c.lineTo(0.68,-0.68);
  c.lineTo(0.68,0.32); c.lineTo(0.32,0.68);
  c.fill();
  if (hot) {
    c.fillStyle = '#fff7c2';
    c.fillRect(-0.52,-0.17,0.54,0.54);
  }
  c.restore();
}

function flare(c,r) {
  const light = c.createRadialGradient(0,0,0,0,0,r);
  light.addColorStop(0,'#ffffdf');
  light.addColorStop(0.15,'#ffba57ce');
  light.addColorStop(0.42,'#ff631b65');
  light.addColorStop(1,'#ff531500');
  c.fillStyle = light;
  c.fillRect(-r,-r,2*r,2*r);
}

function spark(c,angle,d,length) {
  const x = Math.cos(angle), y = Math.sin(angle);
  c.moveTo(x*d,y*d);
  c.lineTo(x*(d+length),y*(d+length));
}

export function cutting(c,rock,ship,tick) {
  c.save();
  c.translate(rock.x,rock.y);
  c.rotate(Math.atan2(ship.y-rock.y,ship.x-rock.x));
  c.translate(rock.r*0.86,0);
  const alpha = c.globalAlpha;
  const heat = 1-rock.hp/rock.maxHp;
  const pulse = 0.5+0.5*Math.sin(tick*0.73);
  flare(c,14+8*heat+4*pulse);
  c.fillStyle = '#fffce2';
  c.fillRect(-2,-2-pulse,4,4+2*pulse);
  // Each fragment gets a fresh launch vector only when its lifetime wraps.
  c.beginPath();
  for (let i=0;i<10;i++) {
    const time = tick+i*7, t = time%17/17;
    const key = Math.floor(time/17)*19+i;
    const angle = (i%2?1:-1)*(0.25+noise(key)*1.33);
    spark(c,angle,t*(13+noise(key+137)*22),(1-t)*6);
  }
  c.strokeStyle = '#ffe8a4';
  c.lineWidth = 1.15;
  c.stroke();
  for (let i=0;i<4;i++) {
    const time = tick+i*8, t = time%32/32;
    const key = Math.floor(time/32)*7+i;
    const angle = (i%2?1:-1)*(0.5+noise(key)*1.04);
    const d = t*(22+noise(key+74)*24);
    c.globalAlpha = alpha*(1-t*t);
    chip(c,Math.cos(angle)*d,Math.sin(angle)*d,2+heat*1.6,t*angle*3,i%3===0);
  }
  c.restore();
}

export function fracture(c,event,age) {
  if (age<0 || age>=1.3) return;
  const r = event.radius ?? 30;
  const alpha = c.globalAlpha;
  c.save();
  c.translate(event.x,event.y);
  c.rotate(event.angle);
  if (age<0.3) {
    const t = age/0.3;
    c.globalAlpha = alpha*(1-t)**2;
    flare(c,r*(1.45+t));
    c.beginPath();
    for (let i=0;i<22;i++)
      spark(c,i*2.4,r*(0.45+t*(1.25+noise(event.id+i))),11*(1-t));
    c.lineWidth = 1.4;
    c.strokeStyle = '#ffd18c';
    c.stroke();
  }
  // The two real ore bodies split along the beam. Cast the rubble to the
  // sides, leaving the centre and both towing paths readable.
  for (let i=0;i<20;i++) {
    const key = event.id*131+i;
    const t = age/(0.55+0.75*noise(key));
    if (t>=1) continue;
    const angle = (i%2?1:-1)*(0.52+noise(key+27)*(Math.PI-1.04));
    const size = 2.5+noise(key+51)*r*0.135;
    const d = r*(0.28+0.53*noise(key+82))+age*(175-12*size);
    const spin = (noise(key+106)-0.5)*(3+11*age);
    c.globalAlpha = alpha*(1-t)*(1-t*t);
    chip(c,Math.cos(angle)*d,Math.sin(angle)*d,size,spin,i%4===0);
  }
  c.restore();
}
