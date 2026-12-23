// Inline only the four browser modules and stylesheet. Each data URL keeps
// its ES module scope, so no bundler or external requests are needed.
import { readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';

const source = name => readFileSync(new URL(name, import.meta.url), 'utf8');
export function offlinePage() {
  const js = source('game.mjs').replace(/from '\.\/(sim|paint|audio)\.mjs'/g, (_, name) =>
    "from 'data:text/javascript;base64," + Buffer.from(source(name+'.mjs')).toString('base64') + "'");
  return source('index.html')
    .replace('<link rel="stylesheet" href="./styles.css">', () => '<style>'+source('styles.css')+'</style>')
    .replace('<script type="module" src="./game.mjs"></script>', () => '<script type="module">'+js+'</script>');
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href)
  process.stdout.write(offlinePage());
