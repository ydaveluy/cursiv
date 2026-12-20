// Runs the WebAssembly language server on VS Code's WASI host, the
// `ms-vscode.wasm-wasi-core` extension, as VS Code for the Web needs. The
// server reads the workspace folders: one folder is /workspace, several are
// /workspaces/<name>.

import * as vscode from 'vscode';
import { Wasm, type Readable, type Writable } from '@vscode/wasm-wasi/v1';
import {
    Emitter,
    ReadableStreamMessageReader,
    WriteableStreamMessageWriter,
    type LanguageClientOptions,
    type MessageTransports
} from 'vscode-languageclient';

const WASI_HOST = 'ms-vscode.wasm-wasi-core';

// True when the WASI host is installed. Otherwise offers to install it, then
// reloads the window so that the server starts.
export function hasWasiHost(label: string): boolean {
    if (vscode.extensions.getExtension(WASI_HOST)) {
        return true;
    }
    void offerWasiHost(label);
    return false;
}

async function offerWasiHost(label: string): Promise<void> {
    const install = 'Install';
    const choice = await vscode.window.showWarningMessage(
        `The ${label} language server needs the WebAssembly host extension (${WASI_HOST}).`,
        install);
    if (choice === install) {
        await vscode.commands.executeCommand('workbench.extensions.installExtension', WASI_HOST);
        await vscode.commands.executeCommand('workbench.action.reloadWindow');
    }
}

// The limits of the memory the module imports, read from its import section.
// The WASI host needs them, not a `WebAssembly.Memory`. A Cursiv server
// imports only functions and its memory.
function importedMemory(bytes: Uint8Array): WebAssembly.MemoryDescriptor {
    let at = 8;
    const byte = () => {
        if (at >= bytes.length) throw new Error('Truncated WebAssembly module');
        return bytes[at++];
    };
    const leb = () => {
        let value = 0;
        for (let shift = 0; shift <= 28; shift += 7) {
            const part = byte();
            value += (part & 0x7f) * 2 ** shift;
            if (!(part & 0x80)) return value;
        }
        throw new Error('Invalid LEB128 in WebAssembly module');
    };
    const skipName = () => {
        const length = leb();
        at += length;
    };
    while (at < bytes.length) {
        const section = byte();
        const size = leb();
        const end = at + size;
        if (section === 2) {
            for (let count = leb(); count > 0; --count) {
                skipName();
                skipName();
                const kind = byte();
                if (kind === 0x00) {
                    leb();
                } else if (kind === 0x02) {
                    const flags = leb();
                    const initial = leb();
                    return flags & 0x01
                        ? { initial, maximum: leb(), shared: (flags & 0x02) !== 0 }
                        : { initial };
                } else {
                    throw new Error(`Unexpected WebAssembly import of kind ${kind}`);
                }
            }
        }
        at = end;
    }
    throw new Error('The WebAssembly module imports no memory');
}

// The workspace folders as the server sees them, and back.
export function workspaceUris(): Pick<LanguageClientOptions, 'uriConverters'> {
    const folders = vscode.workspace.workspaceFolders ?? [];
    const pairs = folders.map(folder => ({
        code: folder.uri.toString().replace(/\/$/, ''),
        wasm: vscode.Uri.file(folders.length === 1 ? '/workspace' : `/workspaces/${folder.name}`).toString(),
    }));
    const swap = (uri: vscode.Uri, from: 'code' | 'wasm', to: 'code' | 'wasm') => {
        const value = uri.toString();
        const pair = pairs.find(p => value === p[from] || value.startsWith(`${p[from]}/`));
        return pair ? pair[to] + value.slice(pair[from].length) : value;
    };
    return {
        uriConverters: {
            code2Protocol: uri => swap(uri, 'code', 'wasm'),
            protocol2Code: value => vscode.Uri.parse(swap(vscode.Uri.parse(value), 'wasm', 'code')),
        }
    };
}

// The process's standard output as a stream the client reads messages from.
function readable(from: Readable) {
    const ended = new Emitter<void>();
    const failed = new Emitter<unknown>();
    return {
        stream: {
            onData: (listener: (data: Uint8Array) => void) => from.onData(listener),
            onClose: ended.event,
            onError: failed.event,
            onEnd: ended.event,
        },
        ended,
        failed,
    };
}

// The process's standard input as a stream the client writes messages to.
function writable(to: Writable) {
    const never = new Emitter<never>();
    return {
        onClose: never.event,
        onError: never.event,
        onEnd: never.event,
        write: (data: Uint8Array | string) =>
            typeof data === 'string' ? to.write(data, 'utf-8') : to.write(data),
        end: () => { /* the process owns its standard input */ },
    };
}

// Starts `server/<module>` with one worker thread per core but one, and
// returns its standard streams. Its standard error goes to `log`.
export async function startWasiServer(
    context: vscode.ExtensionContext, module: string,
    log: vscode.LogOutputChannel): Promise<MessageTransports> {
    const wasm = await Wasm.load();
    const bytes = await vscode.workspace.fs.readFile(
        vscode.Uri.joinPath(context.extensionUri, 'server', module));
    // The typings of @vscode/wasm-wasi declare only part of the WebAssembly API.
    const compiled = (WebAssembly as unknown as {
        compile(bytes: Uint8Array): Promise<WebAssembly.Module>
    }).compile(bytes);
    const cores = (globalThis as { navigator?: { hardwareConcurrency?: number } })
        .navigator?.hardwareConcurrency ?? 1;
    const process = await wasm.createProcess(module, compiled, importedMemory(bytes), {
        stdio: { in: { kind: 'pipeIn' }, out: { kind: 'pipeOut' }, err: { kind: 'pipeOut' } },
        mountPoints: [{ kind: 'workspaceFolder' }],
        env: { CURSIV_WORKERS: String(Math.max(0, cores - 1)) },
    });
    const decoder = new TextDecoder();
    process.stderr?.onData(data => log.info(decoder.decode(data, { stream: true }).trimEnd()));
    const out = readable(process.stdout!);
    process.run().then(
        code => code === 0 ? out.ended.fire() : out.failed.fire(new Error(`${module} exited with ${code}`)),
        error => out.failed.fire(error));
    return {
        reader: new ReadableStreamMessageReader(out.stream),
        writer: new WriteableStreamMessageWriter(writable(process.stdin!)),
        detached: false,
    };
}
