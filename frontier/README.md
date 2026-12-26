# Signal / Frontier

**A radio goes quiet. Fly out to fix it.** A rock is cargo until you throw it. A refinery is useful because of the places its output lets you reach. Another ship returning through a dead corridor is the proof that your work mattered.

This is a clean implementation of a playable sector, isolated from production saves and accounts. The first expedition compresses the original mining, production, hauling and settlement loops into one continuous flight. The first relay brings GULL-7 home. Later relays put more space within reach.

## Design constraints

- Keep the pilot in the world. Deliver ore at the refinery. Use the pressed frames to build mines. Watch the first shipment come home.
- One tool changes meaning with custody. Hold to cut or grapple. Release to tow. Press again to cast off. Only physical objects can hit ships.
- Make latency legible. Show the projected hit on approach, render motion immediately, let the authority decide the outcome.
- Share one fixed-step model across solo play, network authority and automated tests. Keep presentation, persistence and network transport outside it.
- Ship a separate entry point. A player can still fly the original sector. Old relay cargo converts to a prepaid construction order.

## Fly

Use Node 22 or newer with the repository dependencies installed. From the repository root run `node frontier/server.mjs`. Open http://127.0.0.1:8787/ in a browser. No compilation is required. The server uses the existing ws dependency. The solo client needs no packages.

- A/D turn the hull. W accelerates along the nose. Add Shift to boost. The arrow keys work too. Release thrust to coast. The winged circle follows your actual velocity. The camera lets you drift across the screen before it catches up.
- Hold S to brake along your direction of travel. It holds at zero until you let go. Hold S from rest to back up. Release reverse to fire a short braking burst. Forward thrust overrides it. On touch, turn with the left buttons. The Boost button includes thrust. A drag turns horizontally, adds thrust upward and brakes downward.
- In a new solo campaign, pick a mining laser or tractor from **Crafted parts**. Snap each to a free face on the control pod. Undo returns a part to its bin. **Launch tug** reveals the construction bay. The upper line turns silica and copper into a laser controller. The lower line turns ferrite and copper into a tractor motor. Each has supplies to replace its tool in six seconds, then stops when its cradle is full.
- Hold Space until the rock splits. Let go once the tractor catches the ore. Hold S from rest to reverse through Prospect. The crane takes your tow. Rollers crush it into mixed grains. The first sorter catches iron for the furnace. The press stamps two ingots into a repair frame. When Prospect comes online, press E to take command. Its anchored drill feeds the next batch. Press Q to undock. Use B to spend the frame on cargo racks for faster towing.
- Dock again with E. Press B at the refinery helm to extend the sorter line. Each new hex costs one frame. The second catches silica, the third copper. A rock yields four grains of its main ore, one of each other ore, plus two pieces of slag. Two matching grains make a finished unit. Odd grains stay in the filter. The last gate dumps everything it missed into space.
- For a faster cut, choose the laser amplifier in Build. **Find copper** guides you to the missing ore. Bring it home, then follow the next marker to silica. The controller uses one copper coil plus one silicon wafer. A drive needs a motor. If the press has used every loose plate, the tug can split a frame for a motor and return the spare plate.
- Bring copper to Prospect. Press F to dispatch a builder once the yard has a frame, a copper winding and both replacement tools. Cinder ships copper home. Build Narrows with a frame plus a controller for silica, then Terminus with two of each for ferrite. The freighter cycles between active mines, skipping full bins. In crew flight the shared ore quota sends the builder automatically.
- A second press while towing throws ore in the direction of the nose. The cutting beam cannot hurt a ship. A single amber arc warns of damage. Two red arcs mean the current trajectory could be lethal.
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

## Star map

Start in the cockpit. Press **X** or tap **Stars**. The map pauses flight. Each watch is 40 seconds of active solo flight. Every port posts the next carrier on each direct lane. Click a distant destination to compare connections. The map highlights a short path, preferring safer arrivals in a tie. Away ports remember mined seams. Prospect retains its original flight save.

Choose a berth. Within 245 m of the port press **Space** or tap **Board**. Deliver any tow before booking. If you miss the departure, the next ship holds a place. On arrival a patrol secures the drop. Otherwise the chart lists the risk of ambush. In an attack, select the left battery with **A** or the right with **D**, then hold **Space** to fire. Touch pilots use the steering arrows and **Fire**. Raiders take ships from the manifest. Survivors can establish a temporary patrol.

### Scale

**Dock to descend. Undock to surface.** In solo flight press **E** near the mint bay to take the next helm. At a distance, **E** targets the bay for automatic capture on approach. Press again to cancel. An amber gantry shows a hull under construction. Press **E** there to read the next job. **Q** launches the carrier from the warship. A second undock launches the tug. Touch pilots use the same buttons on screen.

**Build your fleet in flight.** Each completed hull opens one more flight layer. Each launch earned in flight adds development at the launch port (up to three) plus three watches of escort cover. The next bay is reachable. Larger hulls drift behind the flight plane. Each port keeps its parked fields between visits.

| Flying | First construction assignment | Launch |
| --- | --- | --- |
| Tug | Tow one ferrite to repair Prospect's last frame. | Carrier |
| Carrier | Feed the yard seven ferrite, four copper, two silica. | Warship |
| Warship | Escort a named shipment, make a carrier delivery, supply gas to the yard. | Citadel |
| Citadel | Recover a drive core, escort in a warship, supply gas and a jewel. | Ark |

Commission a project in **X → Orbital yard**. Flight service brings crews together. The production line still needs every physical part. From the Citadel onward, perform one duty on each of the two immediately smaller decks in either order. Duties rotate through freight, escort and recovery. Service follows the fleet. The hull stays at its commissioning port until launch.

**Deeper** and **Shallower** preview charts. Book at your current depth. Tugs can board scheduled carriers at port. Carriers take 48, 96 or 192 tugs between stars. Warships carry carriers between sectors. Citadels carry warships between clusters. The chart opens one 32-node neighbourhood at a time. Travel at depth two or deeper arrives at the destination hub. Captains keep command on arrival. A public ticket from a tug returns you to the tug.

Addresses grow outward in base 32. The canvas draws at most two adjacent hull scales during the zoom, with distant ships reduced to fleet counts. Each sector retains local watches, belts, politics and news on departure. On return, the sector replays up to 64 recent watches of production, shipping, raids and tribute. Earlier whole tribute cycles are skipped. Closing the game adds no time. The pilot keeps credits, allegiance, research, trust and command across crossings. Browser storage limits how many sectors can be saved. The short mail flight and multiplayer sector remain separate.

### Run a freight line

After commissioning a carrier, fly to another settled star. Press **X** at either end of a personally surveyed lane. Assign the local captain in **Freight**. Choose a specific commodity or let the captain fill shortages. Departure removes one lot from the mine depot or the yard. Local production earns 2 CR on delivery with up to 12 CR waiting per route. Transferring imported stock pays no second fee. Full destinations return freight to the origin. Each origin captain can operate one line. Stand down lets the last shipment finish.

The star chart marks the direction of loaded freighters. A red ship means trouble. Take a warship to either endpoint. Hold **Space** alongside the named ship to escort it, or fire on an attacker within range. Blackwake can seize the shipment before arrival. Intercepting a scheduled raid can also save the port’s core from the dragon. A captain still runs the line while you fly elsewhere.

A Citadel needs an active line with a delivery between settled ports. It stations a guard and speeds up the local yard. An Ark needs two linked ports with two residents apiece. It adds a resident and a core at the smallest linked settlement. A Crownship needs three linked settlements plus faction command. It protects the network for six watches. Deeper launches retain those requirements and repeat these three benefits. To extend the network, visit another port by carrier and assign its captain a line back.

### Build a fleet

Prospect contains all three base ores. One lot of ferrite yields two plates. Copper yields two windings. Silica yields two wafers. A frame uses two plates. A motor uses a plate plus a coil. A controller uses a coil plus a wafer. The yard refines, fabricates and fits parts on successive shifts. A tow speeds the work. Bins hold 24 units each. Stop a build to reclaim the parts you supplied.

| Hull | Frames | Motors | Controllers | Gas | Jewels |
| --- | ---: | ---: | ---: | ---: | ---: |
| Prospect repair | 1 | 0 | 0 | 0 | 0 |
| Carrier | 3 | 2 | 2 | 0 | 0 |
| Liner | 4 | 3 | 3 | 0 | 0 |
| Warship | 5 | 4 | 4 | 0 | 0 |
| Citadel | 6 | 5 | 5 | 1 | 0 |
| Ark | 7 | 6 | 6 | 2 | 1 |

Inspect surveyed deposits on the star map. A Warship unlocks gas collection in the violet clouds around Brindle. A Citadel unlocks jewel geodes around Tarn. Fly the tug inside a cloud and hold the cutter to skim it. A recovered drive can also yield a jewel.

### Automate a port

- Once you own a carrier, local crews extract lots at visited, staffed ports. The mine depot and the yard have separate bins. Fly a carrier to a mine, take a load with Space, then deliver it at the exchange. A forge turns the load into double the corresponding intermediate.
- Under **Mine depot**, choose a preferred load. Build a shuttle with one frame, one motor and one controller. At Prospect you can build directly at the mine using its starting two ferrite, one copper and one silica. It transfers one available lot per watch. Set a workshop output to manufacture frames, motors or controllers for export. Feed shipyard mode prioritizes the local hull.
- In **Your fleet**, select a commodity, load it, choose a destination, then hold Space at the exchange. Private flights earn 4 CR per lot of local production accepted at the destination. Raiders can steal cargo. A warship crossing without losses leaves a patrol for three watches.

### Refit at the exchange

Open **Refit** on the map while piloting an unloaded capital ship near the exchange. A carrier has two equipment bays, a warship three, larger vessels four. Choose a slot before installing. Fittings spend loose components or their raw ingredients. Mining drones increase local output. The mobile forge refines cargo automatically. Cargo racks, twin batteries, hangar expansions and crystal drives trade handling against capability. Removing a module salvages one intermediate. Replacing it directly scraps the old one.

### Regional industry

New sectors have distinct charts, port names and resources. Metalworks have dense rings. Hydroponics ports sit in light shoals. Observatories follow spiral arms. Narrow spokes surround core foundries. The first seam stays within cutter reach. Survey reports record the specialty of each discovered port.

### Sell the news

You start with Prospect plus three captains' tips. A pale flare marks a rumour. Select one to see the source. Take the free flight on hearsay, or spend 5 CR for a survey from a direct neighbour. It records the flag, patrols, ships, supplies, relics, risk at the time of reporting and leads to the next ports. Dots mark unconfirmed lanes. A clock marks reports four watches old. Conditions change while you fly.

Fly to get your own survey. Another flag pays 12 CR for a fresh copy, less 2 per watch. Raids, relics and a change of flag carry premiums. Buyers share news across their ports. They need a new survey after six watches, sooner if the flag changes. You keep your chart. The buyer gains two research until its final technology. Purchased reports cannot be resold. Each wider chart has its own records.

### Captains and colours

Meridian favours ore, Orison seeks relics, Vigil values defended crossings. Free Captains run independent ports. Blackwake hunts vulnerable shipping. A pilot can command any of the five groups. Deliver ore to earn two trust with the local faction plus a favour from the port. At eight trust with two local favours, fly their colours and ask for command. Local orders appear only at your current star. Sponsor patrols, settle or recruit a port, dispatch expeditions. Captains may break away from an overextended flag. Research unlocks deep mining, modular yards, patrol relays.

Void goblins consume scrap. Each nest owes the dragon a core every eight watches. Brigands steal cores from exposed ports to sell to the nests. A missed tribute costs the nest half its population. Fewer goblins weaken the raiding fleet. Protect a rich route, divert a core to buy a truce, or fly for the brigands. Raid arrows from surveyed origins give one watch of local notice. Fly within cutter range of the approaching raiders and hold **Space** to break up a raid.

### Design references

- Crownless Carriage's goblin society tests and Crownless 2's Treasure Chain inform the separation of food, money and tribute.
- Old-School Essentials encounter procedures inform timed approaches and the two-dice reaction check.
- [RimWorld](https://rimworldgame.com/) informs the use of named people whose relationships can change an outcome.
- [Europa Universalis IV naval missions](https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/436120/manuals/EUIV_Mare_Nostrum_Mini_Manual_ENG.pdf) inform the choice of protecting trade or living off it.
- Civilization's settlers and trade routes inform the growth of connected ports. Old World's [orders](https://www.designer-notes.com/old-world-designer-notes-1-orders/) and [opinion](https://www.designer-notes.com/old-world-designer-notes-8-opinion/) inform the cost of commitments and internal loyalty.

## Snap construction in the solo campaign

Open the star map with X. At the local orbital yard, **Design ship** opens a 7 × 5 hex grid for a new commission. Choose **Bridge only** to start from scratch. Select a component, then a marked edge to attach it. Select an installed component to move it. All six edges accept connections. Every piece must have a continuous path back to the centre. Undo, reset and cancel leave inventory untouched.

A ship needs a bridge, a drive and at least one hangar. Each hangar carries 48 vessels, up to 192. Extra drives increase thrust. Keep heavy parts near the bridge to turn faster. A frame makes a light connector. Build orders can wait for material deliveries. To **Rebuild** your current ship, return to the exchange, unload cargo and bring the materials for new parts. Moving parts is free. Removal recovers partial salvage.

Use **Design station** at any settled port. Keep at least one drill, workshop and slipway attached to the hub. Each extra drill adds a primary ore lot per watch. Every workshop runs a shuttle cycle using real mine stock once a shuttle is installed. Extra slipways add one unit of work to each stage per shift. Up to four of each facility can operate at a port.


Class determines where each ship flies. Dock a tug inside a carrier, then take that carrier into a warship. Press E to target the larger ship. At the bay, command transfers to its bridge. Q launches the smaller craft again. Distant classes remain scenery until you reach them. Moving parts changes the ship’s handling without changing its class.
