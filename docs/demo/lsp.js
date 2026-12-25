// Monaco features backed by the language server of the active session. The
// providers are registered once per Monaco language; each call asks
// `session()` for the server currently running, if any.

const toRange = (monaco, r) =>
  new monaco.Range(r.start.line + 1, r.start.character + 1, r.end.line + 1, r.end.character + 1);
const fromPosition = (p) => ({ line: p.lineNumber - 1, character: p.column - 1 });
const fromRange = (r) => ({
  start: { line: r.startLineNumber - 1, character: r.startColumn - 1 },
  end: { line: r.endLineNumber - 1, character: r.endColumn - 1 },
});
const doc = (model) => ({ textDocument: { uri: model.uri.toString() } });

// Plain text shown through Markdown: entities, tags and Markdown signs
// escaped, runs of spaces kept, each line a paragraph.
const escapeMarkdown = (text) => text.replace(/&/g, '&amp;').replace(/</g, '&lt;')
  .replace(/[\\`*_{}[\]()#+\-!~]/g, '\\$&')
  .replace(/[ \t]+/g, (run) => '&nbsp;'.repeat(run.length)).replace(/>/g, '\\>').replace(/\n/g, '\n\n');

const markdown = (contents) => {
  if (contents == null) return [];
  const one = (c) => typeof c === 'string' ? { value: c }
    : c.kind === 'plaintext' ? { value: escapeMarkdown(c.value) }  // MarkupContent
    : c.kind ? { value: c.value }
    : { value: '```' + (c.language ?? '') + '\n' + c.value + '\n```' };  // MarkedString
  return Array.isArray(contents) ? contents.map(one) : [one(contents)];
};
// A completion's documentation: a string is plain text, which Monaco shows as is.
const documentation = (d) => d == null || typeof d === 'string' ? d
  : d.kind === 'plaintext' ? d.value : { value: d.value };

// LSP kinds are 1-based enums with the same names as Monaco's.
const LSP_COMPLETION_KINDS = [, 'Text', 'Method', 'Function', 'Constructor', 'Field', 'Variable', 'Class',
  'Interface', 'Module', 'Property', 'Unit', 'Value', 'Enum', 'Keyword', 'Snippet', 'Color', 'File',
  'Reference', 'Folder', 'EnumMember', 'Constant', 'Struct', 'Event', 'Operator', 'TypeParameter'];

// An edit made against a document version applies only while the editor holds
// that version: `null` otherwise, or when it creates, renames or deletes files.
// `documentChanges`, when present, replace `changes`.
export function workspaceEdit(monaco, edit, documents = []) {
  const edits = [];
  const push = (uri, textEdits, versionId) => {
    for (const e of textEdits)
      edits.push({ resource: monaco.Uri.parse(uri), versionId,
                   textEdit: { range: toRange(monaco, e.range), text: e.newText } });
  };
  if (!edit?.documentChanges) {
    for (const [uri, textEdits] of Object.entries(edit?.changes ?? {})) push(uri, textEdits);
    return { edits };
  }
  for (const change of edit.documentChanges) {
    if (!change.textDocument) return null;
    const { uri, version } = change.textDocument;
    const open = version == null ? undefined : documents.find((d) => d.uri === uri);
    if (version != null && open?.version !== version) return null;
    push(uri, change.edits, open?.model.getVersionId());
  }
  return { edits };
}

// The open document a diagnostics publication is about. One made for a
// version the editor has moved past is stale: the next one replaces it.
export function diagnosedDocument(documents, params) {
  const document = documents.find((d) => d.uri === params.uri);
  return params.version == null || document?.version === params.version ? document : undefined;
}

const locations = (monaco, result) => {
  if (!result) return [];
  return (Array.isArray(result) ? result : [result]).map((l) => l.targetUri
    ? { uri: monaco.Uri.parse(l.targetUri), range: toRange(monaco, l.targetSelectionRange ?? l.targetRange) }
    : { uri: monaco.Uri.parse(l.uri), range: toRange(monaco, l.range) });
};

export function registerLanguageFeatures(monaco, languageId, session, diagnosticsOf) {
  const L = monaco.languages;
  // Monaco keeps the previous semantic tokens on cancellation and clears them on null.
  const call = async (method, params, token) => {
    const s = session();
    if (!s?.server?.running) return null;
    try {
      const result = await s.server.request(method, params, token);
      if (!token?.isCancellationRequested) return result;
    } catch (error) {
      if (error?.code !== -32800 && !token?.isCancellationRequested) return null;
    }
    throw Object.assign(new Error('Canceled'), { name: 'Canceled' });
  };
  const caps = () => session()?.capabilities ?? {};

  L.registerCompletionItemProvider(languageId, {
    triggerCharacters: caps().completionProvider?.triggerCharacters,
    async provideCompletionItems(model, position, _context, token) {
      const result = await call('textDocument/completion', { ...doc(model), position: fromPosition(position) }, token);
      const items = Array.isArray(result) ? result : result?.items ?? [];
      const word = model.getWordUntilPosition(position);
      const fallback = new monaco.Range(position.lineNumber, word.startColumn, position.lineNumber, word.endColumn);
      return {
        incomplete: !Array.isArray(result) && !!result?.isIncomplete,
        suggestions: items.map((item) => {
          const edit = item.textEdit;
          const range = !edit ? fallback
            : edit.range ? toRange(monaco, edit.range)
            : { insert: toRange(monaco, edit.insert), replace: toRange(monaco, edit.replace) };
          return {
            label: item.label,
            kind: L.CompletionItemKind[LSP_COMPLETION_KINDS[item.kind] ?? 'Text'],
            detail: item.detail,
            documentation: documentation(item.documentation),
            insertText: edit?.newText ?? item.insertText ?? item.label,
            insertTextRules: item.insertTextFormat === 2 ? L.CompletionItemInsertTextRule.InsertAsSnippet : undefined,
            sortText: item.sortText, filterText: item.filterText, range,
            additionalTextEdits: item.additionalTextEdits?.map((e) => ({ range: toRange(monaco, e.range), text: e.newText })),
            command: item.command && { id: item.command.command, title: item.command.title, arguments: item.command.arguments },
          };
        }),
      };
    },
  });

  L.registerHoverProvider(languageId, {
    async provideHover(model, position, token) {
      const hover = await call('textDocument/hover', { ...doc(model), position: fromPosition(position) }, token);
      if (!hover) return null;
      return { contents: markdown(hover.contents), range: hover.range && toRange(monaco, hover.range) };
    },
  });

  L.registerDefinitionProvider(languageId, {
    async provideDefinition(model, position, token) {
      return locations(monaco, await call('textDocument/definition', { ...doc(model), position: fromPosition(position) }, token));
    },
  });

  L.registerReferenceProvider(languageId, {
    async provideReferences(model, position, context, token) {
      return locations(monaco, await call('textDocument/references',
        { ...doc(model), position: fromPosition(position), context: { includeDeclaration: context.includeDeclaration } }, token));
    },
  });

  L.registerDocumentHighlightProvider(languageId, {
    async provideDocumentHighlights(model, position, token) {
      const result = await call('textDocument/documentHighlight', { ...doc(model), position: fromPosition(position) }, token);
      return (result ?? []).map((h) => ({ range: toRange(monaco, h.range), kind: (h.kind ?? 1) - 1 }));
    },
  });

  L.registerRenameProvider(languageId, {
    async resolveRenameLocation(model, position, token) {
      const result = await call('textDocument/prepareRename', { ...doc(model), position: fromPosition(position) }, token);
      if (!result) return { range: undefined, text: '', rejectReason: 'This element cannot be renamed.' };
      if (result.start) return { range: toRange(monaco, result), text: model.getValueInRange(toRange(monaco, result)) };
      if (result.range) return { range: toRange(monaco, result.range), text: result.placeholder };
      const word = model.getWordAtPosition(position);
      return word && { range: new monaco.Range(position.lineNumber, word.startColumn, position.lineNumber, word.endColumn), text: word.word };
    },
    async provideRenameEdits(model, position, newName, token) {
      const edit = await call('textDocument/rename', { ...doc(model), position: fromPosition(position), newName }, token);
      if (!edit) return { edits: [], rejectReason: 'The server did not rename this element.' };
      return workspaceEdit(monaco, edit, session()?.documents) ?? { edits: [], rejectReason: 'The document changed: rename again.' };
    },
  });

  const formatting = (method) => async (model, rangeOrOptions, optionsOrToken, maybeToken) => {
    const isRange = method === 'textDocument/rangeFormatting';
    const options = isRange ? optionsOrToken : rangeOrOptions;
    const token = isRange ? maybeToken : optionsOrToken;
    const params = { ...doc(model), options: { tabSize: options.tabSize, insertSpaces: options.insertSpaces } };
    if (isRange) params.range = fromRange(rangeOrOptions);
    const edits = await call(method, params, token);
    return (edits ?? []).map((e) => ({ range: toRange(monaco, e.range), text: e.newText }));
  };
  L.registerDocumentFormattingEditProvider(languageId, {
    provideDocumentFormattingEdits: formatting('textDocument/formatting'),
  });
  L.registerDocumentRangeFormattingEditProvider(languageId, {
    provideDocumentRangeFormattingEdits: formatting('textDocument/rangeFormatting'),
  });

  L.registerCodeActionProvider(languageId, {
    async provideCodeActions(model, range, _context, token) {
      const uri = model.uri.toString();
      const lsp = fromRange(range);
      const before = (a, b) => a.line < b.line || (a.line === b.line && a.character <= b.character);
      const diagnostics = (diagnosticsOf(uri) ?? []).filter((d) => before(d.range.start, lsp.end) && before(lsp.start, d.range.end));
      const result = await call('textDocument/codeAction', { ...doc(model), range: lsp, context: { diagnostics } }, token);
      const actions = (result ?? []).filter((a) => a.edit).flatMap((a) => {
        const edit = workspaceEdit(monaco, a.edit, session()?.documents);
        return edit ? [{ title: a.title, kind: a.kind, isPreferred: a.isPreferred, edit }] : [];
      });
      return { actions, dispose() {} };
    },
  });

  L.registerFoldingRangeProvider(languageId, {
    async provideFoldingRanges(model, _context, token) {
      const result = await call('textDocument/foldingRange', doc(model), token);
      return (result ?? []).map((f) => ({ start: f.startLine + 1, end: f.endLine + 1 }));
    },
  });

  L.registerDocumentSymbolProvider(languageId, {
    async provideDocumentSymbols(model, token) {
      const result = await call('textDocument/documentSymbol', doc(model), token);
      const convert = (s) => s.location
        ? { name: s.name, detail: '', kind: s.kind - 1, tags: [], range: toRange(monaco, s.location.range),
            selectionRange: toRange(monaco, s.location.range) }
        : { name: s.name, detail: s.detail ?? '', kind: s.kind - 1, tags: [], range: toRange(monaco, s.range),
            selectionRange: toRange(monaco, s.selectionRange), children: (s.children ?? []).map(convert) };
      return (result ?? []).map(convert);
    },
  });

  // Fired when a server becomes ready: tokens asked before it are stale.
  const tokensChanged = new monaco.Emitter();
  L.registerDocumentSemanticTokensProvider(languageId, {
    onDidChange: tokensChanged.event,
    getLegend: () => caps().semanticTokensProvider?.legend ?? { tokenTypes: [], tokenModifiers: [] },
    async provideDocumentSemanticTokens(model, previousResultId, token) {
      const full = 'textDocument/semanticTokens/full';
      const result = previousResultId != null && caps().semanticTokensProvider?.full?.delta
        ? await call(full + '/delta', { ...doc(model), previousResultId }, token)
        : await call(full, doc(model), token);
      if (!result) return null;
      const { resultId, edits, data } = result;
      if (edits) return { resultId, edits: edits.map((edit) =>
        edit.data ? { ...edit, data: new Uint32Array(edit.data) } : edit) };
      return { resultId, data: new Uint32Array(data) };
    },
    releaseDocumentSemanticTokens() {},
  });
  return { refresh: () => tokensChanged.fire() };
}
