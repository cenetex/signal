# Signal / Frontier

**A radio goes quiet. Fly out to fix it.** A rock is cargo until you throw it. A refinery is useful because of the places its output lets you reach. Another ship returning through a dead corridor is the proof that your work mattered.

This is a clean implementation of a playable sector, isolated from production saves and accounts. The first expedition compresses the original mining, production, hauling and settlement loops into one continuous flight. The first relay brings GULL-7 home. Later relays put more space within reach.

## Design constraints

- Keep the pilot in the world. Fly through the refinery to deliver, collect the actual coil, then carry it out to a dark ring. No menus in that path.
- One tool changes meaning with custody. Hold to cut or grapple. Release to tow. Press again to cast off. Only physical objects can hit ships.
- Make latency legible. Show the projected hit on approach, render motion immediately, let the authority decide the outcome.
- Share one fixed-step model across solo play, network authority and automated tests. Keep presentation, persistence and network transport outside it.
- Ship a separate entry point. A player can still fly the original sector. No deployment changes, save migrations or dependency upgrades.

## Fly

Use Node 22 or newer with the repository dependencies installed. From the repository root run `node frontier/server.mjs`. Open http://127.0.0.1:8787/ in a browser. No compilation is required. The server uses the existing ws dependency. The solo client needs no packages.

- Steer with WASD, arrow keys or a drag. Shift brakes. On touch, use the left pad with the right tool button.
- Hold Space until the rock splits. Let go. The line stays attached. Tow the fragment through Prospect. Press again near the new coil. Carry it east to Cinder. Follow the edge marker to find the ring.
- A second press while towing throws ore in the direction of the nose. The cutting beam cannot hurt a ship. A coil casts off gently. A single amber arc warns of damage. Two red arcs mean the current trajectory could be lethal.
- Check the route with M. After the first rescue, open your credit balance inside any active ring. The winch extends your reach from 175 to 265 metres. The shield halves impact damage, rounded up. Each installation costs 40 credits and replaces your current equipment.
- Solo progress is saved in this browser. The flight deck pauses solo play. Use **Join crew** to enter a separate shared sector. Open a second browser context on the same server to fly together. The shared clock keeps running while anyone is connected.
- The flight deck offers **Save offline flight** for a self-contained copy of the game. It starts an independent solo save. You can also run `node frontier/offline.mjs > Signal-Frontier.html`.

## Operational boundaries

One process hosts one small sector for up to eight pilots. HOST defaults to loopback. PORT defaults to 8787. The server checkpoints to `saves/frontier.json` every ten seconds and on ordinary shutdown. Use FRONTIER_SAVE=off for an ephemeral sector. Reconnect from the same tab within 45 seconds to keep the same pilot. A longer absence releases the slot and its wallet. There is no public account system. Keep this server private.

Simulation advances at 60 Hz. The server accepts controls, coalesces movement, preserves action edges and sends snapshots at 15 Hz. Clients predict movement and replay unacknowledged inputs. Only confirmed events generate crew audio. Snapshot size is bounded by a small belt and event window. A public, larger world would need interest management and durable identities.

## Verification

Run `node --test frontier/*.test.mjs` for simulation and server coverage. The browser lane runs `tests/frontier.spec.ts` against a disposable server, exercising the controls, offline edition and transitions between solo and shared flight.

The three relays form one complete expedition. Mining and throwing remain available afterwards. This sector does not import the original campaign, station currency zones, construction catalogue, signed cargo history or production network.
