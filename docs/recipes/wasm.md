# Cross-compiling to WebAssembly

A WebAssembly language server is one module that runs on every platform.
The scaffold's VS Code client runs it with Node.js; this requires VS Code
1.101 or later. Outside VS Code, the runner needs Node.js 22 or later. The steps
below use the `wasi-release` preset of a generated project.

## Install the tools

By default, the presets use wasi-sdk 35 or newer, which provides a WASI compiler
and libraries. This script installs and verifies it, the same way on Linux,
macOS and Windows, on your machine and in CI:

```bash
curl -fsSLO https://ydaveluy.github.io/cursiv/fetch-wasi-sdk.cmake
cmake -P fetch-wasi-sdk.cmake
```

The presets find it in `~/wasi-sdk`. To use an SDK elsewhere, point `WASI_SDK`
at it:

```bash
export WASI_SDK=/path/to/wasi-sdk
```

## Build the server

```bash
cmake --preset wasi-release
cmake --build --preset wasi-release --target mylang_lsp
```

The parser generator is still built and run natively on your machine. The
WASI presets use their own build directories, apart from the native ones.

To try the server, select `wasi-release` or `wasi-debug` in VS Code and press
F5. See [Ship an editor extension](../learn/editor-integration.md).

## Package the extension

The build copies the module, its runner `wasi-run.mjs` and the license
notices into `vscode/server/`. The scaffold's `vscode/package.json` already
includes that directory. Then package the client:

```bash
cd vscode
npm install
npm run package
```

The `.vsix` contains the client and the WebAssembly server. To check its
contents, see [Packaging](../learn/editor-integration.md#packaging).

## Run in VS Code for the Web

The same `.vsix` also runs in VS Code for the Web, such as vscode.dev and
github.dev. There, `src/extension.web.ts` runs `server/<id>_lsp.wasm` on VS
Code's WASI host, the `ms-vscode.wasm-wasi-core` extension. The server reads
the workspace folders through it, including a GitHub repository opened in the
browser.

The extension offers to install `ms-vscode.wasm-wasi-core` the first time,
then reloads the window.

To try it locally, build the WASI server into `vscode/server/`, then serve VS
Code for the Web with the extension and open <http://localhost:3000>:

```bash
cd vscode
npm run compile
npx @vscode/test-web --coi --browser none --extensionDevelopmentPath=. \
    --extensionId ms-vscode.wasm-wasi-core ../example
```

`--coi` isolates the page, which the server's threads need. To try it on
vscode.dev before publishing, see [Test your web extension in
vscode.dev](https://code.visualstudio.com/api/extension-guides/web-extensions#test-your-web-extension-in-vscode.dev).

In VS Code for the Web:

- the server runs only in a trusted workspace;
- adding a folder to the workspace needs a window reload;
- there is no MCP integration.

## Use your own toolchain

The SDK is only the default. To use another compiler, write a toolchain file
that names it and adds the flags it needs to target WASI threads:

```cmake
# cmake/my-wasi.cmake
set(CMAKE_SYSTEM_NAME      WASI)
set(CMAKE_SYSTEM_PROCESSOR wasm32)
set(CMAKE_CXX_COMPILER     /path/to/c++)
set(CMAKE_SYSROOT          /path/to/wasi-sysroot)
```

Then configure with it instead of a preset:

```bash
cmake -B build-my-wasi -G Ninja --toolchain cmake/my-wasi.cmake
cmake --build build-my-wasi --target mylang_lsp
```

Cursiv needs C++ exceptions, wasi-libc and WebAssembly SIMD. It adds the
options for exceptions and tail calls for Clang only; another compiler must
enable both itself.

## Use exceptions in another library

Targets that link Cursiv get its WASI options, exceptions included. A library
that uses exceptions without linking Cursiv links `cursivWasi`, which exists in
WASI builds only:

```cmake
target_link_libraries(mylib PRIVATE $<TARGET_NAME_IF_EXISTS:cursivWasi>)
```

## Add application imports

The Cursiv runner can load an application-owned host module before starting
WebAssembly:

```bash
node vscode/server/wasi-run.mjs --host-module /path/to/host.mjs vscode/server/mylang_lsp.wasm --stdio
```

The module exports `createHost(context)`, which returns the extra `imports` and
`env`:

```js
export function createHost({ memory }) {
  return {
    imports: {
      app: {
        read_byte(offset) {
          return new Uint8Array(memory().buffer)[offset >>> 0];
        },
      },
    },
    env: { APP_MODE: 'embedded' },
  };
}
```

Call `memory()` inside the imported functions to get the current memory. The
`CURSIV_WASI_HOST_MODULE` environment variable selects the same module without
the flag. From a shell, give the WASI server absolute paths.

## Advanced: build configuration

To start again from a fresh CMake cache, run
`cmake --fresh --preset wasi-release`. The
[CMake reference](../reference/cmake.md#options) lists the WASI options, such
as the memory limit.
