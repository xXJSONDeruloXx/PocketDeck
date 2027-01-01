// Steam's own page gets these three as one script, so an error in one of them stops all of them.
const fs = require('node:fs'), vm = require('node:vm');
new vm.Script(['play', 'gamescope', 'own'].map((n) => fs.readFileSync(`app/steam-${n}.js`, 'utf8')).join(''), { filename: 'steam-page.js' });
new vm.Script(fs.readFileSync('app/steam-web.js', 'utf8'), { filename: 'steam-web.js' });
console.log('page scripts: ok');
