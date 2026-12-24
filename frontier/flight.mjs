// Keyboard and touch describe forces in the tug's frame, never a world vector.
export function flightInput(keys, buttons, stick) {
  const left = keys.has('KeyA') || keys.has('ArrowLeft') || buttons.has('left')
  const right = keys.has('KeyD') || keys.has('ArrowRight') || buttons.has('right')
  const forward = keys.has('KeyW') || keys.has('ArrowUp') || buttons.has('ahead') || buttons.has('boost')
  const back = keys.has('KeyS') || keys.has('ArrowDown') || buttons.has('stop')
  return {
    turn: left || right ? Number(!!right) - Number(!!left) : stick?.turn || 0,
    thrust: forward ? 1 : back ? 0 : stick?.thrust || 0,
    brake: !!(back || stick?.brake),
    boost: keys.has('ShiftLeft') || keys.has('ShiftRight') || buttons.has('boost')
  }
}

// Stationary framing until the tug reaches the edge. Build lead only on
// sustained runs, keeping room to read an approach and turn for the return.
export function follow(camera, pilot, dt, touch) {
  const {width:w, height:h, zoom:z} = camera
  const narrow = Math.max(0, Math.min(1, (0.82 - w/h)/0.24))
  const halfW = w/(2*z), halfH = h/(2*z)
  const dzX = halfW * (0.45 - 0.22*narrow)
  const dzY = halfH * (0.4 - 0.18*narrow)
  const baseY = pilot.y + (touch ? halfH*0.136 : 0)
  if (camera.reset || Math.abs(pilot.x-camera.x)>halfW*0.85 || Math.abs(baseY-camera.y)>halfH*0.85) {
    const opening = w<660 && Math.hypot(pilot.x-192,pilot.y)<40
    camera.x = pilot.x - (opening ? 40 : 0)
    camera.y = baseY
    camera.cruise = 0
    camera.reset = false
    return
  }
  const dx = pilot.x-camera.x, dy = baseY-camera.y
  const speed = Math.hypot(pilot.vx,pilot.vy)
  const outside = Math.abs(dx)>=dzX*0.98 || Math.abs(dy)>=dzY*0.98
  const running = speed>90 && (outside || camera.cruise>0)
  camera.cruise = running ? Math.min(1.6,(camera.cruise || 0)+dt) : 0
  const edge = 1-Math.exp(-8*dt)
  camera.x += Math.sign(dx)*Math.max(0,Math.abs(dx)-dzX)*edge
  camera.y += Math.sign(dy)*Math.max(0,Math.abs(dy)-dzY)*edge
  if (camera.cruise>0.5) {
    const drift = 1-Math.exp(-2.8*(camera.cruise-0.5)*dt)
    const lead = Math.min(0.42, 0.42*Math.min(halfW,halfH)/speed)
    camera.x += (pilot.x+lead*pilot.vx-camera.x)*drift
    camera.y += (baseY+lead*pilot.vy-camera.y)*drift
  }
}
