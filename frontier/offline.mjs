// Keep the browser-only module graph self-contained. Data URLs preserve
// module scope without depending on a bundler, file server or CDN.
import { readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';

const source = name => readFileSync(new URL(name, import.meta.url), 'utf8');
// A hull can appear in the field, on a passage and in the background.
// Share the same instance in every renderer instead of recursively copying
// each dependency into every import URL.
export function offlinePage() {
  const imports = {};
  function inline(name) {
    const key = 'signal/'+name;
    if (!imports[key]) {
      const js = source(name).replace(/from '\.\/([a-z]+\.mjs)'/g, (_, dependency) =>
        "from '"+inline(dependency)+"'");
      imports[key]='data:text/javascript;base64,'+Buffer.from(js).toString('base64');
    }
    return key;
  }
  const main = inline('game.mjs');
  const js = '<script type="importmap">'+JSON.stringify({imports})+'</script>'+
    '<script type="module">import "'+main+'"</script>';
  return source('index.html')
    .replace('<link rel="stylesheet" href="./styles.css">', () => '<style>'+source('styles.css')+'</style>')
    .replace('<script type="module" src="./game.mjs"></script>', () => js);
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href)
  process.stdout.write(offlinePage());
