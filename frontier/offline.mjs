// Keep the browser-only module graph self-contained. Data URLs preserve
// module scope without depending on a bundler, file server or CDN.
import { readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';

const source = name => readFileSync(new URL(name, import.meta.url), 'utf8');
function inline(name) {
  return source(name).replace(/from '\.\/([a-z]+\.mjs)'/g, (_, dependency) =>
    "from 'data:text/javascript;base64," + Buffer.from(inline(dependency)).toString('base64') + "'");
}
export function offlinePage() {
  const js = inline('game.mjs');
  return source('index.html')
    .replace('<link rel="stylesheet" href="./styles.css">', () => '<style>'+source('styles.css')+'</style>')
    .replace('<script type="module" src="./game.mjs"></script>', () => '<script type="module">'+js+'</script>');
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href)
  process.stdout.write(offlinePage());
