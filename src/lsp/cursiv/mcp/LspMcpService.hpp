#pragma once

#include <memory>

#include "cursiv/DefaultMcpService.hpp"

// The default MCP tools, with `document-symbols`, `references`, `hover` and
// `rename` answered by the language's editor providers, plus `format`. A
// language extends it: override `createServer` and register on top of the
// base's server.

namespace cursiv {

class McpServer;
struct SharedLspServices;

class LspMcpService : public DefaultMcpService {
 public:
  LspMcpService(SharedLspServices& shared, McpServiceOptions options);

  [[nodiscard]] std::unique_ptr<McpServer> createServer() const override;

 protected:
  void registerDocumentSymbolsTool(McpServer& server) const override;
  void registerReferencesTool(McpServer& server) const override;
  void registerHoverTool(McpServer& server) const override;
  void registerRenameTool(McpServer& server) const override;
  virtual void registerFormatTool(McpServer& server) const;
};

}  // namespace cursiv
