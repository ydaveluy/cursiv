// The Requirements extension for VS Code for the Web, such as vscode.dev. The
// WebAssembly server `server/requirements_lsp.wasm` runs on VS Code's WASI host
// and reads the workspace through it.

import * as vscode from 'vscode';
import { LanguageClient } from 'vscode-languageclient/browser';
import { hasWasiHost, startWasiServer, workspaceUris } from './wasiServer';

const KEY = 'requirements';
const LABEL = 'Requirements';
const SERVER = 'requirements_lsp';
const LANGUAGES = ["requirements-lang", "tests-lang"];

let client: LanguageClient | undefined;

export async function activate(context: vscode.ExtensionContext): Promise<void> {
    if (!hasWasiHost(LABEL)) {
        return;
    }
    const outputChannel = vscode.window.createOutputChannel(`cursiv ${LABEL}`, {
        log: true
    });
    context.subscriptions.push(outputChannel);
    const { uriConverters, mountPoints } = workspaceUris();
    client = new LanguageClient(`cursiv-${KEY}`, `cursiv ${LABEL}`,
        () => startWasiServer(context, `${SERVER}.wasm`, outputChannel, mountPoints),
        {
            documentSelector: LANGUAGES.map((language) => ({ language })),
            outputChannel,
            uriConverters
        });
    await client.start();
}

export async function deactivate(): Promise<void> {
    const running = client;
    client = undefined;
    await running?.stop();
}
