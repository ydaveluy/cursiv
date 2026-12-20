import { rmSync } from 'node:fs';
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

for (const context of contexts) {
  if (watch) {
    await context.watch();
  } else {
    await context.rebuild();
    await context.dispose();
  }
}
