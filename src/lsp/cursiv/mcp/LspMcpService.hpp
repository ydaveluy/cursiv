#pragma once

#include <memory>

#include "cursiv/DefaultMcpService.hpp"

// The default MCP tools, plus those the language's editor providers answer:
// `document-symbols`, `references`, `hover`, `rename` and `format`. A language
// extends it: override `createServer` and register on top of the base's
// server.

namespace cursiv {

class McpServer;
struct SharedLspServices;

class LspMcpService : public DefaultMcpService {
 public:
  LspMcpService(SharedLspServices& shared, McpServiceOptions options);

  [[nodiscard]] std::unique_ptr<McpServer> createServer() const override;

 protected:
  virtual void registerDocumentSymbolsTool(McpServer& server) const;
  virtual void registerReferencesTool(McpServer& server) const;
  virtual void registerHoverTool(McpServer& server) const;
  virtual void registerRenameTool(McpServer& server) const;
  virtual void registerFormatTool(McpServer& server) const;
};

}  // namespace cursiv
