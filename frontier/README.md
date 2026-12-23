# Signal / Frontier

**A radio goes quiet. Fly out to fix it.** A rock is cargo until you throw it. A refinery is useful because of the places its output lets you reach. Another ship returning through a dead corridor is the proof that your work mattered.

This is a clean implementation of a playable sector, isolated from production saves and accounts. The first expedition compresses the original mining, production, hauling and settlement loops into one continuous flight. The first relay brings GULL-7 home. Later relays put more space within reach.

## Design constraints

- Keep the pilot in the world. Fly through the refinery to deliver, collect the actual coil, then carry it out to a dark ring. No menus in that path.
- One tool changes meaning with custody. Hold to cut or grapple. Release to tow. Press again to cast off. Only physical objects can hit ships.
- Make latency legible. Show the projected hit on approach, render motion immediately, let the authority decide the outcome.
- Share one fixed-step model across solo play, network authority and automated tests. Keep presentation, persistence and network transport outside it.
- Ship a separate entry point. A player can still fly the original sector. No deployment changes, save migrations or dependency upgrades.
