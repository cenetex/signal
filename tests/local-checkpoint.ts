// Observe the IDBFS completion assignment in the page. A later autosave can
// return storage to busy before a cross-process generation poll sees ready.
export async function checkpointInPage(requestSave = true): Promise<{ before: number; saved: number }> {
  const mod = (window as any).Module;
  const storage = mod.signalLocalPersistence;
  const original = Object.getOwnPropertyDescriptor(storage, 'state');
  if (!original || !('value' in original)) throw new Error('Expected local persistence state');
  let state = original.value;
  let pending: { resolve: (generation: number) => void; reject: (error: Error) => void } | undefined;
  const generation = () => mod.ccall('signal_debug_local_save_generation', 'number', [], []);
  Object.defineProperty(storage, 'state', {
    configurable: true, enumerable: original.enumerable,
    get: () => state,
    set: value => {
      state = value;
      if (pending && value !== 2) {
        const waiter = pending;
        pending = undefined;
        if (value === 1) waiter.resolve(generation());
        else waiter.reject(new Error(`Local checkpoint failed with storage state ${value}`));
      }
    },
  });
  const ready = (): Promise<number> => {
    if (state === 1) return Promise.resolve(generation());
    if (state !== 2) return Promise.reject(new Error(`Local checkpoint failed with storage state ${state}`));
    return new Promise((resolve, reject) => { pending = { resolve, reject }; });
  };
  let timer: ReturnType<typeof setTimeout> | undefined;
  try {
    return await Promise.race([
      (async () => {
        const before = await ready();
        if (before <= 0) throw new Error('Expected a completed initial local checkpoint');
        if (!requestSave) return { before, saved: before };
        if (mod.ccall('signal_save_local_world', 'number', [], []) !== 1)
          throw new Error('Local checkpoint request failed');
        const saved = await ready();
        if (saved <= before) throw new Error('Local checkpoint generation should advance');
        return { before, saved };
      })(),
      new Promise<never>((_, reject) => {
        timer = setTimeout(() => reject(new Error('Local checkpoint completion timed out')), 30_000);
      }),
    ]);
  } finally {
    clearTimeout(timer);
    Object.defineProperty(storage, 'state', { ...original, value: state });
  }
}
