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

- A/D turn the hull. W accelerates along the nose. Add Shift to boost. The arrow keys work too. Release thrust to coast. The winged circle follows your actual velocity. The camera lets you drift across the screen before it catches up.
- Hold S to brake along your direction of travel. It holds at zero until you let go. Hold S from rest to back up. Release reverse to fire a short braking burst. Forward thrust overrides it. On touch, turn with the left buttons. The Boost button includes thrust. A drag turns horizontally, adds thrust upward and brakes downward.
- Hold Space until the rock splits. Let go. The line stays attached. From rest, hold S to reverse the fragment through Prospect. Press again near the new coil. Carry it east to Cinder. Follow the edge marker to find the ring.
- A second press while towing throws ore in the direction of the nose. The cutting beam cannot hurt a ship. A coil casts off gently. A single amber arc warns of damage. Two red arcs mean the current trajectory could be lethal.
- Check the route with M. After the first rescue, open your credit balance inside any active ring. The winch extends your reach from 175 to 265 metres. The shield halves impact damage, rounded up. Each installation costs 40 credits and replaces your current equipment.
- Solo progress is saved in this browser. The flight deck pauses solo play. Use **Join crew** to enter a separate shared sector. Open a second browser context on the same server to fly together. The shared clock keeps running while anyone is connected.
- The flight deck offers **Save offline flight** for a self-contained copy of the game. It starts an independent solo save. You can also run `node frontier/offline.mjs > Signal-Frontier.html`.

## The asteroid belt

Blue-grey rocks in the distance move in parallax. The brighter, copper-veined bodies in the flight plane are solid. Hold the beam on one to cut through the outer blocks. The opening exposes a hot vein. A partial cut stays on the rock after you release the beam or reload. At fracture, the tug catches one of two ore fragments. The smaller flying chips are visual debris.

The client projects the exposed faces of seeded cubic solids, caching only the latest raster of each nearby body. The sector keeps its existing circular collision envelope until fracture. Saves record the cut direction, pose and health. They never store voxel meshes.

## Found a station

Once Cinder is lit, follow GULL-7's faint return. Fly within 180 metres to discover Haven. You can always tap the radio, choose **Routes**, then select **Prospect** to continue the relay chain. Lighting Terminus opens FINCH's route to Farwatch. Either settlement can come first.

1. Mine the exposed seam. Tow ore through the parent ring (Cinder for Haven, Terminus for Farwatch).
2. Hook the violet frame at the press. Tow it through the wreck. The first frame lights the beacon, the second opens a repair dock, the third opens the market. After your first installation the founder can help haul frames. Abandoned frames return to the press.
3. Bring ore directly to an open market. An empty market offers 36 credits. Each load in stock cuts the base offer by 6 to a minimum of 12. Trust adjusts your price by two credits per point. A station consumes one load every 30 seconds of simulation time.

Rescue, exploration, construction and relief deliveries earn trust. Hitting the founder with thrown ore costs three points. Open **Logbook** for each pilot's last memory, permanent construction credits and the sector's 36 most recent milestones. The route chart shows each founder's current job, wallet and trust in you.

## Corridor Post

Open **Ship → Fly the mail route** for a short solo flight with its own save. You can also open [the mail flight](http://127.0.0.1:8787/#post) directly. Switch back with **Return to the campaign**. The full campaign unlocks the same route when both markets open. Crew pilots share one set of letters.

At Haven, tap Tow or press Space to take the first letter. Follow the marker southeast to Farwatch. Carry each reply back through the other station's ring. Each crossing pays 60 credits, earns trust with the recipient and lights one quarter of the direct route. Lost letters drift home. The Logbook keeps all four letters with their couriers' signatures.

The last delivery opens the express lane. Mine the rose-marked seam beside either station. Haul its ore to the opposite market for a 24-credit premium. Loaded tugs can reach 300 m/s inside the lights, up from 214 m/s. The boost works in both directions.

## Operational boundaries

One process hosts one small sector for up to eight pilots. HOST defaults to loopback. PORT defaults to 8787. The server checkpoints to `saves/frontier.json` every ten seconds and on ordinary shutdown. Use FRONTIER_SAVE=off for an ephemeral sector. Reconnect from the same browser within 45 seconds to keep your hull. After that the hull releases its cargo and slot. The server retains up to 128 dormant profiles with credits, fittings and trust. Clearing browser storage loses access to that identity. There is no public account system. Keep this server private.

Simulation advances at 60 Hz. The server accepts controls, coalesces movement, preserves action edges and sends snapshots at 15 Hz. Clients predict movement and replay unacknowledged inputs. Only confirmed events generate crew audio. Snapshot size is bounded by a small belt and event window. A public, larger world would need interest management and durable identities.

## Verification

Run `node --test frontier/*.test.mjs` for simulation and server coverage. The browser lane runs `tests/frontier.spec.ts` against a disposable server, exercising the controls, survey records, route switching, offline edition and transitions between solo and shared flight.

The expedition spans three relays and two fixed outposts. Trade continues after construction. This sector does not import the original campaign, station currency zones, construction catalogue, signed cargo history or production network.

## Empire

Open [Empire](http://127.0.0.1:8787/#empire) or press **X** in solo flight. Time in the cockpit stops while you issue orders. Only **End turn** advances the map. Click the turn number to review incoming ships, dispatches, charter availability and production. **Legacy** shows scores, victory conditions, recent history and a new campaign option. Replace the strategy save with a new seed to change the map. Your Prospect flight survives.

- **Explore.** The first chart has 32 systems. Survey Tarn for 5 credits. A deep scan costs 10 more. Each survey reveals new contacts. Settle a transmitter world to recover metal, science or ships.
- **Expand.** A charter costs 18 metal plus 12 credits. You need an adjacent colony. Another charter becomes available three turns later. Develop grows infrastructure automatically. Defend prioritizes bastions, shipyards and squadrons.
- **Exploit.** Specialize worlds, trade metal on the exchange, invest in nine discoveries. Trade agreements earn credits. Alliances add science. A grant improves trust. Truces delay declarations of war.
- **Fight.** Choose Move fleet at a colony. Select a connected, surveyed destination. Set the ship count. Reinforcements land before attacks. Waves from the same empire combine. Combat resolves automatically. Exceed the defending power to capture the world.
- **Fly.** Launch from a colony to mine its belt. Hold Space on the starting rock. Use S from rest to reverse through the dock. The first delivery per turn funds the empire. Press X to resume command. Flight resumes the current tug. Prospect returns to the original campaign, leaving the colony belt behind.

Win by holding 16 systems, eliminating all rivals, uniting eight colonies with alliances across all surviving powers (at least two rivals), broadcasting from four relics for three turns after Ascension, or leading the score at turn 100. Losing the final colony ends your campaign.

Empire saves locally in the current browser. Crew flight and the short mail route use separate worlds. Both remain independent of strategic orders.
