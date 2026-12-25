#pragma once

#include <memory>
#include <mutex>

#include "cursiv/McpService.hpp"

// The default tool set over one workspace, on top of the core services. A
// language derives it, overrides `createServer` and registers its own tools on
// the base's server.

namespace cursiv {

class McpServer;
struct SharedCoreServices;

class DefaultMcpService : public McpService {
 public:
  DefaultMcpService(SharedCoreServices& shared, McpServiceOptions options);

  [[nodiscard]] std::unique_ptr<McpServer> createServer() const override;

 protected:
  // One method per default tool, so a language keeps some and replaces others.
  virtual void registerDiagnosticsTool(McpServer& server) const;
  virtual void registerValidateTool(McpServer& server) const;
  virtual void registerDocumentsTool(McpServer& server) const;
  virtual void registerTextDocumentContentTool(McpServer& server) const;
  virtual void registerSymbolsTool(McpServer& server) const;
  virtual void registerExpectedAtTool(McpServer& server) const;
  virtual void registerLanguagesTool(McpServer& server) const;
  virtual void registerGrammarTool(McpServer& server) const;
  virtual void registerRuleTool(McpServer& server) const;

  SharedCoreServices& sharedServices;
  McpServiceOptions serverOptions;

 private:
  // One text is validated at a time: the write of another call would cancel
  // this one's.
  mutable std::timed_mutex _validating;
};

}  // namespace cursiv
