#!/usr/bin/env node
// A request is answered after the notifications sent before it: a request
// right behind a `didChange` sees the changed document.
import assert from 'node:assert/strict';
import path from 'node:path';
import { fileUri, startSession } from './session-client.mjs';

const [serverPath, folder] = process.argv.slice(2);
if (!serverPath || !folder) {
  console.error('usage: lsp-order-session.mjs <server> <folder>');
  process.exit(2);
}

const { send, waitFor, request, end: serverEnd } = startSession(serverPath);

const uri = fileUri(path.join(folder, 'order.dmodel'));

let failed = false;
try {
  await request({ method: 'initialize', params: {
    processId: process.pid, rootUri: null, capabilities: {},
    workspaceFolders: [{ uri: fileUri(folder), name: 'workspace' }] } }, 'initialize');
  send({ method: 'initialized', params: {} });

  send({ method: 'textDocument/didOpen', params: { textDocument: {
    uri, languageId: 'domain-model', version: 1,
    text: 'entity Alpha { }\n' } } });
  await waitFor((m) => m.method === 'textDocument/publishDiagnostics' &&
                       m.params.uri === uri && m.params.version === 1, 'the first diagnostics');

  // Once settled, a keystroke and the request right behind it.
  send({ method: 'textDocument/didChange', params: {
    textDocument: { uri, version: 2 },
    contentChanges: [{ text: 'entity Beta { }\nentity Gamma { }\n' }] } });
  const answer = await request({ method: 'textDocument/documentSymbol',
                                 params: { textDocument: { uri } } }, 'the documentSymbol result');
  const names = (answer.result ?? []).map((s) => s.name).join(',');
  console.log(`documentSymbol after one keystroke: ${names || '(none)'}`);
  if (names !== 'Beta,Gamma') {
    failed = true;
    console.error(`FAIL: answered from the document before the change`);
  }

  // A rename must see both buffers, including trivia inside qualified names.
  const declaration = 'package outer { package lib  . /* note */ core { datatype Unit } }';
  const use = fileUri(path.join(folder, 'use.dmodel'));
  send({ method: 'textDocument/didChange', params: {
    textDocument: { uri, version: 3 },
    contentChanges: [{ text: declaration + '\n' }] } });
  const text = 'entity Use { f : outer./* scope */lib  . /* nested */ core./* units */Unit }\n';
  send({ method: 'textDocument/didOpen', params: { textDocument: {
    uri: use, languageId: 'domain-model', version: 1, text } } });
  const position = { line: 0, character: text.indexOf('Unit') };
  const selection = await request({ method: 'textDocument/prepareRename', params: {
    textDocument: { uri: use }, position } }, 'prepareRename');
  assert.deepEqual(selection.result, { start: position, end: { line: 0, character: position.character + 4 } });
  for (const [name, replacement] of [['Unit', 'Measure'], ['lib', 'units.base'], ['outer', 'root']]) {
    const rename = await request({ method: 'textDocument/rename', params: {
      textDocument: { uri }, position: { line: 0, character: declaration.indexOf(name) },
      newName: replacement } }, 'rename ' + name);
    const [edit] = rename.result.changes[use];
    const changed = text.slice(0, edit.range.start.character) + edit.newText +
                    text.slice(edit.range.end.character);
    const expected = name === 'lib'
      ? text.replace('lib', 'units').replace('core', 'base')
      : text.replace(name, replacement);
    assert.equal(changed, expected);
  }

  await request({ method: 'shutdown' }, 'shutdown');
  send({ method: 'exit' });
} catch (error) {
  failed = true;
  console.error(String(error && error.message ? error.message : error));
}

const end = await serverEnd();
if (end !== 'code 0') {
  failed = true;
  console.error(`FAIL: the server ended with ${end}`);
}
process.exit(failed ? 1 : 0);
