import { existsSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import esbuild from 'esbuild';

const production = process.argv.includes('--production');
const watch = process.argv.includes('--watch');

if (!watch) {
  rmSync('out', { recursive: true, force: true });
}

// Bundle the extension and its dependencies into one file per host: Node for
// the desktop, a web worker for VS Code for the Web. VS Code provides `vscode`.
const common = {
  bundle: true,
  format: 'cjs',
  external: ['vscode'],
  sourcemap: !production,
  minify: production,
  metafile: true,
  logLevel: 'info',
};
const contexts = await Promise.all([
  esbuild.context({
    ...common,
    entryPoints: ['src/extension.ts'],
    outfile: 'out/extension.js',
    platform: 'node',
    target: 'node20', // The Node.js version of VS Code 1.91.
  }),
  esbuild.context({
    ...common,
    entryPoints: ['src/extension.web.ts'],
    outfile: 'out/extension.web.js',
    platform: 'browser',
    target: 'es2022',
  }),
]);

const packages = new Set();
for (const context of contexts) {
  if (watch) {
    await context.watch();
  } else {
    const { metafile } = await context.rebuild();
    for (const input of Object.keys(metafile.inputs)) {
      const [folder] = /^.*node_modules\/(@[^/]+\/)?[^/]+/.exec(input) ?? [];
      if (folder && existsSync(`${folder}/package.json`)) packages.add(folder);
    }
    await context.dispose();
  }
}

// The license notices of the npm packages in the bundles, to ship with them.
if (!watch) {
  const notices = [...packages].sort().map((folder) => {
    const { name, version, license } = JSON.parse(readFileSync(`${folder}/package.json`, 'utf8'));
    const texts = readdirSync(folder, { withFileTypes: true })
      .filter((file) => file.isFile() && /^(licen[sc]e|copying|notice|third.?party)/i.test(file.name))
      .map((file) => readFileSync(`${folder}/${file.name}`, 'utf8').trim());
    return [`${name} ${version} (${license})`, ...texts].join('\n\n');
  });
  writeFileSync('out/THIRD-PARTY-NOTICES.txt', notices.join(`\n\n${'='.repeat(70)}\n`) + '\n');
}
