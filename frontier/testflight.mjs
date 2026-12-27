import assert from 'node:assert/strict'
import { BRAKE, DT, TURN_RATE } from './sim.mjs'

// Fly through the same controls the client sends. Brake early to account for
// the tug's momentum. Do not write to the ship or the simulation clock.
export function approach(p, goal, run, { boost = true, standOff = 0 } = {}) {
  let peak = 0
  for (let i = 0; i < 1100; i++) {
    const x = goal.x - p.x, y = goal.y - p.y
    const remaining = Math.hypot(x, y) - standOff
    const speed = Math.hypot(p.vx, p.vy)
    peak = Math.max(peak, speed)
    if (remaining < 20 && speed < 2) {
      run(1, { park: true })
      return peak
    }
    const heading = Math.atan2(y, x) - p.angle
    const error = Math.atan2(Math.sin(heading), Math.cos(heading))
    const turn = Math.max(-1, Math.min(1, error / (TURN_RATE * DT)))
    // Integrate deceleration with linear drag up to a full stop.
    const drag = p.tow ? 0.6 : 0.45
    const stop = (speed - BRAKE / drag * Math.log1p(speed * drag / BRAKE)) / drag
    const brake = speed >= 2 && (remaining <= stop + 10 || Math.abs(error) > 0.3)
    const thrust = !brake && Math.abs(error) < 0.05 ? 1 : 0
    run(1, { turn, thrust, brake, boost: boost && !!thrust })
  }
  assert.fail('Missed ' + JSON.stringify(goal) + ' at ' + [p.x, p.y])
}
