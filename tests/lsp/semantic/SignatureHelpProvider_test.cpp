// The signature help provider gets the whole request: its context tells a
// retrigger from a first request, and its trigger characters reach the
// handshake.

#include "cursiv/semantic/SignatureHelpProvider.hpp"

#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedFoldings.hpp"
#include "cursiv/TestWorkspace.hpp"
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/RecordingClient.hpp"
#include "support/SessionClient.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"

namespace lsp = cursiv::lsp;

namespace {

constexpr std::string_view kUri = "file:///w/a.ws";

// One signature, labelled by whether the popup was reopened.
struct ContextEcho final : cursiv::SignatureHelpProvider {
  [[nodiscard]] lsp::SignatureHelpOptions signatureHelpOptions()
      const override {
    lsp::SignatureHelpOptions options;
    options.triggerCharacters = std::vector<std::string>{"("};
    options.retriggerCharacters = std::vector<std::string>{","};
    return options;
  }

  [[nodiscard]] std::optional<lsp::SignatureHelp> provideSignatureHelp(
      const cursiv::Document&, const lsp::SignatureHelpParams& params,
      const cursiv::CancellationToken&) const override {
    if (params.textDocument.uri != kUri || params.position.line != 0 ||
        params.position.character != 7)
      return {};
    lsp::SignatureHelp help;
    lsp::SignatureInformation signature;
    const bool reopened =
        params.context.has_value() && params.context->isRetrigger;
    signature.label = reopened ? "again" : "first";
    help.signatures.push_back(std::move(signature));
    return help;
  }
};

struct World : support::LspWorkspace {
  support::RecordingClient client;
  World()
      : WorkspaceWorld([](cursiv::LspServices& language) {
          language.signatureHelpProvider = std::make_unique<ContextEcho>();
        }) {
    shared.languageClient = &client;
  }

  [[nodiscard]] cursiv::LanguageServer& server() const {
    return *shared.languageServer;
  }
};

void the_triggers_reach_the_handshake() {
  const World world;
  const lsp::InitializeParams handshake;
  const lsp::InitializeResult result = world.server().initialize(handshake);
  CHECK(result.capabilities.signatureHelpProvider.has_value());
  if (!result.capabilities.signatureHelpProvider.has_value()) return;
  const lsp::SignatureHelpOptions& announced =
      *result.capabilities.signatureHelpProvider;
  CHECK(announced.triggerCharacters.has_value() &&
        announced.triggerCharacters->front() == "(");
  CHECK(announced.retriggerCharacters.has_value() &&
        announced.retriggerCharacters->front() == ",");
}

void the_context_reaches_the_provider() {
  World world;
  support::SessionClient client(world.shared);
  (void)client.initialize();
  cursiv::test::TestWorkspace fixture(world.shared);
  fixture.parse({{kUri, "entity <|call>A {\n}\n"}}, cursiv::kNoCancel);
  const auto& file = fixture.at(kUri);
  const auto check = [&](std::optional<lsp::SignatureHelpContext> context,
                         std::string_view label) {
    lsp::SignatureHelpParams params;
    params.textDocument.uri = std::string(kUri);
    params.position = file.lspRange("call").start;
    params.context = context;
    const auto direct =
        file.signatureHelp("call", cursiv::kNoCancel, std::move(context));
    const auto served = client.ask<lsp::SignatureHelpRequest>(params);
    CHECK(direct.has_value() && served.has_value());
    if (!direct.has_value() || !served.has_value()) return;
    for (const lsp::SignatureHelp* result : {&*direct, &*served})
      CHECK(!result->signatures.empty() &&
            result->signatures.front().label == label);
  };
  check({}, "first");
  lsp::SignatureHelpContext context;
  context.triggerKind = lsp::SignatureHelpTriggerKind::TriggerCharacter;
  context.isRetrigger = true;
  context.triggerCharacter = ",";
  check(std::move(context), "again");
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_triggers_reach_the_handshake();
  the_context_reaches_the_provider();
  return cursiv::test::report("SignatureHelpProvider_test");
}
